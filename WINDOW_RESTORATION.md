# Window restoration

## 1. How it works

**Identify the window.** The decoration reads Qt properties from its parent,
the KWin window. A SHA-256 key combines the application's `desktopFileName`
(falling back to `resourceClass`) and Wayland tag. Window titles
and window roles are not used. Windows of the same application without distinct
tags share the same state.

**Save the state.** KConfig stores JSON in
`$XDG_STATE_HOME/material-window-staterc` (normally
`~/.local/state/material-window-staterc`). Each application and tag has a `Version=4` entry,
an optional `PreferredOutput` and one JSON `State` per `Outputs/<role>`.
The state records the logical `screenSize`, the offset `position` from the
screen's top left, `desktopIds`, optional `onAllDesktops=true` and optional
`tile`. Connector names are used only while talking to KWin or reading v3.

**Assign roles.** The first screen in KWin's screen order is `primary`.
A single screen is always primary. For each secondary, compare its center
with the primary center. The larger absolute component determines the axis,
with horizontal taking precedence on a tie. Within each of `left`, `right`,
`top` and `bottom`, number screens starting at 1 by increasing Euclidean
distance, breaking ties by horizontal then vertical displacement. Removing
an inner screen can therefore renumber an outer screen. Coincident centers
cannot distinguish roles. Ambiguous secondaries are skipped, as are
multi-screen layouts without a known primary.

**Choose a screen.** A first save initializes the preference. A deliberate
move changes it only while the previous preferred role is available. If that
role disappears, try the saved primary placement, then leave placement to
KWin. A temporary placement can be saved separately without displacing the
preference. When screen restoration is disabled, use the role KWin chose and
leave the preference alone.

**Handle size changes.** If the logical dimensions differ, let KWin place
floating windows on the selected screen. Compatible native tiles still use
their saved proportions. Preserve the old placement until a manual adjustment.
There is only one entry per role, independent of hardware, scale and desktop grid.

**Migrate v3.** When the old configuration matches, try the connector and
scale hash from master, then the hardware-specific hash from 26.12.29.
Resolve the old output name to its current role and subtract the original
`outputPosition` from the absolute position. Keep existing role data and
preferences. Delete a migrated entry only after a successful sync.

State is written synchronously when a window closes and before configuration
changes relocate windows. Configuration snapshots collect all window states
before synchronizing the file once. Signals maintain the necessary information in memory;
there is no polling or disk write on every movement.

**Restore the state.** The controller reads the matching entry and calls the
Material Tiling Popup script synchronously inside KWin's JavaScript engine.
When desktop restoration is enabled, membership is prepared before mapping.
Placement and optional native tiling are restored when the window becomes ready for
painting, before rendering resumes. A controller attached to an already visible
window tracks its state without restoring or minimizing it. Saved custom
proportions are retained only when its output, desktops, snap mode and current
frame match the saved state (within two logical pixels). Disabling restoration
saves the current state before removing the controller. If the script is
unavailable when tracking an existing tiled window, its saved state is protected
until a new user placement permits saving it.
If the script is unavailable, bounded retries run for about five seconds.
Availability after the first frame can still cause a visible repositioning.
An App ID supplied late is handled at the first frame; identity changes do not
restart early preparation. After opening, the application/tag identity is treated
as stable.

When disabled, restoration controllers are not created. Disabling the feature
removes existing controllers after cancelling pending restoration. Topology
monitoring stops when no active controllers remain. Enabling **Remember Window
Positions** in KWin Scripts automatically suspends this feature, including existing
controllers, and disables its KCM controls. Detection uses
`kwinrc` → `Plugins` → `rememberwindowpositionsEnabled` and follows settings
changes without polling. The saved preference is preserved and takes effect again
when that script is disabled. The tiling popup operates
independently.

## 2. Current restoration policies

- **Eligibility:** experimental, enabled by default, and configurable in the KCM's
  Window Management tab. Requires the Material Tiling Popup KWin script. Applies
  to normal, non-transient Wayland windows that use this decoration; excludes
  X11/XWayland windows, dialogs and popups. On X11, the KCM tab is hidden and
  restoration initialization returns before accessing the decoration parent.
  Per-window exceptions can disable it
  through normal decoration settings updates; App ID changes are not monitored.
- **Restored data:** position; native quick or custom tiling is restored only when
  **Restore snapped window state** is enabled (off by default). A per-window
  exception can inherit, enable or disable this option. When disabled, a saved
  snapped window reopens floating with its known normal size. Its position comes
  from KWin: normal-size recovery preserves the initial center where possible,
  rather than restoring the tile corner or applying our collision cascade.
  Position is adjusted to keep the center on the selected screen; oversized
  windows retain their size and may extend beyond the screen or work area.
  Screen and virtual-desktop preferences still apply. App-requested
  fullscreen, maximization and tiling still take precedence. Quick tiling
  uses the current tile proportions unless the window was explicitly resized
  by the user. User-resized proportions are restored to that window only.
  **Resize other snapped windows when restoring saved proportions** (off by
  default) applies them to the shared quick-tile layout as well.
  KWin applies its own layout constraints. On an inactive desktop, individual
  proportions are applied when KWin activates the native tile association;
  disabling restoration cancels this deferred step.
  Custom tiling requires a compatible layout.
  The screen and desktop options are independent:
  **Remember the monitor for each window** is on by default;
  when off, placement uses the screen KWin chose for the new window.
  **Remember the virtual desktop where the window was last closed** is off by
  default; when on, it restores membership (including all desktops), switches
  to a destination desktop and activates the window. Otherwise, membership and
  focus are left to KWin. For multiple saved desktops, the current one is used
  if included, otherwise the first available saved desktop. Sticky windows do
  not require a desktop switch.
- **Sizes and modes:** floating sizes belong to the application. For tiled
  windows, the known normal size remains saved as tile metadata, allowing
  unsnapping after reopening or reopening floating when snap restoration is off. A new floating sibling can recover that size if
  its initial dimensions match a live tiled sibling and the normal size is
  unambiguous. App-requested maximization and fullscreen take precedence;
  maximized, fullscreen and minimized states are not persisted.
- **Placement:** positions are relative to the selected screen origin
  and constrained to the available work area. Oversized windows keep their size;
  placement may extend outside the work area to keep their center on the selected
  screen rather than transferring them to an adjacent screen. Floating window positions are
  considered overlapping when their horizontal and vertical offsets are both
  less than the title-bar height. Windows cascade by 1.25 times that height,
  with a 30-pixel height fallback when unavailable.
  Collision checks consider matching screen, desktop and activity contexts. The
  **Let KWin place additional windows of the same application** option (on by
  default) bypasses restoration when another normal, non-transient window of the
  same application with the same Wayland tag is already open, even on another
  screen or desktop or when minimized. The comparison uses the App ID (falling
  back to resource class) and the tag, just like the saved state. Untagged
  windows form a separate group for each application.
  Position, screen, desktop and tiling are then
  left to KWin. Inherited tile sizes are still corrected using a matching live
  sibling's normal size, keeping KWin's position unless a small adjustment is
  needed to stay on the same screen. The first window in each group uses
  its saved state. The additional window's placement is tracked and saved normally.
- **Disconnected screens:** the pre-change snapshot uses the old roles.
  Subsequent manual moves affect only the current role.
- **Shared identity and failures:** normally, the last closed window supplies
  the shared state. A failed restoration protects pre-existing data, including
  a tile that could not be restored. Interactive movement/resizing cancels
  pending restoration and permits saving the user's placement.
- **Configuration changes during startup:** restoration reloads the matching
  state, using the current desktop as fallback. Save permissions belong to the
  application and tag within a specific configuration. A retry that discovers
  a sibling cannot transfer KWin’s initial placement permission to another
  identity or configuration.
- **Desktop identity:** restore surviving desktop UUIDs. If none survive, keep
  KWin’s desktop. Changing the grid does not invalidate role placements.

When desktop restoration is enabled, a temporary minimization guard prevents
initial activation from moving an off-desktop window to the current desktop. Removing it can lose a concurrent
application minimize request; the accessible API cannot distinguish the two.
