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
the letterboxed picture there too.

This is the **classic** build (port v100.1.5, branch `classic-zoom`):
the original single-screen 612×384 simulation with its upstream edge
rules and `.cps` saves, plus the modern zoom described below. There
is no infinite canvas on this branch — zooming and panning move a
camera over the one classic canvas and stop at its edges.

## Touch controls

The desktop interface expects a mouse and keyboard; the port maps touch
onto it as follows:

| Gesture | Effect |
| --- | --- |
| Pinch / spread two fingers in the simulation area | Zooms the simulation view (1×–8×), centred on the pinch midpoint; only the sim zooms — the bottom bar, tool strip and menus stay normal size |
| Drag with one finger in the simulation area | Pans the zoomed view (content tracks your finger, stopping at the canvas edge); at 1× it does nothing. Fingers never place elements |
| Drag with two fingers in the simulation area | Pans the camera, alongside any pinch |
| Two-finger double tap | Resets the view to 1× (a single two-finger tap does nothing) |
| Tap outside the simulation area | Left click (select an element, press buttons, menus, dialogs) |
| Drag outside the simulation area | Left-button drag (scrolls panels via upstream TouchUI panning, scrolls the tool strip) |
| Pinch / two-finger drag starting outside the simulation area | Mouse wheel at the midpoint (scrolls panels and menus; the view does not move) |

Fingers are the camera; the Apple Pencil (below) is the drawing tool.
A finger tap or hold inside the simulation area does nothing — no
tap-to-place and no finger long-press pick — so a drag meant to move
the camera can never place elements instead.

## Apple Pencil

An Apple Pencil (including Pencil Pro) works throughout the app — menus,
scrolling, dialogs — and is treated specially in the simulation view:

- **Taps are clicks, everywhere**: tapping an element in the palette
  selects it; tapping any button (bottom bar, menus, dialogs) presses
  it — a Pencil tap is a click just like a finger tap, delivered at the
  exact tip position.
- **Exact placement**: a Pencil stroke presses at the precise cell
  under the tip and draws from there, at any view zoom. The finger
  aids do not apply: no magnifier zoom window, so nothing comes
  between the tip and the cell being placed. (A stroke is recognised
  after a few screen pixels of movement so that taps stay taps; the
  stroke still starts at the exact point where the tip touched down.)
- **Long-press pick**: holding the Pencil still for ~½ s picks/samples
  the element under the tip — it becomes your selected element, as on
  desktop with a middle click.
- **Detection**: SDL2's iOS backend reports the Pencil as a regular
  direct touch — there is no separate "pencil" device type to query — but
  it forwards the Pencil's real pressure while a finger on iPad always
  reports zero pressure. The port uses that: a touch that reports
  pressure is handled as a Pencil. A completely feather-light Pencil
  stroke that never registers force is handled as a finger until it does.
- **Pressure brush size (optional, off by default)**: set
  `"Touch.PencilPressureBrush": true` in the app's `powder.pref` file
  (in the Documents folder) and Pencil pressure scales the brush while
  you draw — light touch ≈ half your chosen brush size, full force ≈
  1.5×. Your chosen brush size is restored when the stroke ends.
- Pencil *hover* (drawing without touching the screen) is not
  exposed by SDL2's touch events and is not supported.

Text fields (save names, search, the console, …) raise the iOS keyboard
as usual. Most everyday actions have on-screen buttons in the bottom bar
(open/save, pause, options, search); some advanced keyboard shortcuts
still require a hardware keyboard.

Saves, stamps and screenshots live in the app's **Documents** folder and
are visible in the iOS Files app.

## What is different from desktop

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
