# AGENTS.md

Guidelines for coding agents working on **material-decoration** (`com.github.guiodic.material`), a KWin window decoration plugin for KDE Plasma 6 (6.5+) built on KDecoration3, Qt 6, and KDE Frameworks 6.

## Project Overview

Material provides:
- A KDecoration3 window decoration plugin (`materialdecoration`) with Locally Integrated Menus (LIM), menu action search, and Alt-key mnemonics.
- A KCM configuration module (`materialdecoration_kcm`) with per-window exception rules.
- A locally maintained, importer-only `libdbusmenuqt` static library (`dbusmenuqt`) ported to Qt 6.
- A tiling layout popup driven by a companion KWin JavaScript script (`material-tiling`).
- Experimental Wayland window position and tiling restoration.

See [README.md](README.md), [WINDOW_RESTORATION.md](WINDOW_RESTORATION.md), [tests/README.md](tests/README.md), and [src/libdbusmenuqt/README](src/libdbusmenuqt/README) for detailed feature and subsystem docs.

## Repository Layout

- `src/`: Main decoration plugin (`materialdecoration`), shared settings/exceptions library (`materialdecoration_core`), `InternalSettingsSchema.kcfg` / `InternalSettings.kcfgc`, `BuildConfig.h.cmake`, and `material.json`.
- `src/kcm/`: System Settings configuration module (`materialdecoration_kcm`, `config.ui`, `Exception*`, `DetectDialog`).
- `src/libdbusmenuqt/`: Bundled Qt 6 D-Bus menu importer (`dbusmenuqt`) and `com.canonical.dbusmenu.xml`.
- `scripts/material-tiling/`: Companion KWin JS script (`contents/code/main.js`, `metadata.json`).
- `tests/`: Qt Test unit/integration tests and Node-based KWin script tests (`TilingScriptTest.js`).
- `po/`: Gettext translations (catalog `materialdecoration`, template `po/materialdecoration.pot`).
- `.github/workflows/ubuntu-26.04-build.yml`: Ubuntu 26.04 Ninja build and CPack `.deb` packaging workflow (triggered on release publish or manual dispatch).

## Build & Configuration

The project requires C++20 (`CMAKE_CXX_STANDARD 20`) and compiles globally with `-Wall -Werror -DQT_USE_QSTRINGBUILDER`.

Standard configure and build with tests enabled:

```sh
cmake -S . -B build -DBUILD_TESTING=ON -DFORCE_X11=OFF
cmake --build build -j"$(nproc)"
```

For platform-specific changes, also build the X11-only configuration in a separate directory.

```sh
cmake -S . -B build-x11 -DBUILD_TESTING=ON -DFORCE_X11=ON
cmake --build build-x11 -j"$(nproc)"
```

For Ubuntu 26.04 release packages, use a separate Ninja build directory and the same CPack options as CI. Set `VERSION` to the release tag without its leading `v`. For snapshot versions, see [the packaging workflow](.github/workflows/ubuntu-26.04-build.yml).

```sh
: "${VERSION:?Set VERSION to the package version}"
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCPACK_PACKAGE_VERSION="$VERSION" \
  -DCPACK_PACKAGE_FILE_NAME="material-decoration-${VERSION}-ubuntu26.04"
cmake --build build-release -j"$(nproc)"
cpack --config build-release/CPackConfig.cmake -B build-release
```

Notable CMake options and generated `BuildConfig.h` macros (`src/BuildConfig.h.cmake`):
- `BUILD_TESTING` (`OFF` by default): enables `tests/`.
- `FORCE_X11` (`OFF` by default): disables Wayland (`HAVE_WAYLAND=0`) and requires X11/XCB (`HAVE_X11=1`).
- `HAVE_WAYLAND_KEYSTATE`: enabled on Wayland when `Wayland::Client`, `WaylandScanner`, and `PlasmaWaylandProtocols >= 1.15` are found (used for holding `Alt` to show mnemonics).
- `HAVE_EXCLUDE_FROM_CAPTURE`: enabled when `KDecoration3 >= 6.6.0`.
- `HAVE_KDEC_STYLES`: enabled when `KDecoration3 >= 6.8.0`.
- `HAVE_KDEC_TAG`: probes for `DecoratedWindow::tag()` and `tagChanged()` (6.9 API).

Preserve existing `#if HAVE_*` guards when changing platform- or KDecoration3-version-dependent code.

## Testing

List the tests registered for this build, then run them.

```sh
ctest --test-dir build -N
ctest --test-dir build --output-on-failure
```

Test availability depends on configure-time dependencies (`tests/CMakeLists.txt`):
- Always registered with `BUILD_TESTING=ON`: `buttonbackground`, `boxshadowhelper`, `buttoncorneredges`, `appmenusearch`, `menumnemonics`, `tilingpopup`.
- Require `dbus-run-session` at configure time (run offscreen in isolated D-Bus sessions): `navigablemenu`, `dbusmenuimporter`, `dbusmenustalelayout`, `menucolorssettings`, `outlinesettings`, `longpressaction`, `tilingcontroller`, `windowstate`, `outlinecolor`, `decorationstate`.
- `buttonsvg`: requires `dbus-run-session` and `Qt6Svg`.
- `tabletreply`: only when `FORCE_X11=OFF` and `dbus-run-session` is found. Skipped (exit code 77) unless `MATERIAL_TEST_WAYLAND_DISPLAY` is set:
  ```sh
  MATERIAL_TEST_WAYLAND_DISPLAY="$WAYLAND_DISPLAY" ctest --test-dir build -R '^tabletreply$' --output-on-failure
  ```
- `tilingscript`: requires `node` and executes `tests/TilingScriptTest.js`.

Targeted build and run example:

```sh
cmake --build build --target dbusmenuimporter_test dbusmenustalelayout_test
ctest --test-dir build -R '^(dbusmenuimporter|dbusmenustalelayout)$' --output-on-failure
```

In tests that call `KSharedConfig::sync()`, use `MaterialTest::syncConfig()` from `tests/KConfigSync.h`.

### Visual checks

For rendering changes, inspect active and inactive windows in a KWin session at integer and fractional scales (for example, 100% and 125%). Compare floating, tiled, and maximized windows. Check shadows, borders, and corners for clipping, gaps, or overlap at shared edges. Report any cases you could not verify.

## Code Style & Compatibility

- Follow the repository’s [clang-format configuration](.clang-format) for C++ formatting.
- **Warnings**: Treat warnings as errors (`-Wall -Werror`). Do not leave unused variables, implicit sign mismatches, or deprecated API calls.
- **Namespaces & naming**: Production code uses `namespace Material`; test helpers use `namespace MaterialTest`. Most files in `src/` and `tests/` use `.cc`/`.h`; `src/kcm/kcm.cpp` and `src/libdbusmenuqt/` use `.cpp`.
- **KF6 `KConfig::sync()` deprecation**: `KConfig::sync()` is deprecated since KF 6.33 and breaks builds under `-Werror`. Guard sync calls with:
  ```cpp
  #if KCONFIG_VERSION >= QT_VERSION_CHECK(6, 33, 0)
      return config->syncNow();
  #else
      return config->sync();
  #endif
  ```
  (See `src/WindowState.cc`, `src/ExceptionList.cc`, and `tests/KConfigSync.h`.)
- **Licensing**: Preserve existing copyright headers and SPDX notices (`GPL-2.0-or-later` / GPLv2+).

## Key Subsystems & Invariants

### Settings & KCM
- Global config file: `kdecoration_materialrc`, schema in `src/InternalSettingsSchema.kcfg` (generates `Material::InternalSettings`).
- When adding or changing a setting, keep all of these in sync:
  1. `src/InternalSettingsSchema.kcfg`
  2. `copyInternalSettings()` in `src/ExceptionList.cc`
  3. `src/kcm/config.ui` and `src/kcm/kcm.cpp` (`setupConnections()`, `loadUIFromSettings()`, `save()`, `isChanged()`)
- For per-window overrides, also update `ExceptionMask` in `src/ExceptionList.h` (preserve existing bit values), load and save the override in `src/kcm/ExceptionDialog.cc`, and apply it in `SettingsProvider::createMergedSettings()` in `src/SettingsProvider.cc`.
- In `src/ExceptionList.cc`, write each new override explicitly in `ExceptionList::writeConfig()` and read it back in `ExceptionList::readConfig()`. Saving recreates the exception groups, so verify that both the mask and the chosen value survive a save and reload.
- Only window class rules can also match a Wayland tag or X11/XWayland `WM_WINDOW_ROLE`. Always match that value exactly, including case, even when the class uses substring matching.
- Exception matching and overrides are covered by `menucolorssettings`, `outlinesettings`, and `decorationstate`.

### Window Detection
- Use `src/WindowTag.h` for decoration tags. Keep the KWin parent property fallback when the native KDecoration API is unavailable or returns an empty tag.
- `DetectDialog` queries `src/WindowInfoService.h` over D-Bus independently of the tiling script. For both class and title rules, warn when the service returns an empty map (Material is not decorating the window), even if KWin supplied a tag or role.
- Preserve manual filters when detection is inconclusive. Clear the filter on confirmed absence (an empty `tag` field) or when the user leaves a detected tag or role unchecked. See [Configuration](README.md#configuration) and test with `decorationstate`.

### Localization (`i18n`)
- `src/kcm/CMakeLists.txt` defines `-DTRANSLATION_DOMAIN="materialdecoration"`, so KCM code uses `i18n(...)`.
- The main `materialdecoration` target does **not** define `TRANSLATION_DOMAIN`; use `i18nd("materialdecoration", ...)` (or `i18nd("kdecoration", ...)` for standard titlebar button names like Minimize/Maximize/Restore/Close).
- KWin script descriptions are localized directly in `scripts/material-tiling/metadata.json`.

### KWin Script Bridge & Popup Exclusion
- `src/TilingController.cc` invokes synchronous JS entry points in `scripts/material-tiling/contents/code/main.js`: `materialRestoreWindowState`, `materialPrepareWindowState`, and `materialTiling`.
- Both `NavigableMenu` (`src/NavigableMenu.cc`) and `TilingPopup` (`src/TilingPopup.cc`) set window title `com.github.guiodic.material-decoration.popup`. `scripts/material-tiling/contents/code/main.js` matches that exact title to set `window.skipSwitcher = true` and exclude Material popups from KWin Overview and Grid. Do not change this string on only one side.
- Run `node tests/TilingScriptTest.js` after every change to `scripts/material-tiling/contents/code/main.js`. Add or update tests when behavior changes.

### Window Restoration
- Use the application ID and Wayland tag together for saved positions and additional-window placement. Distinct tags have independent positions. Recalculate save permissions if either identifier changes during startup.
- Wayland-only (excluded on X11/XWayland) and requires the `material-tiling` KWin script.
- Persists JSON state in `$XDG_STATE_HOME/material-window-staterc`.
- Identify v4 layouts by logical screen rectangles, primary status (first in `screenOrder`), desktop UUIDs and grid. Ignore connector names, hardware identity, explicit scale and secondary order.
- Prefer exact v4 entries. Try connector-based and then hardware-specific v3 hashes. Remove a migrated entry only after a successful sync. No migration between development builds of v4 is required.
- Store active saves with known primary and destination outputs on the primary screen once in `LastPrimary` (removing any exact entry for the active layout unless an unmigrated v3 entry exists for it). Keep `LastPrimary` untouched on secondary saves, unknown roles, migration, and edits to a previous layout; secondary saves and unknown roles go into exact `Configurations` entries.
- Store v4 `position` relative to the screen and keep `outputOrigin` for the destination. Subtract the source `outputPosition` when migrating v3. Never persist `outputName` or `outputPosition` in v4. Read exact overrides and v3 migrations before `LastPrimary`, and fall back to the current primary using `LastPrimary` for the same app, tag and desktop configuration.
- Automatically suspends when KWin's `rememberwindowpositionsEnabled` plugin is active (`kwinrc` -> `Plugins`).
- Read `WINDOW_RESTORATION.md` before changing `src/WindowState*`, `src/WindowStateScope*`, or restoration logic in `main.js`, and verify with `windowstate` and `tilingscript`.

### Bundled `libdbusmenuqt`
- `src/libdbusmenuqt/` contains local Qt 6 fixes, generation-based stale-reply rejection, lazy submenu loading, KDE section-heading sync, and strict node/action decoding limits (1,000 direct children/menu, 5,000 actions total, 5,001-node layout decode budget).
- Never replace the locally maintained version of `libdbusmenuqt` with the upstream version.
- When modifying the local library, verify the behaviors documented in `src/libdbusmenuqt/README` and run `dbusmenuimporter` and `dbusmenustalelayout`.

### Plugin & Script IDs
Keep these stable unless explicitly asked to change them:
- Decoration plugin ID: `com.github.guiodic.material` (`src/material.json`)
- KCM ID: `org.kde.kdecoration.material.kcm` (`src/kcm/materialdecoration_kcm.json`)
- KWin script ID: `material-tiling` (`scripts/material-tiling/metadata.json`)

## Git & Change Hygiene
- Before finishing a change, check whether it affects these instructions. Update `AGENTS.md` only when the guidance would otherwise be incomplete or outdated.

- Keep edits minimal and scoped to the task; avoid unrelated formatting churn.
- Add or update targeted tests in `tests/` for behavioral changes and note in your summary if any test could not be run (e.g., missing `dbus-run-session`, `Qt6Svg`, `node`, or a Wayland compositor).
- Do not commit build artifacts, `compile_commands.json`, or patch/diff files (see `.gitignore`).
- Match existing concise imperative commit messages.
