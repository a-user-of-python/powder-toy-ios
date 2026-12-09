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

## Port v100.1.4 — pinch zoom of the view

Changed in `src/PowderToySDL.cpp` (all inside `#ifdef TPT_IOS`):

- **Pinch zoom and pan of the view (new feature).** A pinch that
  starts in the simulation area now zooms the whole view from 1× to
  8×, centred on the pinch midpoint — the game point under the
  fingers stays under the fingers as the zoom changes — and a
  two-finger drag pans while zoomed. A two-finger double tap resets
  the view to full size; a plain two-finger tap still right-clicks
  (the double tap is recognised by timing: a second tap within
  400 ms resets instead of right-clicking, and a pinch or pan breaks
  the pairing). Whether a two-finger press counts as a tap is decided
  by movement, as elsewhere in the touch layer: it stays a tap while
  the pinch distance changes by at most 5% and the midpoint moves at
  most 14 window points. A pinch or two-finger drag that starts
  *outside* the simulation area keeps the previous behaviour (mouse
  wheel at the midpoint, for scrolling panels and menus) and does not
  move the view.
- **Gesture supersede: the pinch no longer resizes the brush.** That
  was the pre-v100.1.4 behaviour; brush size is now set only through
  the game's own brush menu/UI (and the optional Pencil pressure
  setting). The zoom window's wheel resizing is likewise no longer
  driven by the pinch.
- **One transform, extended — not a second one.** The zoom is folded
  into the same renderer state that v100.1.3 made the single
  display/input transform: the zoom-1 (base) state for the current
  output is captured from SDL's own state (scale read directly, the
  origin from `SDL_RenderLogicalToWindow`), and the zoomed state is
  installed as scale = base scale × zoom with a viewport of origin
  base origin − pan × scale and size game size × scale, so a game
  point is presented at baseOrigin + (point − pan) × scale and
  `TouchToLogical`, SDL's mouse conversion and `SetTextInputRect`
  invert that exact mapping at every zoom level and pan offset, for
  finger and Pencil alike. The pan is quantised to whole game pixels
  when installed (the granularity of a pixel game) and clamped so
  the visible region stays over the game (centred on it while the
  region is larger than the game, as in the letterboxed orientation
  at low zoom). The v100.1.3 self-check now probes the corners,
  centre and edge midpoints of the *visible region* and runs when
  the view settles after a zoom/pan gesture or a reset, as well as
  on output geometry changes: through the float conversion the
  probes must map back to themselves within 1 game px (through
  `TouchToLogical`'s integer event path, within 2 px, as before).
- **View layer only.** The simulation grid, element behaviour and
  saves are untouched by this change; the zoom state is not saved
  anywhere. In portrait the zoom applies over the letterboxed base
  exactly as in landscape.

## Port v100.2.0 — the infinite canvas (chunked world)

The fixed 612×384 world becomes an unbounded grid of chunks. The full
design, including the honest list of approximations, is
`docs/INFINITE-DESIGN.md`; deviations found during implementation are
recorded in its §12. In outline:

- **New files** `src/simulation/ChunkWorld.h` / `ChunkWorld.cpp`: the
  world owner. Each chunk is one classic screen (612×384 cells)
  simulated by one upstream `Simulation` instance; a sparse map holds
  chunks by integer chunk coordinates (world coordinates are int32
  cell coordinates end to end, so positions stay exact at any
  distance). Chunks allocate on write, are kept resident in an active
  box around the camera (window + 8-neighbourhood, at most 4×4), sleep
  as serialised `GameSave` snapshots after 600 idle ticks outside the
  box, and are hard-capped at **16 resident chunks** (least-recently
  active outside the box is force-slept; counters and console lines
  surface this, and the debug HUD shows resident/sleeping chunk counts,
  total particles and the camera position). One empty chunk instance
  measures ≈ 24 MB (the 235,008-entry particle array alone is
  12.6 MB), so the resident cap bounds world memory at ≈ 390 MB.
- **One change inside the engine**: `src/simulation/Simulation.h`
  gains inert members (`inChunkWorld`, `seamEscapes`) and
  `Simulation::move()` gains a `[port]` branch. Reason, established by
  probing the engine: upstream kills every particle that is in, or
  whose move ends in, the outer 4-cell frame, every tick, in every
  edge mode — so border handover by scanning can never see a live
  particle. When a sim belongs to the chunked world, `move()` instead
  clamps such a particle to the last interior cell and records a seam
  escape; the world hands it into the neighbouring chunk (full state
  preserved) right after the source chunk's tick. With
  `inChunkWorld == false` the classic behaviour is byte-identical.
  Heat crosses seams by pairwise equilibrium between the chunks'
  facing living-surface cells; air (pressure, velocity, fan velocity,
  ambient heat) crosses by pairwise averaging of the facing air
  cells/rows — a convex relaxation that cannot overshoot. Newtonian
  gravity stays per-chunk. Cross-seam interactions resolve up to one
  tick late; origin-region behaviour parity is approximate, never
  bit-parity.
- **Game integration** (`GameModel`, `GameController`, `GameView`):
  `GameModel` owns the `ChunkWorld`; its `sim` pointer is the *focus*
  chunk (the one containing the camera centre) that undo, Lua, signs
  and the HUD sample see. A full-frame update ticks the whole world;
  partial updates (particle debugger, Lua `updateUpTo`) keep the
  classic focus-chunk path. Tools route per point: strokes are
  replayed into every chunk they intersect in local coordinates
  (the engine bounds-checks every brush point), flood fill stays
  inside one chunk, stamps land split across the chunks they cover.
  The view composites every visible chunk into the frame (the camera
  not exactly on the origin chunk is the trigger; the origin view
  keeps the classic single-sim render path). Threaded rendering is
  disabled once the world has more than one chunk. Camera travel:
  two-finger drag at zoom 1 moves the world camera (content follows
  the fingers; at zoom > 1 the drag keeps panning the zoomed view),
  and Shift+arrow keys step the camera on a hardware keyboard.
- **Saves**: world saves are a new container format (magic `TPTW`,
  `.ptw` extension): camera, tick count, and per chunk its key plus
  that chunk's own OPS serialisation. Standard `.cps`/`.stm` saves
  cannot represent the world; opening one starts a fresh world and
  imports it into the origin chunk. The local save dialog writes
  `.ptw` for world saves; the save-file plumbing (`SaveFile`,
  `Client::LoadSaveFile`, `LocalSaveActivity`) carries the raw world
  bytes alongside the focus chunk's `GameSave` (which still feeds
  thumbnails). Overwriting a `.ptw` writes the world container, not a
  single-chunk save.
- **Tests**: new `tests/chunk_tests.cpp` (Meson option
  `chunk_tests`, default off) — headless checks for chunk
  allocation/sleep/wake, exact multi-chunk world save/load
  round-trips, particle handovers through the full tick path with
  the count conserved, cross-seam heat conduction, air relaxation
  stability over 200 ticks, and a lone-origin-chunk regression. A new
  Linux CI workflow (`.github/workflows/chunk-tests.yml`, standard
  free runner) builds and runs them; the iOS workflow remains the
  whole-game compile gate.

## Port v100.2.1 — fixes from the fourth device test

Two defects, both in how the port presents the game (the engine and
the world model are untouched in kind):

- **Pinch zoom scaled the whole screen** (v100.1.4's design error):
  the zoom was folded into the SDL renderer's present transform, so
  the bottom bar, the tool strip and every menu grew with the sim.
  The zoom now lives on the game side, where the sim's pixels enter
  the frame. `GameModel` owns the view (zoom 1–8× and a pan, in
  window-cell coordinates); `GameView::OnDraw` samples the rendered
  sim through it when blitting into the frame — the tool-strip
  column is copied 1:1 and everything else in the frame is drawn
  afterwards at its normal size. Pointer conversion is the exact
  inverse (`GameModel::ViewToSimPoint`, applied inside
  `GameController::PointTranslate` after the magnifier's own
  mapping, which keeps precedence inside its window): points in the
  sim rect convert through the view, points in UI areas are never
  converted, and the boundary is the sim rect itself — no dead band,
  no overlap. `src/PowderToySDL.cpp` is back to exactly the v100.1.3
  renderer state (the base stretch/letterbox only); the gesture
  layer forwards pinch/pan/reset to `GameController`
  (`ZoomViewAt`/`PanViewBy`/`ResetViewZoom`), so two-finger
  double-tap reset and two-finger-drag world travel at zoom 1 work
  as before. The transform self-check now covers both mappings: the
  base probes over the whole frame, plus
  `GameModel::CheckViewTransform` — UI probe points map identically
  at 1× and 8×, the sim rect's boundary is exact, and the visible
  region's corner/centre cells round-trip through the display
  sampling. Interaction overlays drawn in the frame (brush preview,
  selection dimming, stamp ghost outline) are converted through the
  same view; the stamp ghost's thumbnail is not drawn while zoomed
  (it is cell-scale pixels and cannot be scaled by `BlendImage`;
  the outline shows the true footprint). This entry supersedes the
  v100.1.4 entry's description of where the zoom lives; the gesture
  set it introduced is unchanged.
- **Black bars between chunks** (v100.2.0's compositing geometry):
  chunks were composited at the full classic pitch (612×384),
  including each chunk's outer 4-cell frame — and the engine kills
  every particle in the frame every tick, so each seam showed the
  two chunks' dead frames side by side: 8 permanently black cells at
  every boundary. Chunks now tile by their **interior**: the tiling
  pitch is 604×376 (`ChunkWorld::ChunkW/H`), the single world →
  sim-local conversion is `ChunkWorld::LocalOf` (its result is
  always an interior cell), compositing copies only each chunk's
  interior rect, and tool routing, sampling and stamp placement all
  go through the same conversion, so display and input cannot
  disagree about the geometry. The old origin-view fast path is
  gone (under interior tiling even the origin window spans up to
  four chunks); the window's chunks are always resident, so
  compositing always sees the whole window. Seam handovers are
  unchanged — their translations were already interior-consistent,
  and the new tests prove the tiling against them: world adjacency
  is local adjacency across seams (no gap, no overlap), and content
  created at the two world cells facing each other across a seam
  lands in the facing interior columns and is conserved while
  ticking. Cross-seam air relaxation now pairs the world-adjacent
  interior air columns (it paired the frame columns, which were the
  adjacent pair only under the old pitch); heat conduction already
  paired the living surfaces and is unchanged. `TPTW` world saves
  are now written as format version 2; version 1 files still load
  (per-chunk contents are identical — only the stored camera is
  interpreted under the new tiling, so a v1 world can reappear
  shifted by up to a frame width per chunk of distance from the
  origin). The active box can reach 5×5 chunks in rare camera
  alignments under the smaller pitch; the resident budget yields to
  the box in that case, as documented in `ChunkWorld.h`.

## Port v100.2.2 — fingers are the camera; the Pencil draws (fifth device test)

The device verdict on v100.2.1: panning with fingers was still
buggy — a finger drag meant to move the camera kept placing
elements. Every earlier build had shared one press path between
"move the camera" and "draw", separated only by thresholds and
timing, and the separation kept leaking. This version removes the
shared path. All changes are in the touch layer
(`src/PowderToySDL.cpp`) unless noted; the engine, the view mapping
and the chunked world are untouched in kind.

- **Fingers are camera-only in the simulation area.** A touch
  classified as a finger (no pressure reported) whose touchdown is
  inside the sim rect — with the game view on top; when a dialog,
  menu or activity window is up, every touch is a UI touch wherever
  it lands — is routed to the camera and latched there at the press
  decision (the hold-radius crossing in `TouchFingerMoved`):
  - a one-finger drag pans the camera (below) and nothing else;
  - a one-finger tap does nothing (no tap-to-place);
  - a one-finger hold does nothing (no finger long-press pick);
  - a single two-finger tap does nothing (the right-click /
    secondary-element placement it used to synthesise is gone); a
    second quick two-finger tap still resets the view, which is a
    camera action.
  A latched camera stroke has no path to an engine mouse event:
  `TouchFingerMoved` spends its motion on the camera and returns,
  `TouchFingerUp` ends it silently, and `TouchUpdate` never fires
  the long-press pick for it. The routing is decided once per
  stroke, from the classification and touchdown at the decision
  moment, and then latched: a stroke that begins as a finger stays
  camera-only even if it later reports pressure, and a Pencil
  stroke never pans.
- **The Pencil is the drawing tool, unchanged.** Exact tip
  placement and drawing at any view zoom, taps as clicks everywhere
  (palette, buttons, dialogs), long-press pick/sample, and the
  optional pressure-brush pref all behave exactly as in v100.2.1.
  Classification is still the pressure latch; a press that starts
  feather-light and latches the Pencil classification while held
  still gets its long-press pick, and one that latches it before
  the press decision draws.
- **One continuous camera pan.** The one-finger drag and the
  two-finger gesture's midpoint motion now share one pan
  (`TouchCameraPanBy`): the delta is spent first on the zoomed
  view's pan (as much as its clamp allows), and the remainder
  travels the chunked world's camera — so at zoom 1 a drag is pure
  world travel, and zoomed in, a pan that reaches the view's edge
  continues into world travel without lifting the finger. World
  motion goes through a remainder accumulator that only emits whole
  CELL steps (the world origin is snapped to CELL multiples): the
  v100.2.0 travel path passed raw cell deltas through that snap and
  silently lost up to 3 cells of nearly every motion event, so slow
  drags barely travelled; now every fraction of a step is kept and
  spent. Chunks wake and load as the camera moves, through the same
  `PanWorldCamera` path as before. Pinch zoom anchoring (the cell
  under the midpoint stays under it) and two-finger double-tap
  reset are unchanged.
- **Finger UI behaviour is unchanged.** Taps and drags outside the
  sim area — the palette and bottom bar (which live outside the
  rect), scroll panels, dialogs — click, select and scroll exactly
  as in v100.2.1, and two-finger gestures that start outside the
  sim area, or while another window is on top, still emit mouse
  wheel steps for panels and menus. One casualty, deliberately: the
  finger auto-magnifier (the zoom window that used to follow a
  drawing finger) no longer engages, because fingers no longer
  draw; the zoom window remains available from the game's own
  controls.

## Port v100.2.3 — the one-cell black bar at chunk seams (sixth device test)

The device verdict on v100.2.2: cross-chunk continuity works (sand
flows into the next chunk and keeps falling; nothing loops), but a
black bar about one cell wide still showed at chunk seams wherever
content pressed against them. The compositing was not the cause —
extracting it and testing it directly (below) shows the composed
picture is pixel-exact. The cause was in the seam clamp of the
`[port]` branch in `Simulation::move()`
(`src/simulation/Simulation.cpp`):

- When a particle's move ends in the chunk's frame, the branch
  clamps it to the last interior cell and registers it there. It
  wrote the mover's particle-map entry **without checking whether
  that cell was already occupied**. Where content rests against a
  seam — a pile settling across it, a floor slab spanning it — the
  occupant of the last interior cell was overwritten in the map:
  still present in the particle list, but no longer registered, so
  the cell's physics and later map writes corrupted the seam column
  from then on. Reproduced headlessly: a metal floor slab spanning
  a seam, with sand poured across it, developed a hole in the floor
  at the seam column within 200 ticks; sand tunnelled through the
  hole and the pile's surface dipped into a groove exactly at the
  seam — the on-screen bar.
- **Fix:** the clamp now checks the target cell first (in the
  particle map, or the photon map for energy particles). If another
  particle holds it, the move is refused — the particle stays in
  the cell it came from, registered there, and no seam escape is
  recorded, exactly as if the seam were a wall. If the cell is free
  (or the mover's own), the clamp, registration and escape record
  are unchanged. The handover machinery in `ChunkWorld` (which
  already refused occupied destination cells) is untouched, as is
  the touch layer.

Supporting change, so this class of bug is testable headlessly:

- `src/graphics/Renderer.{h,cpp}` — new
  `Renderer::RenderChunkedWorld`, the compositing loop extracted
  unchanged from `GameView::RenderSimulation`
  (`src/gui/game/GameView.cpp` now calls it). The headless chunk
  tests composite through the exact production code path.
- `tests/chunk_tests.cpp` — three new tests (suite: 204,688 checks,
  0 failures):
  - *Seam clamp integrity:* the floor-and-pour scenario above;
    afterwards the floor is intact in the map at every slab cell,
    no sand exists below the floor inside the slab's span, no
    particle in any chunk is orphaned from the map, and handovers
    did occur (the seam really was exercised).
  - *Seam flow, all four directions:* a particle driven out of each
    edge arrives in the correct neighbour's first interior band,
    conserved, never wrapped into the source chunk.
  - *Compositing:* a 2×2 block of chunks filled completely with
    metal composites pixel-identical to the chunks' own renders at
    four camera positions; at the aligned camera there is no black
    pixel anywhere in the window (the seam columns and rows
    included), and sampling the composite through the game view's
    non-integer zoom sampler (zoom 1.5) shows no fully-black column
    or row.

## Port v100.2.4 — seams the simulation itself cannot see (seventh device test)

The device verdict on v100.2.3, with a screen recording: the black
bar is gone, but "continuity still sucks — you can tell the
difference between areas very vividly." In the recording, a powder
cloud (ANAR) expanding across a four-chunk corner develops a clear
cross: density and behaviour differ per quadrant, with the seam
lines standing out against the rest of the cloud. The cause was
not the handover machinery and not the compositing — it was what
each chunk could see *while* it simulated:

- Everything cross-chunk (particle handover, heat conduction, air
  relaxation) happened **between** ticks. During a tick, a chunk's
  outer 4-cell frame read as empty space, so particles at a seam
  piled, spread, fell, displaced and reacted as if the seam were a
  soft wall/void — a pile settling across a seam grew a groove
  along it, and cloud material accumulated on the seam lines
  instead of spreading through them. Decisions made blind cannot
  be repaired by handing particles over afterwards.
- The air update made it worse: it damps pressure/velocity toward
  the frame values at blocks 0, 1, XCELLS−2 and XCELLS−1 on every
  tick. Under the interior tiling, blocks 1 and XCELLS−2 are
  *living interior* blocks, so every seam also carried a pressure
  sink, and the ambient-heat update forced the same blocks to
  ambient — the four quadrants of a cloud genuinely were breathing
  different air.

**Fix — a per-tick halo (ghost cells), the classic remedy.**
`ChunkWorld::TickAll` now wraps each chunk's tick
(`src/simulation/ChunkWorld.cpp`, design note §12 item 10):

- Before the tick, the frame's air/heat block values (pv, vx, vy,
  hv and the force fields) are copied from the world-adjacent
  blocks of the neighbouring chunks, and ghost copies of the
  neighbours' facing interior particle band are installed in the
  frame cells — full particle state, so every property the engine
  consults (type, temperature, life, ctype) reads true values.
  Fields go in before `BeforeSim` (its air update consumes them);
  particles right after it (its map rebuild would erase their
  registrations, since it rebuilds from the real particles alone).
- Ghosts live at the top of the particle array, in slots the
  allocator cannot hand out while a halo is installed
  (`Simulation::haloBase`, `Parts::allocCeiling`). They are never
  iterated, never counted, never saved, and are removed again
  before the chunk's tick ends — rendering, tools, saves and
  snapshots never see one.
- Modification rule (the copies are refreshed from their owner
  next tick anyway): writes aimed at a ghost are dropped by
  `[port]` guards in the engine — killing or changing a ghost's
  type is a local no-op, a spark never replaces one, and a
  displacement swap against a ghost is refused, as if it were
  immovable. Heat conduction is the one deliberate exception: it
  *reads* ghosts, so heat flows across the seam during the tick;
  the ghost's own temperature write is dropped with the copy.
- Moves ending in the frame still transfer ownership through the
  existing escape/handover path, unchanged; a move into a
  ghost-occupied frame cell is refused by the same occupancy logic
  that covers interior cells. The pairwise seam air relaxation
  and facing-cell heat conduction are kept — with the halo they
  relax values the tick already saw, and their equilibrium (both
  sides equal) is a fixed point of the combined update, so nothing
  is double-counted.
- The air update's edge damping and ambient forcing are skipped
  for chunks in the world (`Air::update_air`/`update_airh`, one
  `[port]` condition each): those blocks are interior now, and
  the halo supplies their boundary values instead.
- Cost is O(perimeter) per chunk per tick, allocation-free in the
  tick loop (one reused slot list); the 16-resident-chunk budget
  and memory story are unchanged. Absent or sleeping neighbours
  leave their part of the frame empty, exactly as before.

What remains approximate, stated plainly: a ghost is a snapshot
taken when the chunk ticks, and chunks tick in a fixed order, so a
neighbour that ticks later in the round is seen as of its last
tick — cross-seam effects can still resolve up to one tick late.
A displacement that would swap two particles across the seam is
refused; the mover waits, then crosses by handover instead.
Newtonian gravity is still per-chunk, and air is still per-chunk
plus the pairwise relaxation.

Tests (`tests/chunk_tests.cpp`; full suite on the shipping commit:
204,842 checks, 0 failures — and the new tests were verified to
fail on the v100.2.3 code):

- *Pile surface:* the v100.2.3 pour scenario, measured as a
  surface: before the fix the seam columns sat 5½ cells below the
  interior surface (a groove at the seam); with the halo the seam
  mean is within a cell of the interior mean and no seam column
  dips.
- *Cloud continuity:* the device scenario — an ANAR disc at a
  four-chunk corner, measured at ticks 120 and 150 by the
  seam-band population of rings around the cloud's centroid
  against a seamless single-chunk control. Empty-frame build:
  corner −0.085/−0.091 vs control −0.022/−0.018 (material piled
  onto the cross). Halo build: corner −0.002/−0.010 vs control
  −0.022/−0.008 — the seam band is statistically indistinguishable
  from the control's.
- *Halo conservation:* a busy 2×2 world (water pool and sand
  piles across the seams, a spanning floor, loose dust) ticked
  300 times. The empty-frame build lost particles at seams in
  this scenario (count mismatches at four of six checkpoints);
  the halo build conserves the count exactly at every checkpoint,
  both directions of the particle↔map consistency hold in every
  chunk, genuine handovers still occur, and a TPTW save/load
  round-trip afterwards is exact — ghosts never leak into saves.
- *Support pocket:* a grain resting in a notch whose supports are
  split across the seam stays put in both orientations (this
  geometry is also held by the v100.2.3 clamp refusal; the test
  pins the behaviour).

## Port v100.2.5 — performance pass, and a standard-mode toggle

Two independent changes, one version.

### Falling particles no longer cost what they did

With a lot of falling particles the infinite world lagged: a stream
falling forever keeps spawning chunks below it, and every resident
chunk was simulated, in full, every tick, one after another.

Benchmark first (headless scene in `tests/chunk_tests.cpp`: a
checkerboard sand slab of 144,960 particles across the top row of
chunks, 60 timed ticks after warmup, medians of three runs,
back-to-back on the same machine — a throttled shared VM, so the
absolute numbers are soft; the ratios are the measurement):

| build | ms/tick |
| --- | --- |
| v100.2.4 (serial) | 343.96 |
| v100.2.5, 1 thread | 348.07 |
| v100.2.5, threads = auto (4) | 312.29 |

Re-measured on the shipping code on a quieter day: 254.60 ms/tick
at one thread vs 226.22 at auto — the same ≈10–11% from threading.
That is what this VM gives; the iPad's cores are not shared and not
throttled, so the device gain should be larger, but it is
**unmeasured on device** and stated as such.

What was implemented:

- **Parallel chunk ticking.** `ChunkWorld::TickAll` now runs in
  barrier-separated phases (halo field copies → `BeforeSim` → halo
  particle install → particle update → sequential escape drain →
  seam exchange → residency), and the per-chunk phases execute on
  a persistent thread pool sized to the hardware (clamped to 8,
  `ChunkWorld::SetThreadCount`). Halo and handover stay
  sequential/deterministic. Two honest semantics notes: halo
  snapshots are now uniformly post-`BeforeSim` for every neighbour
  (v100.2.4's serial order mixed pre- and post-tick snapshots by
  chunk order — the "up to one tick late" bound is unchanged), and
  escapes drain after all chunks have ticked rather than after
  each chunk.
- **Idle fast path.** A chunk with no particles, no pending EMP
  trigger, no Newtonian gravity and air exactly at its fixed point
  (no pressure/velocity anywhere, heat at ambient) provably ticks
  to itself, so its tick is skipped. It wakes the moment a
  handover, tool write or seam exchange touches it. In the
  benchmark scene this barely engages (42 skips per 70 ticks —
  falling sand disturbs the air below almost immediately); it is
  the provably-no-op subset of settled-chunk throttling and of
  air skipping, and it is all of either that this version claims.
- A deterministic-seed test hook (`ChunkWorld::SetRngSeedBase`,
  never set by the game): upstream seeds each simulation from
  `time(nullptr)`, including chunks spawned mid-run, which made
  exact replay comparisons impossible until the hook pinned every
  chunk's stream.

What was *not* implemented, on the profile evidence: broader
settled-chunk throttling (anything beyond the idle subset changes
behaviour — a settled-but-occupied chunk still conducts heat and
equalises air, and skipping that is an approximation, not an
optimisation); per-chunk render caching (in the falling-particle
scenario every chunk changes every tick, so the cache would never
hit where the lag is, and it touches the pixel-exact compositing
path); air/heat skipping for occupied chunks (elements write the
air fields from too many places to prove a skip is a no-op).

**No simulation behaviour change is the claim, and it is tested,
not asserted:** the whole v100.2.4 suite passes unchanged, plus a
new determinism test — two identical 2×2 worlds (floors, sand,
water, dust, seam-crossing bands) ticked 300 times, one serial and
one on four threads, end **bitwise identical**: same particle
count, same per-chunk particle states, same air state bit for bit,
same residency. Three suite bugs found and fixed along the way,
all in the tests rather than the engine: the determinism and
conservation tests now pin their RNG streams through the hook
above (both were flaky unpinned — `Reset()` creates the origin
chunk before a test can set the hook, so its stream stayed
time-seeded until the hook learned to reseed resident chunks;
with every stream pinned, the conservation scene is exact and
repeatable); the conservation count now includes sleeping
chunks' snapshots, so a budget force-sleep can no longer
masquerade as particle loss; and the seam-clamp test's
below-floor scan now covers the pour's footprint around the seam
instead of the whole slab — a seed sweep showed a grain
occasionally (1–2 grains in about a quarter of streams) rounding
a slab *end* and drifting under it, on the v100.2.4 build too,
which is legitimate physics the old scan misread as tunnelling.
Full suite on the shipping commit: **204,927 checks, 0 failures**.

### Infinite / standard mode toggle

Options gains an **Infinite world** checkbox:

- **On (default):** the chunked endless world, exactly as before,
  saved as `.ptw`.
- **Off:** standard mode — the classic single 612×384 screen,
  running one upstream `Simulation` exactly as upstream does
  (upstream edge rules, threaded rendering allowed again, classic
  rendering path), saved as `.cps`/`.stm`.

Switching **clears the current simulation** and starts the
selected world fresh — the checkbox's help text says so in plain
words. Simulation *settings* (edge mode, air, temperatures,
gravity mode, ambient heat, pretty powder) carry over; particles
and undo history do not. The choice persists
(`World.InfiniteMode`). Opening a `.ptw` while in standard mode
switches to infinite (fresh) and loads it there; opening a `.cps`
in standard mode loads it into the screen, and in infinite mode
imports it at the origin as before. New tests pin the standard
mode's foundations: a standalone simulation is not part of a chunk
world, sand falls off its bottom edge and dies (upstream edge
rule), a `.cps` save/load round-trip is exact, and the mode
preference round-trips. The `GameModel` wiring itself is verified
by the full app build in CI (the headless suite links the engine,
not the GUI layer).

## Port v100.2.6 — flowing sand crosses seams (eighth device test)

The device verdict on v100.2.5: sand spread near a four-chunk
corner still piled against one seam like a wall, and took about a
second to fall from one chunk into the next. The headless suite
was green; its seam scenes (a static settling pile, a low-density
expanding cloud) never ran a sustained dense particle flux across
a seam, so they could not see it.

Root cause, measured with new flowing-regime tests (a one-sided
sand pour across a vertical seam and the corner spread, each
against the identical scene in a standalone simulation): the
v100.2.0–v100.2.5 transfer staged every exiting particle into the
seam's last interior cell and recorded its escape only if that
cell was free. For the diagonal moves powders make, the staging
cell is a cell the grain never intended to enter, and in a dense
pile it is almost always occupied — ~3,000 staging refusals vs
~150 recorded escapes in a 460-tick pour — and most remaining
attempts were refused against halo ghosts frozen at their
snapshot occupancy. Seam flux measured 0.09–0.12 grains/tick
against the control's 0.26–0.34, and half the grains that reached
the seam never crossed. v100.2.4 fails identically: the design,
not the v100.2.5 phase restructure, was the cause.

Changed files:

- `src/simulation/Simulation.h`, `src/simulation/Simulation.cpp`
  - The `move()` frame branch no longer clamps/stages the mover:
    it records a *seam crossing* (`Simulation::SeamCrossing`) with
    the intended target, translated into neighbour coordinates,
    and leaves the particle in its origin cell.
  - `try_move()` records a blocked crossing when a move is
    refused only because the target holds a halo ghost, and a
    swap crossing when a displacement swap is refused against a
    ghost — the attempts are no longer dropped.
  - The `SeamEscape` queue is replaced by the crossing records;
    seam instrumentation counters are renamed/added accordingly.
- `src/simulation/ChunkWorld.h`, `src/simulation/ChunkWorld.cpp`
  - `DrainEscapes` is replaced by `ProcessCrossings`, a barrier
    step after every chunk has ticked (phase D of `TickAll`):
    records resolve in deterministic (cy, cx) chunk order and
    record order, in passes to a fixpoint (bounded at 8), against
    the neighbours' live post-tick state — free target → placed;
    swap record with a still-displaceable occupant → the two
    particles change places across the seam; otherwise the
    particle stays and retries next tick. Diagnostics now count
    crossings completed / swapped / refused / stale; `handovers`
    counts only the pre-tick frame rescue, as before that path is
    unchanged.
  - Ghost rules are unchanged: ghosts are never saved, counted
    or iterated as locals; conservation is exact; nothing changes
    away from seams; the 1-vs-N-thread determinism guarantee is
    untouched (the barrier is sequential).
- `tests/chunk_tests.cpp`
  - New `flux` mode: `TestSeamFluxStream` and `TestCornerSpread`
    as described above (flux, latency raw and wait-only, column
    profiles, side totals, exact conservation). Test-scene floors
    are two cells thick (a one-cell floor is tunnelled through at
    impact speeds — upstream behaviour in both scenes, which
    silently drained the control's grain count).
  - Three older assertions that counted `handovers` as proof of
    seam transfer now count all transfer kinds (the mechanism
    changed; the verified behaviour is the same), and the corner
    test's within-scene band check was replaced by a
    control-relative one — the old form failed the seamless
    control identically.
- `.github/workflows/chunk-tests.yml` — the flux mode runs as its
  own CI step (it takes minutes, beyond the meson test timeout).
- `docs/INFINITE-DESIGN.md` — §5.1 rewritten for the crossing
  mechanism; §12 item 13 records the failure, the counts, the fix
  and the remaining approximations in full.

Measured after the fix (same tests, same seeds): pour flux
0.39–0.44 vs the control's 0.25–0.30 grains/tick; crossing
latency median 2–3 ticks vs 2; wait-only latency (ticks not
descending) median 1 in both, p95 4–7 vs 3; grains never crossing
0.11–0.13 vs 0.12; the east side receives more than the control's
share; the corner spread is statistically identical to its
control; conservation exact in every scene. Full suite: 204,927
checks, 0 failures; flux suite: 52 checks, 0 failures. One
qualification, stated plainly: the raw crossing-latency p95 is
21–33 ticks in the world vs 5–6 in the control — the difference
is descent time along the pile face (in the control a grain
crosses the imaginary line mid-face; at a real seam those same
face steps are crossings), which is why the tests gate on the
wait-only p95 and print both numbers.
