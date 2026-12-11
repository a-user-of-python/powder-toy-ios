# Changes in this fork (GPLv3 §5 notices)

This repository is an **unofficial port** of The Powder Toy to iPadOS.
Upstream: <https://github.com/The-Powder-Toy/The-Powder-Toy>, release tag
**v100.1.400**. The first commit of this repository is the unmodified
upstream source of that tag. Every change made by the port is listed below;
changed code is also marked with `[port]` comments in the source. This list
is the change notice required by §5(a) of the GNU General Public License,
version 3, under which the whole work remains licensed (see `LICENSE`,
reproduced verbatim from upstream).

Approx. dates for all entries: December 2026.

## Build system

- `meson.build` (top level)
  - Reads a new Meson external property, `tpt_ios`, from the cross file.
  - On iOS: defines `TPT_IOS=1` for all C++ code and links the iOS
    frameworks SDL2 needs (Foundation, UIKit, CoreGraphics, CoreMotion,
    CoreAudio, CoreVideo, QuartzCore, AudioToolbox, AVFoundation, Metal,
    OpenGLES, GameController, CoreHaptics) explicitly, because they do not
    propagate through the pkg-config files Meson consumes.
- `src/meson.build`
  - iOS now gets the configuration upstream reserves for Android:
    `DEFAULT_TOUCH_UI=true` (touch UI by default; this switches on
    drag-panning with momentum in `ScrollPanel`, upstream's own touch
    support) and `FORCE_WINDOW_FRAME_OPS=forceWindowFrameOpsHandheld`
    (fullscreen, non-resizable window logic).
- New directory `ios/`:
  - `build-deps.sh` — cross-builds the dependencies for iOS arm64 from
    source (SDL2 2.32.8, Lua 5.2.4, FFTW 3.3.10 single-precision,
    libpng 1.6.44, jsoncpp 1.9.6) into a prefix with pkg-config files.
    zlib and bzip2 come from the iOS SDK. If SDL2's CMake install does not
    provide `libSDL2main.a`, the script compiles upstream's UIKit main
    entry point into one so `sdl2.pc` resolves.
  - `gen-cross.sh` — generates the Meson cross file and compiler /
    pkg-config wrapper scripts for the iphoneos SDK. The cross file
    describes the host as darwin/aarch64 (so upstream's macOS code paths
    are reused) and sets `tpt_ios = true`.
  - `Info.plist` — the app bundle's property list (bundle id
    `com.user.powdertoy`, fullscreen, file sharing enabled so the data
    folder is visible in the Files app).
  - `package-ipa.sh` — assembles `Payload/Powder.app` and the unsigned
    `.ipa`, rendering app icons from upstream's pre-rendered icon with
    `sips`.
- New `.github/workflows/build-ios.yml` — GitHub Actions workflow (standard
  macOS runner) that builds the dependencies, configures with Meson
  (`-Dhttp=false -Dlua=lua5.2 -Dcan_install=no`), builds, packages and
  uploads the unsigned IPA as a run artifact. No signing material is used
  or stored in this repository.

## Configuration choices (no upstream code changed)

- **HTTP is disabled** (`-Dhttp=false`), so libcurl is not needed. Effect:
  the online save browser, accounts, comments, tags and update checks are
  unavailable in this port. Local saves, stamps and the full simulation
  are unaffected. This is a deliberate v1 cut to keep the iOS dependency
  set buildable; it may be revisited.
- **Lua 5.2** is used (a configuration upstream supports, e.g. for its
  Emscripten build) instead of LuaJIT.
- File/URL association setup is disabled (`-Dcan_install=no`), as on
  upstream's other non-desktop platforms.

## Source changes

- `src/PowderToy.cpp`
  - On iOS, SDL's touch↔mouse event synthesis hints are turned off,
    because the port translates finger events itself (below); otherwise
    every input would arrive twice.
- `src/PowderToySDL.cpp` — the touch layer (all of it inside
  `#ifdef TPT_IOS`):
  - Finger events are translated into the same engine mouse calls the
    desktop event cases make: tap = left click; drag = left-button drag;
    long press (450 ms, still) = middle click (pick/sample element);
    two-finger tap = right click; pinch = mouse wheel at the midpoint
    (brush size); two-finger drag = mouse wheel at the midpoint
    (scrolls panels). Finger coordinates are converted with
    `SDL_RenderWindowToLogical`, the same conversion the mouse path
    effectively uses.
  - While a one-finger drag draws in the simulation, the game's own zoom
    window (desktop magnifier) is switched on so the finger does not
    hide the cells being placed, and switched back off at the end of the
    stroke unless the user had enabled it themselves.
  - A per-frame `TouchUpdate()` call in `EngineProcess` drives long-press
    detection.
- `src/gui/game/GameController.h`, `src/gui/game/GameController.cpp`
  - Added a trivial `GameController::GetZoomEnabled()` getter (forwards
    to the model) for the touch layer's zoom-window handling.
- `src/gui/game/GameView.h`, `src/gui/game/GameView.cpp`
  - On iOS, a press that starts on the bottom tool strip and turns into a
    horizontal drag (the strip scrolls by following the pointer) no
    longer selects the tool under the finger when released; the release
    is delivered outside the window so no tool button treats the scroll
    as a click.
- `src/common/platform/DdirCommon.cpp`
  - On iOS, the default data folder is the app's `Documents` directory
    (via `$HOME`) instead of SDL's Application Support path, so saves,
    stamps and screenshots are visible in the Files app.
- `src/common/platform/Darwin.cpp`
  - On iOS, `Platform::OpenURI` is a no-op: iOS has no `open` command or
    shell to run it with, so links in dialogs do nothing.

## Deliberately unchanged

- All simulation code, elements, tools and upstream UI logic.
- `LICENSE` (GPLv3, verbatim) and all upstream copyright notices.
- Scroll behaviour in dialogs: upstream's own TouchUI mode already
  implements drag-panning with momentum in `ScrollPanel` (used by the
  save browser, element search, options and other dialogs); the port
  simply enables it.

## Known limitations of the port

- No online features (HTTP disabled, see above).
- No mouse hover on iPad: interface elements that only reveal
  information on hover (some tooltips) require a tap elsewhere; nothing
  functional depends on hover, but tooltip text is less discoverable.
- Keyboard shortcuts are unavailable without a hardware keyboard, except
  where the UI already provides buttons (the bottom bar covers open,
  save, pause, options, search and similar). Text fields do raise the
  iOS software keyboard through SDL's text input.
- The exact placement cell under a drawing finger is partly obscured by
  the finger itself; the zoom window (above) mitigates this.
- Save data lives in the app's Documents folder; there is no separate
  in-game "export" feature beyond that.
- A `.gitignore` was added for the port's local build directories
  (`.ios-deps/`, `.ios-cross/`, `build-ios/`, `.deps-work/`).
- The Lua 5.2.4 dependency is patched at build time in `ios/build-deps.sh`:
  `loslib.c`'s `system()` call (unavailable on iOS) is replaced with a
  constant failure result, so Lua `os.execute()` reports failure instead
  of running shell commands. Only the dependency is patched, not TPT.
- The build sets `-Dplatform_clipboard=false`: upstream's macOS clipboard
  backend needs the Cocoa framework / NSPasteboard, which do not exist on
  iOS. The game then uses upstream's own in-process clipboard backend
  (`Local.cpp`), so copy/paste of simulation data works inside the app;
  only cross-app/cross-window clipboard transfer is unavailable.
- Apple Pencil support in the touch layer (`src/PowderToySDL.cpp`):
  SDL2's UIKit backend cannot distinguish Pencil from finger by device
  type (both are `SDL_TOUCH_DEVICE_DIRECT`), but it forwards the raw
  `UITouch.force` as the touch event pressure, and on iPad a finger
  always reports force 0 while a Pencil reports its real force. A slot
  that reports pressure is therefore treated as a Pencil: it begins
  drawing on the first motion event (no drag threshold), at the exact
  tip position, and the finger magnifier (auto zoom window) is never
  enabled for it — and is switched back off if a stroke is classified
  as Pencil after it began. Optionally, the pref
  `Touch.PencilPressureBrush` (default off) maps Pencil pressure to
  brush size during a stroke (0.5x–1.5x of the chosen size, restored
  afterwards); this uses a new `GameController::GetBrushSize()` getter
  (`src/gui/game/GameController.h/.cpp`, a pure addition mirroring the
  existing `SetBrushSize`). Pencil hover is not available through
  SDL2 touch events and is not supported.
- Build fixes found by CI: the iOS link now adds `-lz` (libpng's zlib
  symbols did not propagate through the pkg-config files), and the
  SDL2main stub built by `ios/build-deps.sh` defines
  `SDL_MAIN_HANDLED` so `SDL_main.h` does not rename the stub's own
  `main()` to `SDL_main` (which left the executable with no `main`).
- CI: the dependency prefix (`.ios-deps`) is cached with
  `actions/cache`, keyed on the hash of `ios/build-deps.sh`; the
  workflow logs the cache-hit result each run. The game itself is
  always compiled and packaged in full.
- The link also needs SDL2main (it provides `main()` on iOS): `sdl2.pc`
  does not list it, so `ios/build-deps.sh` now appends `-lSDL2main` to
  the installed `sdl2.pc`, and `ios/gen-cross.sh` no longer sets
  `cmake_prefix_path`, so Meson resolves SDL2 through pkg-config like
  every other dependency here.
- `ios/Info.plist` declares `UIDeviceFamily` (iPhone and iPad) and
  `MinimumOSVersion` 15.0: without a device family, iOS would run the
  app in the letterboxed iPhone compatibility mode on iPad instead of
  fullscreen at the native resolution.

## Port v100.1.1 — fixes from the first device test

Changed in `src/PowderToySDL.cpp` (all inside `#ifdef TPT_IOS`):

- **Pencil taps now register as clicks everywhere.** The first build
  gave a pressure-classified Pencil slot a drag threshold of zero, so
  the first micro-motion of any Pencil tap began a "drag": a mouse-down
  was forwarded at once and motion events streamed for the rest of the
  tap. The upstream UI cancels clicks for moved presses — a
  `ScrollPanel` in TouchUI mode treats a moved press as a pan and
  clears its child buttons' pressed state, and a `Button` cancels its
  pending click if the pointer leaves it while pressed — so no palette
  entry, menu item or dialog button could be tapped with the Pencil.
  A Pencil press now has a small drag threshold (3 logical px, vs a
  finger's 6): below it no mouse events are forwarded, and the release
  synthesises the same clean down/up click a finger tap produces,
  delivered at the exact tip-down position. A stroke still presses at
  the exact tip-down point (the drag begins there retroactively), the
  finger magnifier is still never enabled for a Pencil, and the
  optional pressure-brush behaviour is unchanged. This supersedes the
  "begins drawing on the first motion event (no drag threshold)"
  wording in the Apple Pencil entry above.
- **The game fills the iPad screen in landscape.** The renderer logical
  size is the game's fixed 612×384; SDL letterboxes that inside the
  iPad's display aspect (e.g. 2360×1640), which left black borders
  around the game. `blit()` now presents the texture stretched over
  the full renderer output when the output is landscape (about a 1.11×
  vertical stretch on an 11″ iPad), restoring the logical size before
  returning so touch and text-input coordinate conversion still happen
  in the game's own 612×384 space. Portrait keeps the letterbox
  (a ~2.3× vertical stretch would be required to fill it); the game
  remains fully usable in portrait.

## Port v100.1.2 — fix from the second device test

Changed in `src/PowderToySDL.cpp` (all inside `#ifdef TPT_IOS`):

- **The finger long-press pick now actually fires.** In the first two
  builds a press turned into a drag after only 6 logical px of movement
  (3 for a Pencil). A real fingertip's contact centroid migrates by
  millimetres as the finger settles after touchdown — 6 logical px is
  about 2.2 mm on an 11″ iPad — and trembles while held, so a genuine
  hold crossed the drag threshold long before the 450 ms hold time
  elapsed. The press then latched into a (usually invisible) draw
  stroke, and the long-press check, which only runs on a press that
  never started dragging, could never fire: holding a finger on an
  element never sampled it. A press is now undecided until it is
  released, held, or has wandered at least a *hold radius* from the
  touchdown point — 12 logical px for a finger (about 4.4 mm), 6 for a
  Pencil (its tip has no settle transient). Wander inside the radius
  forwards no mouse events and does not reset or pre-empt the hold
  timer, which still runs from the touchdown time; once a drag does
  begin it still presses retroactively at the touchdown point, so no
  drawn content or scroll displacement is lost to the deferral. This
  supersedes the threshold figures in the v100.1.1 entry above (the
  v100.1.1 click-integrity fix is unchanged in kind: below the radius,
  still no motion is forwarded during a press, so taps — finger or
  Pencil — still synthesise clean clicks).
- **The pick is delivered at the touchdown point.** The long press
  previously sent its middle click at wherever the contact centroid
  had settled, which could be a few px from the element the user aimed
  at and could sample a neighbouring element, or nothing. It now fires
  at the recorded touchdown position, like a Pencil tap. The down/up
  pair was already a complete click for this path: upstream's sample
  tool acts on the mouse-down (it makes the sampled element the active
  one, visible in the bottom bar's selected-element slot), and nothing
  on the up undoes it.

## Port v100.1.3 — fixes from the third device test

Changed in `src/PowderToySDL.cpp` (all inside `#ifdef TPT_IOS`):

- **Display and input now share one transform — and a correction.**
  The v100.1.1 entry above says the full-screen stretch left touch
  conversion unaffected because the logical size was restored before
  `blit()` returned. **That claim was wrong, and this entry supersedes
  it.** Restoring the letterbox logical size is precisely what broke
  the mapping: the picture was presented stretched over the full
  display, but every pointer conversion kept describing the
  letterboxed image. The vertical error was zero at the screen centre
  and grew toward the edges — about 20 logical px at the top and
  bottom edges on an 11″ iPad — so drawing with the Pencil drifted
  further from the tip the further it moved from the centre. The
  renderer state (viewport + scale) is now the single transform for
  presentation and for every conversion: in landscape, `blit()`
  installs a full-output viewport with a non-uniform scale of
  (outW/612, outH/384) and *leaves it installed* after presenting, so
  `TouchToLogical`'s `SDL_RenderWindowToLogical`, SDL's own mouse-event
  conversion (for a paired mouse/trackpad; touch generates no mouse
  events in this port) and `SetTextInputRect`'s
  `SDL_RenderLogicalToWindow` all invert the same mapping the picture
  was drawn with. Portrait still uses the letterbox state for display
  and input alike. A self-check runs once per output geometry (and
  logs to stderr): for the game corners, centre and edge midpoints it
  verifies that each point's window position is the same fraction of
  the window as the point is of the game, and that the touch entry
  point maps that position back to the point itself. Run against the
  v100.1.1 state, that check fails; against this build it passes.
- **The element palette is tappable again — same root cause.** The
  third device test found Pencil taps working on menus and dialog
  buttons but never selecting an element in the bottom tool strip.
  Auditing the palette's click path showed no palette-specific fault:
  the strip's `ToolButton`s are plain `Window` children and receive
  the same synthesised down/up sequence, through the same
  `Window::DoMouseDown`/`DoMouseUp` machinery, as the buttons that
  worked; the one `ScrollPanel` element grid (the element search
  dialog) was audited too — its pan only disarms child buttons when
  mouse-move events arrive during a press, which a tap never sends,
  and the panel is screen-centred, where the mapping error was ~0.
  The strip's distinguishing feature is its position: at logical
  y 353–371 of 384 it sits where the letterbox/stretch divergence
  peaked, about +18 logical px — the full height of its 18 px
  buttons — so every tap landed below the strip, on empty bar space
  or unrelated bottom-bar buttons, while mid-screen targets (error
  ≈ 0–6 px against 15–30 px targets) survived. Finger taps use the
  same conversion and were displaced identically; the shared-transform
  fix above covers both. No palette code changed.

## Port v100.1.5 — classic canvas with the modern zoom (branch `classic-zoom`)

This branch starts from port v100.1.3 — the last build before any
zoom: the classic single-screen simulation (612×384, upstream edge
rules, `.cps` saves) — and adds the modern zoom/camera that was
developed afterwards, without the infinite canvas. There are no
chunks, no world camera travel, no `.ptw` format and no
infinite/standard toggle on this branch; everything not listed here
is exactly as in v100.1.3 (online features off, Lua 5.2, Documents
data folder with file sharing, bundle id `com.user.powdertoy`,
minimum iOS 15, fullscreen). The bundle version is now 100.1.5
(`ios/Info.plist`; the upstream release this port is based on remains
v100.1.400).

What was ported, and from where:

- **Gesture layer** (pinch to zoom about the pinch midpoint,
  two-finger drag to pan, two-finger double tap to reset), first
  added in v100.1.4 — but not v100.1.4's implementation, which
  folded the zoom into the whole-screen present transform and so
  scaled the bottom bar, tool strip and menus with the sim.
- **Sim-only zoom mechanism** from v100.2.1, minus its chunk
  tiling: the view state (`viewZoom`/`viewPan`, 1×–8×) lives in
  `GameModel` (`SetViewZoom`/`PanViewBy`/`ResetViewZoom`/
  `ViewToSimPoint`/`SimToFramePoint`/`CheckViewTransform`),
  `GameView::OnDraw` samples the sim's rendered pixels through it
  (the tool strip column is copied 1:1 and all UI is drawn after, at
  normal size; brush/selection/stamp overlays follow the view), and
  `GameController::PointTranslate` converts sim points through its
  exact inverse while UI points are never converted.
  `GameController` forwards `ZoomViewAt`/`PanViewBy`/
  `ResetViewZoom`/`CheckViewTransform` for the touch layer, and
  `GameView::SnapAnchor` prevents double conversion of snap anchors
  while zoomed. The classic `RenderSimulation` is unchanged.
- **Finger-camera / Pencil-draws input routing** from v100.2.2
  (`src/PowderToySDL.cpp`): a finger touching down inside the sim
  rect with the game view on top is latched as a camera stroke —
  drags pan, taps and holds do nothing, and no event of the stroke
  reaches the engine as a mouse event. A single two-finger tap does
  nothing (no secondary placement); a two-finger double tap resets
  the view. The Pencil is the drawing tool: exact-tip placement at
  any zoom, taps are clicks everywhere, long-press pick, optional
  pressure brush. Finger behaviour outside the sim area (palette,
  bottom bar, dialogs, scroll panels, tool strip) is unchanged, and
  with a dialog or menu on top every touch is a UI touch.
- **Adaptation to the classic canvas:** v100.2.2's camera pan spent
  leftover delta on travelling the chunked world, including all of
  it at zoom 1. Here `TouchCameraPanBy` spends the delta only on
  the zoomed view's pan, which clamps the visible region inside
  the classic canvas; at zoom 1 panning does nothing, and a pan
  that reaches the canvas edge stops there. The world-travel
  remainder accumulator is gone with the world.
- The touch transform self-check (v100.1.3) now also runs
  `GameModel::CheckViewTransform` when a gesture settles: UI probe
  points must map identically at 1× and 8× and sim cells must
  round-trip through the view.
- `tests/classic_zoom_host_test.py` — a host test (no iOS SDK
  needed) that extracts the shipped zoom implementation from
  `GameModel.cpp`, compiles it against stubs, and checks the
  screen→sim mapping at 1×/2×/8× with pan, Pencil-tip cells, UI
  points staying unconverted, pan clamping at the canvas edges,
  and the input-routing guards in `PowderToySDL.cpp` (finger in the
  sim area produces no placement; Pencil produces placement; finger
  UI tap clicks).
