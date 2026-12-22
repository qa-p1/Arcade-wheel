# Changelog

All notable changes to Arcade Wheel are documented here. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/)
and the project follows [Semantic Versioning](https://semver.org/).

## [Unreleased]

### Added
- **Undo for lost actions.** Choosing fewer positions, clearing a position or deleting a deck shows what went and an
  **Undo** button. Before, choosing a smaller size removed the last actions at once, for good. Choosing the larger
  size again right away brings them back too.

### Changed
- The deck line counts the positions you have filled ("5 of 8 positions filled") instead of calling empty ones actions.
- Error messages say "Couldn't", like every other Arcade app.

### Fixed
- **`~/` works in commands, working folders and file paths.** `~/bin/backup.sh` was reported as unavailable, because
  no shell was there to expand it.
- With no shortcut set, the live preview no longer shows an empty key under the wheel.
- **Commands work without a screen on Linux.** Over SSH, `arcade-wheel --version`, `--help`, `--settings-export` and
  the silent install commands crashed. Commands that need the desktop now say so.
- When the desktop asks you to confirm the shortcut, you have two minutes instead of 30 seconds.
- Windows: opening an app that is already running brings its window to the front, not a hidden helper window or the
  desktop, and pressing Escape to close the wheel no longer also reaches the app below.
- Windows: switching start at login no longer leaves a backup file behind.
- macOS: turning start at login off when it is already off is no longer an error, and the install window no longer
  shows two options that did nothing there.

## [1.5.0] - 2026-12-15

### Added
- **Sounds.** A soft sound when the wheel opens, a tick as the pointer crosses a slice, and a sound when you pick an
  action, release in the middle, switch decks or release on a slice that can't run. Sounds follow your system's
  sound settings and the "Sounds for all Arcade apps" switch in Arcade Tools; Settings → Behaviour has Sounds,
  Volume, Frequent sounds (the tick) and a different pitch for each slice, for Wheel alone.

### Changed
- Arcade Link's Qt bundle is updated to 1.5.0 for its sound player.

## [1.4.0] - 2026-12-15

### Added
- **The picker suggests apps for a slot.** Choosing an application for a slot lists a few Suggested apps first: the
  ones you use most according to Arcade Control's search snapshot (Link 1.4), blended with the apps you picked in
  Wheel before. Apps already on the deck are left out; without Control only your own picks count, and a search stays
  alphabetical. Picks are kept in a small file next to the settings, halved every 14 days and capped at 200 apps.
- **Open-to-first-frame timing.** Link's `status` and `--status` report `firstFrameMs` (`last`, `p95` and `samples`
  over the last 20 opens), so slow opens on a machine can be checked.
- **Wheel says when its trigger is used (Link 1.4).** Pressing the trigger, or a desktop binding that runs
  `arcade-wheel --press`, `--show` or `--toggle`, sends `shortcut.used` to apps that listen (Tools' first-run tour
  confirms the key with it). The manifest lists the event.
- **A welcome card and a What's new card.** A new install shows one welcome card in Settings; an update shows what
  changed in 1.4 once. Either goes away with Got it.

### Changed
- **Troubleshooting in the tray menu.** Restart Arcade Wheel moved into a Troubleshooting submenu, next to a new About
  Arcade Wheel that opens Settings on About (Link 1.4 tray layout).
- **Larger text on the wheel.** Slot labels, the hub's name, the deck name and unavailable reasons are 14 px, up from
  11.5 to 13 px, and slot labels can be a little wider before they shorten.
- **The targeted slot carries an accent ring.** The slot under the pointer takes the Arcade kit's soft accent with a
  2 px accent edge and a soft halo around it, and its glyph uses the kit's accent ink, so it reads clearly in light and
  dark. Every slot stays on the kit's panel surface with its 1 px line; a custom accent colour still applies.
- **The wheel opens in 150 ms.** All slots open together from the centre (97 % to full size with a slight spring and
  a fade) instead of one after another over about half a second, so the whole wheel is there before you aim. The
  highlight follows the pointer in 80 ms, the centre opens with the ring and presses to 97 %. Motion follows the
  Arcade suite's shared timings; Reduce motion and the animation speed setting still apply, and the hold-and-release
  gesture never waits for an animation.
- **Arcade Link 1.4.** The vendored Qt module, design kit and shared tools are Link 1.4's.

### Fixed
- **The trigger recorder takes any chord and says who has it.** On Windows it hears Win combinations, Print and chords
  another program already holds (Link 1.4's recorder). A chord another Arcade app uses shows "Arcade Find already uses
  Ctrl+Alt+F" with **Take it from Find**, which clears it there and binds it to the wheel; a chord the system uses
  offers **Use anyway**. Punctuation and Link's key names (BracketLeft, VolumeMute) bind on Windows.
- **Another Arcade app can take Wheel's trigger.** An empty `app.shortcuts.set` clears it (SPEC 8.5): Wheel lets the
  chord go, keeps no trigger ("No global shortcut", "No shortcut set" in the sidebar) and lists the trigger with an
  empty accelerator. Settings can clear it too (Backspace while recording).
- **Setting the trigger over Link no longer returns a failure hint** when the trigger was bound.
- **Take it from <App> works on desktops without Hyprland.** Apps there answer a cleared shortcut with "bind it
  yourself" (`via: manual`), which Link before 1.4.0 read as a refusal, so the wheel said the other app hadn't let go
  when it had (Arcade Link v1.4.0).

## [1.3.0] - 2026-12-11

### Fixed
- **Crisp high-resolution Windows application icons without shortcut-arrow overlays (`N6`).** `WindowsBackend` now reads each `.lnk`'s `IconLocation` and target path and extracts 128×128 icons via `PrivateExtractIconsW`, `IShellItemImageFactory` (`SIIGBF_ICONONLY`), or `SHGetImageList` (`SHIL_JUMBO`/`SHIL_EXTRALARGE` with `ILD_TRANSPARENT`, omitting the shortcut overlay), crops `SHIL_JUMBO` corner padding for legacy small icons, and bumps the icon cache key (`v2:`). `IconImageProvider` scales raster icon files directly with smooth filtering to fill the requested slot size cleanly at 125%+ DPI.

## [1.1.2] - 2026-12-11

### Fixed
- **Windows UI-thread freezes under rapid open/close, Settings open, or Link peer churn.** `ArcadeLinkProvider` now caches tools, indexes manifests by app ID, and coalesces discovery broadcasts; `WindowsBackend::prepareOverlay()` no longer reapplies window flags on every open; and worker event loops exclude user input and socket notifiers.
- **Missing Windows application and built-in action icons.** `SHGetFileInfoW` now receives native backslash paths with COM initialized, existing application slots pick up extracted icons automatically, and built-in non-app actions render monochrome vector glyphs on Windows instead of generic fallbacks.
- **Escape key and trigger handling on Windows.** Pressing `Escape` while the wheel is open now dismisses it; releasing a modifier before the main trigger key ends the hold cleanly; trigger state is atomic across the keyboard hook; and only Wheel's own synthesized chords are ignored so remappers and accessibility tools work.
- **Prompt shutdown and heap release on Windows.** `--quit` cancels in-flight Link discovery/pipeline queries and closes the endpoint immediately, and closing Settings trims the Windows process heap and working set.
- **Dangling peer reference in `ArcadeLinkProvider`.** Peer disconnect and write handlers no longer hold a reference into the peer map across removals.
- **Windows Settings and platform integration.** Installed applications format `win-startmenu:` IDs cleanly without overflowing, Linux Hyprland-only Desktop actions are hidden on Windows, `Your wheel` fits within the default 1080×720 window, Windows paths use native backslashes, `openLicences()` finds the installed `LICENSE` file, the tray icon adapts to the Windows light/dark taskbar theme, and `README.md` documents `--status` exiting `3` when stopped.

## [1.1.1] - 2026-12-02

### Added
- **Crash reports on Windows.** A crash now leaves a report in Wheel's data folder (`crashes\`), as it already did on
  Linux: the error, the module and offset it happened in, and the call stack. It stays on your computer.

### Changed
- Windows CI starts the installed Wheel on the real desktop and opens the wheel alone, with Settings open, from
  Settings' Open wheel button and over another app's window.
- README: a note from the owner (made on Linux, mostly Hyprland; contributions for other systems welcome).
- CI: install-qt-action 4.5.0, upload-artifact 7.0.2 (the release workflow moves from 4) and download-artifact 8.0.2,
  each pinned to its commit.

## [1.1.0] - 2026-11-23

### Added

- "Add to Wheel" takes an action from any Arcade app, including apps newer than this Wheel, as the browser extension, the file manager menus and other apps offer it. An app Wheel has no glyph for gets the Arcade glyph.
- Settings › Connected apps lists the apps in Arcade Tools' shared app list, with their names and descriptions from it, so a new Arcade app appears without a Wheel update.

### Changed

- Wheel's list of other apps' actions follows the same rules as every Arcade menu (Arcade Link 1.1): actions the catalog hides or renames are hidden or renamed, actions you hid elsewhere are hidden, and actions an app offers only to other programs are left out.
- "Add to Wheel" appears in the file manager menus and on links and pages in the browser, below what the file or page is for; "Show the Wheel" only in searchable lists.
- Arcade Box 1.0 lists each saved pipeline as its own action; Wheel keeps listing pipelines once, as before, and saved pipeline slots keep working.
- Arcade Link 1.1.1 (Qt module, design kit, release tools).

## [1.0.0] - 2026-11-17

### Fixed

- Importing settings with a huge deck name froze the wheel for minutes. Imports over 2 MiB are refused unread, and text length, ids, action types and counts are checked first; a refused import changes nothing and says why.
- A settings file that is valid JSON but not an object no longer reports "no error occurred", and a good import clears an earlier error from `--status`.
- Only the newest five settings backups are kept.
- Qt no longer recreates `~/.cache/Arcade Wheel/Arcade Wheel`; everything is under `~/.cache/arcade/wheel`. The old folder is retired once.
- Escape closes Settings at its top view, and cancels the "Delete this deck?" and "Reset everything?" dialogs.
- The pointer goes back to where it was when the wheel closes.
- The wheel opens on the monitor nearest the pointer when the pointer is in a gap between monitors.
- An unknown command-line argument prints usage and exits 2; `--status` exits 3 when Wheel is not running.

### Changed

- On Linux, the AppImage now starts Wheel from a copy of itself in `~/.local/share/arcade/runtime/`, made once per version, instead of from the AppImage's own mount. The helper process the mount needs no longer stays in memory. The copy takes about 145 MB of disk, Restart keeps using it, and uninstalling Wheel removes it. Commands such as `--status` and `--version` run as before.
- The monochrome tray icon is also installed under Wheel's desktop id (`dev.arcade.Wheel-symbolic`).
- Arcade Link v1.0.13 (Qt module, design kit, release tools).


## 0.5.0 — 2026-11-01

### Changes

- **A new Settings window** on the shared Arcade kit, with Inter, Wheel's amber accent and light, dark or system themes that switch live. Ten pages in the standard order: General, Shortcuts, Your wheel, Actions, Center gestures, Appearance, Behaviour, Installed applications, Connected apps and About. Your wheel has a live preview next to the list of actions.
- **More actions in the same categories.** System adds hibernate and restart; Media adds stop, volume up, volume down and mute; Desktop (Hyprland) adds float, pin, center and close the window, focus in each direction, the next, previous and last workspace, and moving the window to the next or previous workspace.
- **The wheel looks as before**, with the kit's colours and type: amber for the selected slot, slot names on a small pill, and the hub and slots readable in light and dark.
- **Action icons on current GNOME.** Adwaita now has only symbolic versions of many action icons, so play, lock, screenshot and website slots showed a generic program icon. Wheel uses the symbolic icon instead.
- **The install prompt** uses the kit too, with the same choices as before.
- **New folders and names.** Settings move to `~/.config/arcade/wheel/settings.json` (Windows `%APPDATA%\Arcade\Wheel`, macOS `~/Library/Application Support/Arcade/Wheel`) and logs to `~/.cache/arcade/wheel/logs` on the first start. Anything that can't be moved stays where it is and is noted in the log; settings then start from a copy. The launcher, login entry and window class are now `dev.arcade.Wheel`; installed launchers and login entries are moved and keep their on or off state. New app icons from the kit and a monochrome tray icon. The tray menu reads **Open wheel**, **Settings**, **Restart Arcade Wheel**, **Quit Arcade Wheel**.
- **Command line:** `--hide` closes the wheel, `--toggle` opens or closes it, `--status` prints one line of JSON with the version and Link state and exits 1 when Wheel isn't running, and `--help` lists the commands.
- **Releases** are tagged `v0.5.0` instead of `v0.5.0+build.N`; the build number is in the release notes. See [Packaging and releases](docs/dev/packaging.md).
- Development: `scripts/check`, `dev`, `package` and `sync-design`; clang-format; qmllint at zero warnings; compiler warnings as errors in CI; developer docs in `docs/dev/`; Arcade Link v0.4.15.

## 0.4.5 — 2026-10-25

### Fixes

- **Wheel starts and draws normally again.** 0.4.4 rendered with Vulkan on Wayland, which crashed on start with the Qt bundled in the AppImage, and released the wheel's graphics after a minute closed, after which it could reopen fully transparent. Both are gone: rendering is the same as 0.4.3. The trigger fix stays, as do copied images kept as PNG (14 MiB less for a 1440p screenshot) and the Link activity window released 10 seconds after it closes.

## 0.4.4 — 2026-10-25

### Fixes

- **The trigger works the first time after a click in the wheel.** On Hyprland, clicking the hub (any center gesture, or a plain cancel), a slot, or another bound key while holding the trigger made Hyprland drop the key's release, so the next press did nothing. The trigger bind is now exempt from that, and a press after a lost release reopens the wheel instead of being ignored.
- **Less memory while idle.** On Wayland the wheel renders with Vulkan when it is available (OpenGL otherwise), and a minute after it closes it gives back its graphics memory: measured at 1440p on an AMD integrated GPU, about 120 MiB resident instead of 158 MiB, and no GPU memory instead of 140 MiB. Nothing is released while you keep using the wheel; the first open after an idle minute takes about 20 ms to appear. Copied images are kept as PNG rather than decoded pixels (a 1440p screenshot was 14 MiB), and the Link activity window is released 10 seconds after it closes, like Settings.

## 0.4.3 — 2026-10-19

### Fixes

- **Helpers keep working after Wheel quits, and restarts leave nothing behind.** 0.4.2 stopped passing the AppImage runtime's keep-alive pipe to every program, Wheel's own helpers included; now only programs from another image (the installed copy, other Arcade apps, the restart through the AppImage file) drop it.

## 0.4.2 — 2026-10-19

### Fixes

- **Installing or updating from Downloads really leaves nothing behind now.** 0.4.1 stopped passing on the handle on the AppImage's mount, but the runtime also waits on a pipe Wheel inherits, and the installed copy still inherited that, so the downloaded image stayed mounted and its runtime kept running. Now no inherited handle is passed on.

## 0.4.1 — 2026-10-18

### Fixes

- **Installing or updating from Downloads no longer leaves the old AppImage running.** A program Wheel started inherited an open handle on its AppImage mount, so the downloaded image stayed mounted and its runtime (about 20 MB) kept running.

## 0.4.0 — 2026-10-18

### Fixes

- **Copying no longer costs CPU.** Wheel reads the clipboard only when the wheel opens. Before, every copy cost about a second of CPU and pulled the copied item (passwords included) into Wheel's memory even if the wheel was never opened.
- **Tray hand-back is quick again.** When Arcade Tools takes over the tray, Wheel's own icon now leaves in about 12 ms; under constant copying it used to linger for up to a second.
- **The Linux AppImage bundles libOpenGL** and CI checks for it, so Wheel starts on systems without the host library.
- **Newly installed apps and their icons appear** without restarting Wheel.
- **Commands sent while Wheel is starting are answered**, and startup is faster (benchmark 354 → 227 ms).
- **Settings is released 10 s after you close it** (about 134 MiB instead of 196–204 MiB, and no growth per open).
- On X11 the hint suggests a desktop key binding instead of a Wayland portal.
- Logs are kept when Wheel starts without a terminal.
- Built against Arcade Link commit `2fc7c91` (vendored Qt client).

## 0.3.1 — 2026-10-15

### Fixes

- **App icons load in the Linux AppImage.** The AppImage now bundles Qt's SVG icon engine (`iconengines/libqsvgicon.so`), so SVG-only theme icons (Files, Celluloid, Calculator and the generic fallback) no longer show a grey placeholder. CI extracts the AppImage and checks the plugin is present.
- **Wheel follows your icon theme.** When Qt cannot load the desktop's platform theme plugin (for example qtengine or qt6ct from inside the AppImage) and falls back to `hicolor`, Wheel reads the icon theme from the configured platform theme (qtengine, qt6ct/qt5ct), then GNOME settings, KDE and GTK 3, and uses the first one that is installed.
- **Settings fits smaller windows.** Pages no longer run past the right edge in tiled or small windows: the Actions panel moves below the preview when narrow, pages scroll vertically, the sidebar scrolls on short windows, and the minimum window size is 800×560. A new offscreen test checks every page at several sizes.
- The Settings footer shows the real application version instead of `0.2`.

## 0.3.0 — 2026-10-14

### Arcade Tools hub support

- Keep Windows Settings and the installer on one receipt-owned login shortcut, guard Link manifest cleanup when uninstalling old copies, and remove the macOS executable symlink during bundle uninstall.
- Bundle the complete user guide on every OS and check installed Windows/macOS copies, including moved-bundle repair and successor ownership. Preserve pinned vendor bytes during Windows checkouts.
- Adopt Arcade Link v0.3.0 (protocol 1), including commit-pinned Qt install, tray, accelerator and shortcut modules, vectors, shared strings and Windows/release assets.
- Add settings, restart, menu, shortcut rebind and portable settings transfer methods, advertised in `describe.methods`; manifests carry menu, docs, logs and install metadata.
- Hide Wheel's tray while Tools hosts it, with a bounded startup gate, immediate crash/quit recovery, Link-off/exclusion handling and restart grace.
- Add the shared first-run AppImage install/update/open flow, per-file dismissal, receipt-based install/uninstall/repair/status CLI, macOS move-to-Applications and Tools-managed update handoff. Start at login is optional; shell profiles and quarantine are preserved.
- Use the shared per-user Windows installer for receipts, CLI shims, PATH, and optional login shortcuts; mark the ZIP portable in release metadata.
- Export allowlisted portable settings without secrets or device identity; validate imports, save a private backup and apply live. File operations run on workers.
- Publish the hold trigger in canonical notation and add Qt method/install/tray regression tests, isolated lifecycle checks, user documentation, and CI vendor/shortcut/doc validation.

### Added

- **Arcade Link.** Wheel joins the other Arcade apps through the vendored Qt module (Arcade Link `v0.2.0`): it publishes a manifest and listens for `wheel.show` and `wheel.add_action`. An added action always opens a draft in Settings and needs a chosen slot and confirmation.
- **Arcade actions in the picker.** Box tools, presets and saved pipelines, and Lens, Look and Clipboard actions can be bound to slots, with the clipboard, a Lens selection or a file-manager selection as input. The picker shows each action's effects, with ↗ for actions that send content out. Missing or disabled peers leave saved slots in place with a reason.
- **Connected apps** settings: a master switch, per-app toggles, Get links (through Arcade Tools when installed) and diagnostics.
- **Arcade Shelf and Arcade Find** (Arcade Link `v0.2.0`): both appear in Connected apps with their glyphs, accents and Get links, and their actions can be bound to slots (`shelf.show` for a collection, `shelf.add` with a selection, `find.show` with clipboard text or a file selection).
- **Release metadata.** Releases include `arcade-release.json` and one combined `SHA256SUMS.txt` for Arcade Tools.

### Fixed

- The tray icon now appears when the tray host starts after Wheel (common at login).
- Manifest updates after the first one failed on Windows (fixed in the vendored module).
- The Settings hint wraps beside long saved shortcuts.

## 0.2.0 — 2026-10-04

Builds of this version are published automatically from `main` as `v0.2.0+build.N`. See [Packaging and releases](docs/dev/packaging.md).

### Added

- **macOS support (13+, Apple Silicon and Intel).** A registered global keyboard shortcut supplies press and release events. Application discovery, launch/focus, the overlay across Spaces and fullscreen apps, screenshot and sleep actions, and start on login (from Applications) are implemented. Mouse, media, and modifier-only triggers and other system actions are not available on macOS yet.
- **Installers.** CI builds a Windows setup EXE and portable ZIP, a Linux AppImage, and macOS DMGs for both architectures, each with a SHA-256 checksum. Every package is smoke-tested before upload.
- **Automatic releases.** Every successful build on `main` publishes a stable GitHub Release. Explicit `vX.Y.Z` tags still publish that exact version. Interrupted uploads leave a draft that the next run finds and completes.
- **Single-click center gesture.** A single left click in the wheel's hub can now run its own group of up to 16 apps or actions, configured under **Settings → Center gestures** like double-click, triple-click, and long press. When double- or triple-click is also enabled, a single click waits for the click interval before running; releasing the trigger runs it immediately.

### Unchanged

- With no single-click group, a single center click still closes the wheel. Holding the trigger and releasing it in the center without clicking still just closes the wheel.
- Existing configurations get a disabled single-click group automatically; no migration is needed.

### Fixed

- **Windows:** the pointer now moves to the wheel center when the wheel opens, matching Hyprland. Before, the wheel was drawn at the screen center while the pointer stayed put, so the first small movement could select a slot and releasing would launch it instead of cancelling.
- **Windows:** Settings no longer shows "Shortcut needs attention" while the trigger works. The backend now reports a "Ready" status like Linux does.
- **Windows:** shortcuts recorded in Settings for Page Down, Insert, Print Screen, Num Lock, Scroll Lock, Menu, and the volume and media keys are accepted. Unsupported shortcuts are now rejected before they are saved, instead of being saved and leaving the trigger disabled.
- **Windows:** changing the trigger while it is held cancels the wheel instead of running the current selection.
- **Windows:** the keyboard trigger runs on its own thread. Windows silently removes a low-level keyboard hook whose thread is busy for too long (for example while refreshing the application list), which disabled the trigger until restart.
- **Linux:** "Media Stop" and "Toggle Media Play/Pause" can be used as triggers.
- **Linux:** turning start on login off and on no longer leaves a backup copy in `~/.config/autostart` each time, and a quick toggle can no longer fail with "Could not back up the Arcade Wheel autostart entry". Hand-edited entries are still backed up before being replaced.
- **Hyprland:** if the compositor event socket is lost, it reconnects, and the pointer still moves to the wheel center. Before, the pointer could stay where it was for the rest of the session.
- **Start on login** now matches the system. Settings shows whether the login entry actually exists, and importing a configuration or resetting to defaults turns the entry on or off to match.
- **Screenshot** actions wait for the wheel to leave the screen so it isn't captured.
- Older configuration files are upgraded on disk when loaded. Before, the upgrade was redone on every start, and entries without IDs got new IDs each time.
- **Restart** keeps the running instance if a new one can't be started, instead of quitting.
- Appearance sliders no longer extend past the values the wheel can display (icon size, segment depth, selected scale).
- **Linux AppImage:** start on login and **Restart** use the `.AppImage` file itself instead of its temporary mount, which disappears when the app exits.

### Changed

- Dragging a slider in Settings still updates the wheel immediately, but the configuration is written once the slider settles (about 250 ms) and on exit, rather than on every step.
- On Linux, the command socket used by `--status`, `--show`, and other commands moved from the shared `/tmp` directory to the per-user runtime directory, so another local user can't take its name. When upgrading, quit the old instance before starting the new one.
- `--help` lists every command.
- Removed unused code (`WheelLogic::clampCenter` and its tests, `LinuxBackend::updateOverlayScreen`); the wheel is always centered on the screen.
- The Linux trigger tests skip with an explanation, instead of failing, when the build directory is under `/tmp`.
- The command action help text says that `~` and environment variables aren't expanded.
- Linux builds require LayerShellQt 6.4 or later.
- The Windows package is named `ArcadeWheel-<version>-Windows-x64` and bundles the Visual C++ runtime, so the per-user installer runs without administrator rights.

### Documentation

- Rewrote the README for the open-source release: features, requirements (Qt 6.8+), build, usage, CLI reference, configuration, platform notes, layout, and contributing.
- Updated the architecture notes for schema version 3, center gesture recognition, and how the wheel is positioned.
- Added single-click checks to the manual release checklist.
- Added [packaging and release documentation](docs/dev/packaging.md) and download instructions to the README.
- Added macOS to the architecture notes and the manual release checklist.
