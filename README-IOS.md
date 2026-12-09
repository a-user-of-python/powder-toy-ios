# The Powder Toy — iPadOS touch port (unofficial)

This repository is an **unofficial port** of [The Powder Toy](https://github.com/The-Powder-Toy/The-Powder-Toy)
(upstream release **v100.1.400**) to iPadOS, adapted for touch. It is the
real game — upstream's C++/SDL2 codebase — not a recreation. The whole
work is licensed under the GNU General Public License v3 (see `LICENSE`).
All changes relative to upstream are listed in `CHANGES.md`.

## Installing

The GitHub Actions workflow builds an **unsigned** `.ipa`. Unsigned IPAs
cannot be installed by simply tapping them; they need a sideloading tool
that re-signs the app with your own Apple ID (for example AltStore /
SideStore-style tooling):

1. Open the repository's **Actions** tab and pick the latest successful
   *Build iOS IPA* run.
2. Download the `The-Powder-Toy-iOS-unsigned-ipa` artifact and unzip it.
3. Install `The-Powder-Toy-iOS.ipa` with your sideloading tool of choice.

## Display

The game fills the entire iPad screen in landscape: the game's fixed
612×384 image is stretched to the full display (about a 1.11× vertical
stretch on an 11″ iPad), so there are no black borders. Display and
touch share a single transform: the renderer state that presents the
stretched image stays in place between frames, and every touch, Pencil
and mouse position is converted back through that same state, so taps
land exactly where things are drawn — including at the very top and
bottom edges of the screen. (Port v100.1.1 and v100.1.2 stretched only
the picture and kept converting input through the old letterbox
geometry; placement drifted further from the fingertip or Pencil tip
the further it got from the screen centre, and the bottom tool strip
could not be tapped at all. Fixed in v100.1.3 — see CHANGES.md.) In
portrait the image keeps its shape with bars above and below instead
(stretching a landscape game into a portrait screen would distort it
beyond recognition); the game remains fully usable, and input follows
the letterboxed picture there too. The pinch zoom (see *Touch
controls*) is not part of this transform: it is applied on the game
side, where the simulation is drawn into the frame, and Pencil input
converts back through that same game-side view mapping — never a
second, divergent one — so placement stays exact at every zoom
level, and the bars, menus and buttons are never scaled by it.

## Touch controls

The desktop interface expects a mouse and keyboard; the port maps touch
onto it as follows. The split is by job (port v100.2.2): **fingers move
the camera and work the menus; the Apple Pencil draws.** A finger in
the simulation area can never place an element — no threshold or
timing turns a finger stroke into drawing — so panning can never
"leak" placement the way it could while the two shared one path.

| Gesture | Effect |
| --- | --- |
| Drag with one finger in the simulation area | Moves the camera — the world follows your finger. At full view (zoom 1) the drag travels the endless world; zoomed in, it pans the zoomed view, and at the view's edge keeps going into world travel, all in one motion |
| Tap with one finger in the simulation area | Nothing — fingers never place. Drawing is the Pencil's job |
| Hold one finger in the simulation area | Nothing (no finger pick/sample; the long-press pick is the Pencil's) |
| Tap with a finger outside the simulation area | Left click (select elements in the palette, press buttons) |
| Drag with a finger outside the simulation area | Drag, exactly like holding the left mouse button |
| Drag in a scrollable dialog | Scrolls it, with momentum (upstream TouchUI panning) |
| Drag sideways on the bottom tool strip | Scrolls the strip; does not select a tool on release |
| Long press with the Pencil (hold ~½ s; small wobbles are fine) | Picks/samples the element under the tip — it becomes your selected element, as on desktop with a middle click (watch the selected element in the bottom bar change) |
| Pinch / spread two fingers in the simulation area | Zooms the view in/out (1×–8×), centred on the pinch midpoint — the cells under your fingers stay under your fingers |
| Drag with two fingers in the simulation area | Pans the camera, like the one-finger drag (and pinches at the same time if the spacing changes) |
| Two-finger tap | Nothing on its own |
| Two-finger double tap | Resets the view to full size (undoes any pinch zoom and pan) |
| Pinch / drag with two fingers outside the simulation area | Mouse wheel: scrolls the panel or menu under your fingers |

While a dialog or menu window is open, every touch counts as a UI
touch wherever it lands — the camera routing above applies only to
the bare simulation view.

**Zooming the view.** Pinching in the simulation area zooms the
simulation only — from 1× to 8×, so individual cells can be made big
enough to edit precisely — while the tool strip, the bottom bar and
every menu stay at their normal size and keep working exactly as at
full view. Drag with one finger (or two) to pan while zoomed;
double-tap with two fingers to return to the full view. Zooming is
purely a view change: the simulation grid, saves and element
behaviour are unaffected, and drawing with the Pencil lands on the
exact cell shown under the tip at any zoom level — the picture and
the input use one and the same conversion, applied where the
simulation is drawn into the frame (port v100.2.1; before that the
zoom scaled the whole screen, menus included). Note that the pinch
**no longer changes the brush size** (it did before port v100.1.4);
brush size is set in the game's own brush menu, or by the optional
Pencil pressure setting below.

The game's zoom window (magnifier) no longer pops up on its own:
fingers move the camera instead of drawing, and the Pencil draws
exactly at its tip. You can still switch the zoom window on from the
game's own controls if you want it.

## The infinite world (port v100.2.0)

The world is no longer one 612×384 screen. It is an unbounded grid of
screens ("chunks"); the classic screen is the chunk at the origin, and
everything you build there behaves as it always did. Travel by dragging
with one finger at full view (two fingers work too, or Shift+arrow keys
on a hardware keyboard): new chunks appear as you arrive, particles, fire, heat and
air cross the borders between chunks, and chunks far behind you fall
asleep and stop simulating until you come back. The chunks tile
seamlessly: each contributes its living interior (604×376 cells — the
engine keeps a chunk's outer 4-cell frame permanently empty, and that
frame is not part of the world), so the world reads as one continuous
surface with no borders or bars between chunks (port v100.2.1; the
first infinite-canvas build showed black bars at the seams). Port
v100.2.3 removed the last one-cell bar at the seams: particles
pressing out of a chunk used to be clamped onto the seam's edge
cell even when another particle already held it, corrupting that
column — the clamp now treats an occupied edge cell as a wall, and
a headless test suite proves the composed picture pixel-exact and
the seam columns intact under a settling pile. Port v100.2.4 made the
seams invisible to the simulation itself, not just to the eye: each
chunk now simulates against live copies of its neighbours' edge cells
— particles, air pressure and heat — so a pile, a liquid or a cloud
behaves the same at a border as in the middle of a screen. Before,
a chunk's edge read as empty space while it simulated, so content at
the seams piled, spread and drifted differently, which showed up as
a cross pattern where a cloud crossed a four-chunk corner. There are honest
limits, surfaced rather than hidden: at most 16 chunks are awake at
once (the ones around you), a sleeping chunk is frozen exactly as you
left it, effects that cross a border resolve up to one tick later than
they would inside one screen, air crosses borders by gradual
equalisation rather than one global airflow, and Newtonian gravity
only pulls within each chunk. The debug HUD (D key / debug mode) shows
how many chunks are awake or asleep, the total particle count and your
camera position.

World saves use a new file format (`.ptw`) that stores every chunk;
the desktop `.cps` format cannot describe an endless world. Opening a
desktop save still works: it starts a fresh world with that save in
the origin chunk. Saving from the local save dialog writes `.ptw`.

Port v100.2.5 sped the world up and added a way back to the classic
game. Chunks now simulate in parallel on all the device's cores
(empty chunks with still air skip their turn entirely), which a
headless benchmark of ~145,000 falling particles puts at roughly a
tenth faster on a shared test machine — the iPad's cores are its
own, so it should gain more; that part is unmeasured until it runs
on a device. And in **Options → Infinite world** you can switch the
endless world off: standard mode is the original single 612×384
screen, upstream rules and all, saving in the desktop `.cps`
format. Switching modes clears the current simulation and starts
the selected world empty — your settings carry over, your
particles don't — and opening a `.ptw` save switches you back to
the infinite world automatically.

Port v100.2.6 fixes the seam under flowing sand. On the v100.2.5
device test, sand spread at a chunk corner still piled against a
border as if it were a wall and took about a second to fall into
the next chunk: the transfer mechanism staged every exiting grain
into the border's last cell first, and in a dense pile that cell
was almost always already taken, so most crossings were refused
before their real target was even considered. A grain's move
across a border is now recorded with the cell it actually aimed
at, and resolved right after the tick against the neighbour's
finished state — placed if the cell is free, swapped with the
cell's occupant where the ordinary rules allow a swap, and simply
retried next tick otherwise, exactly like a blocked move inside
one screen. New headless tests pour sand across a seam and spread
it at a four-chunk corner against the same scenes with no seam at
all: the flow across the border now matches (or slightly beats)
the seamless scenes on every bulk measure — flow rate, share
delivered, pile shape, grains stranded — and not one grain is
lost. The honest remainder is unchanged in kind: a crossing still
resolves at the end of the tick it was attempted in, so effects
that cross a border can land up to one tick later than they would
inside one screen.

## Apple Pencil

An Apple Pencil (including Pencil Pro) works throughout the app — menus,
scrolling, dialogs — and is treated specially in the simulation view:

- **Taps are clicks, everywhere**: tapping an element in the palette
  selects it; tapping any button (bottom bar, menus, dialogs) presses
  it — a Pencil tap is a click just like a finger tap, delivered at the
  exact tip position.
- **Exact placement**: a Pencil stroke presses at the precise cell
  under the tip and draws from there. The finger aids do not apply: no
  magnifier zoom window, so nothing comes between the tip and the cell
  being placed. (A stroke is recognised after a few screen pixels of
  movement so that taps stay taps; the stroke still starts at the exact
  point where the tip touched down.)
- **Detection**: SDL2's iOS backend reports the Pencil as a regular
  direct touch — there is no separate "pencil" device type to query — but
  it forwards the Pencil's real pressure while a finger on iPad always
  reports zero pressure. The port uses that: a touch that reports
  pressure is handled as a Pencil. A completely feather-light Pencil
  stroke that never registers force is handled as a finger until it
  does — and routing is decided once per stroke, so a stroke that has
  already started moving the camera as a finger keeps doing so until
  you lift it, even if force registers partway through.
- **Pressure brush size (optional, off by default)**: set
  `"Touch.PencilPressureBrush": true` in the app's `powder.pref` file
  (in the Documents folder) and Pencil pressure scales the brush while
  you draw — light touch ≈ half your chosen brush size, full force ≈
  1.5×. Your chosen brush size is restored when the stroke ends.
- The long-press pick is the Pencil's alone (a finger hold in the
  simulation area does nothing). Two-finger gestures are camera
  gestures whichever pointer starts them: if a second finger lands
  while the Pencil is down, the Pencil stroke ends and the gesture
  takes over the camera. Pencil *hover* (drawing without touching
  the screen) is not exposed by SDL2's touch events and is not
  supported.

Text fields (save names, search, the console, …) raise the iOS keyboard
as usual. Most everyday actions have on-screen buttons in the bottom bar
(open/save, pause, options, search); some advanced keyboard shortcuts
still require a hardware keyboard.

Saves, stamps and screenshots live in the app's **Documents** folder and
are visible in the iOS Files app.

## What is different from desktop

- **The world is endless** (see *The infinite world* above) and world
  saves use the new `.ptw` format; desktop `.cps` saves import into
  the origin chunk.
- **No online features**: this build is configured without HTTP, so the
  online save browser, accounts and comments are unavailable. Local
  saves and the full simulation work as on desktop.
- Lua is 5.2 instead of LuaJIT (an upstream-supported configuration);
  scripts written for the desktop Lua API should behave the same.
- Links inside dialogs do nothing (there is no browser hand-off in v1).

## Building

CI does everything (`.github/workflows/build-ios.yml`, standard macOS
runner). Locally on a Mac with Xcode, the same steps are:

```sh
python3 -m pip install --user meson ninja
bash ios/build-deps.sh "$PWD/.ios-deps"          # SDL2, Lua, FFTW, libpng, jsoncpp for iOS
bash ios/gen-cross.sh "$PWD/.ios-cross" "$PWD/.ios-deps"
meson setup build-ios --cross-file .ios-cross/ios-arm64.ini \
    --buildtype=release -Dhttp=false -Dlua=lua5.2 -Dcan_install=no
ninja -C build-ios
bash ios/package-ipa.sh build-ios "$PWD/The-Powder-Toy-iOS.ipa"
```

## Troubleshooting

- *Meson cannot find a dependency* — the pkg-config wrapper only looks in
  the deps prefix; re-run `ios/build-deps.sh` and `ios/gen-cross.sh`
  with the same paths you pass to `meson setup`.
- *The IPA will not install* — it is unsigned by design; it must be
  re-signed by your sideloading tool. There are no certificates or
  provisioning profiles in this repository.
