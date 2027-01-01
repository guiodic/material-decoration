
![Locally integrated menu](data/LIM.png)

# material-decoration

Material-ish window decoration theme for KWin with Locally Integrated Menu and
Menu Search and Window Position Restoration. Based on zzag's original design.
LIM introduction by Zren. Ported to QT6 by nicman23. Maintained and improved
(search, wayland support, window management) by guiodic.

### Locally Integrated Menu & Search

This hides the AppMenu icon button and draws the menu in the titlebar. It also
includes a search button to find actions. It works on both X11 and Wayland. On
Wayland, GTK apps don't export the menu in a KDE-friendly way. You need to
install [appmenu-gtk-module-wayland](https://github.com/guiodic/appmenu-gtk-module-wayland)
(GTK3/4).

Hold `Alt` to show menu mnemonics; press the indicated letter to open a menu.

### Configuration

Make sure you add the AppMenu button in System Settings > Colors & Themes >
Window Decorations > Configure Titlebar Buttons….

There, by clicking the pencil icon that is displayed when you select the
Material theme, you can modify various aspects of the decoration, both in terms
of appearance and behaviour. For example, you can transform it into a hamburger
menu, disable the search function, and even decide whether to include inactive
actions (those that are greyed out) in the search results.

For a **Window Class** exception, use **Window tag or role** to limit the
rule to a specific kind of window. Enter the Wayland tag or the X11/XWayland
`WM_WINDOW_ROLE`. In **Detect Window Properties**, select **Also match tag or role**
to use the detected value. If KWin omits both values, the dialog asks Material
for the tag over D-Bus. If detection is inconclusive, the dialog keeps any
manually entered filter. A confirmed empty tag or an unchecked **Also match
tag or role** box clears the filter.

If you need time to open a window, set **Detection delay (seconds)** to a value
from 1 to 60 before clicking **Detect**. Click the target window when the
countdown ends. The default of 0 starts selection immediately. **Cancel** stops
the countdown and closes the dialog.

For both class and title rules, the dialog warns you if Material reports that
it is not decorating the selected window. You can still save the rule, but it
only takes effect when Material decorates the window. Detection works without
the tiling script.

The tag or role always matches exactly, including case, even when the class uses substring matching.
A window without a tag or role cannot match a rule that requires one. Leave
the field empty to match the class alone. Put specific rules before broader
ones because the first matching exception wins.

Note: if you configure the decoration to use Opacity < 100%, 
[Better Blur effect](https://github.com/xarblu/kwin-effects-better-blur-dx) is
strongly recommended on Wayland.

### Actions on Press-and-Hold buttons

Pressing and holding the “Close” button will minimize the window to the traybar
if the [kwin-minimize2tray](https://github.com/luisbocanegra/kwin-minimize2tray)
script is present and enabled ( 
[AUR package](https://aur.archlinux.org/packages/kwin-minimize2tray-git)).

On Plasma 6.6, pressing and holding the "Minimize" button will minimize ALL
windows but the active one on Plasma 6.6 (Wayland). This requires MinimizeAll
script (please enable it in System Settings). For X11, please copy the
directory `/usr/share/kwin-wayland/scripts/minimizeall` to `
/usr/share/kwin-x11/scripts/minimizeall`.

### Tiling layout popup

Hold the **Maximize** button with the left mouse button to open the tiling
selector.

In **Button options**, you can also enable opening the popup by hovering over
Maximize/Restore.

The bottom-left preview shows the current monitor's custom layout (`Meta+T`).


![Tiling popup](data/TilingPopUp.png)


The popup uses a companion **Material Tiling Popup** KWin script for native quick
tiling. The script is enabled by default unless explicitly disabled in **System
Settings > Window Management > KWin Scripts**. If the script was disabled, enable
it in that panel.

After the first installation, log out and log back in so KWin discovers and
loads the companion script.

### Mnemonics

When you press `Alt`, the widget displays the keyboard shortcuts for opening
menus, just like in traditional menu bars. For example, pressing `Alt+F` opens
the “File” menu.


![Mnemonics](data/Mnemonics.png)


Limitations: due to the way the Qt toolkit works, you may need to press the key
combination (e.g., `Alt+F`) twice if there is already an element (e.g., a
button) in the application interface associated with that shortcut.

# Restore Window position

Position restoration is enabled by default and can be configured in the
configuration module's **Window Management** tab. The **Material Tiling Popup**
script must also be enabled in **System Settings > Window Management > KWin
Scripts**. It supports native Wayland windows only; X11 (XWayland) windows are
excluded; they are already managed by kwin/xwayland. It works with apps that
use Kwin-managed decorations. For other apps (i.e. GNOME apps using GTK’s CSD),
you can enable a Kwin rule to add the ‘shadow-only’ decoration that will enable
position restoration too.  Windows of the same application without distinct
Wayland tags share the state of the last closed window.

**After updating the Decoration, it is strongly recommended that you log out and
log back in.**

The window management settings are stored in 
`$XDG_STATE_HOME/material-window-staterc` (usually `
~/.local/state/material-window-staterc`)

# Installation

### Ubuntu

You can find the Ubuntu deb package in the latest 
[release page](https://github.com/guiodic/material-decoration/releases/latest).

### Fedora

The package is in [Terra repository](https://terrapkg.com/).

### Arch and derivatives

Please install the AUR package 
[material-kwin-decoration-git](https://aur.archlinux.org/packages/material-kwin-decoration-git).

A pre-built package is present in [chaotic-aur](https://aur.chaotic.cx/).

## Build instructions for Plasma 6

Requires a C++20 compiler, CMake, extra-cmake-modules, Qt 6, KDE Frameworks 6
and KDecoration3.

Optional: `libwayland` development files, `wayland-scanner` and `plasma-wayland-protocols` ≥ 1.15 enable showing menu mnemonics while holding `Alt`
on Wayland. Without them, menu shortcuts still work. These optional packages
are not needed with `\-DFORCE_X11=ON`.

### Debian / Ubuntu

Use a release that provides KDecoration3 and the Plasma version supported by
this branch.

```sh
sudo apt install build-essential cmake extra-cmake-modules gettext git \
  qt6-base-dev qt6-declarative-dev qt6-tools-dev libkdecorations3-dev \
  libkf6config-dev libkf6configwidgets-dev libkf6coreaddons-dev \
  libkf6guiaddons-dev libkf6i18n-dev libkf6iconthemes-dev \
  libkf6kcmutils-dev libkf6service-dev libkf6widgetsaddons-dev \
  libkf6windowsystem-dev libx11-dev libxcb1-dev
```
Optional, for Wayland Alt monitoring:

```sh
sudo apt install libwayland-dev libwayland-bin plasma-wayland-protocols
```
### Fedora

```sh
sudo dnf install gcc-c++ make cmake extra-cmake-modules gettext git \
  qt6-qtbase-devel qt6-qtdeclarative-devel qt6-qttools-devel kdecoration-devel \
  kf6-kconfig-devel kf6-kconfigwidgets-devel kf6-kcoreaddons-devel \
  kf6-kguiaddons-devel kf6-ki18n-devel kf6-kiconthemes-devel \
  kf6-kcmutils-devel kf6-kservice-devel kf6-kwidgetsaddons-devel \
  kf6-kwindowsystem-devel libX11-devel libxcb-devel vulkan-headers
```
Optional, for Wayland Alt monitoring:

```sh
sudo dnf install wayland-devel plasma-wayland-protocols
```
### Compile and install

```sh
git clone https://github.com/guiodic/material-decoration.git
cd material-decoration
mkdir build
cmake -B build . # add this for SonicDE: -DFORCE_X11=ON
cmake --build build -j$(nproc)
sudo cmake --install build
```

New builds with Makefiles or Ninja default to `Release`. To select a different
profile, pass e.g. `-DCMAKE_BUILD_TYPE=Debug` to CMake. Existing build directories
keep their configured profile.

NOTE 1: the master branch is aligned with the latest Plasma version but it is
compatible with Plasma 6.5+. For earlier ones, see the other (ummantained)
branches.

NOTE 2: After 5 August 2026 the Decoration Id changed, please select again
Material in Systemsettings, if needed.

