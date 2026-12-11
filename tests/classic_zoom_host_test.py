#!/usr/bin/env python3
"""Host test for the classic-zoom view transform and input routing.

No iOS SDK needed. The zoom implementation is extracted verbatim from
src/gui/game/GameModel.cpp (between the [port v100.1.5] marker and
GetToolByIndex), compiled against small stubs with the real canvas
constants, and exercised: screen->sim mapping at 1x/2x/8x with pan,
Pencil-tip cells, UI points unconverted, pan clamping at the classic
canvas edges, zoom anchoring, and CheckViewTransform itself.

Input routing is checked two ways: the routing guards must be present
in src/PowderToySDL.cpp (finger+sim latched camera / tap does nothing /
long-press suppressed; Pencil and finger-UI fall through to clicks),
and the decision table those guards encode is asserted directly:
finger in sim -> no placement, Pencil in sim -> placement,
finger on UI -> click.

Run: python3 tests/classic_zoom_host_test.py
"""
import pathlib, re, subprocess, sys, tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
gm = (ROOT / "src/gui/game/GameModel.cpp").read_text()
sdl = (ROOT / "src/PowderToySDL.cpp").read_text()

start = gm.index("// [port v100.1.5] Sim view zoom")
end = gm.index("Tool *GameModel::GetToolByIndex")
impl = gm[start:end]
assert "Chunk" not in impl and "World" not in impl.replace("no world", ""), "infinite-world code leaked into zoom impl"

# --- routing guards present in the shipped touch layer ---
guards = [
    "finger->camera = true",                                  # finger+sim latched camera at radius crossing
    "if (!finger->isPencil && finger->startInSim)",
    "if (finger->camera)",                                    # camera stroke feeds only the camera
    "TouchCameraPanBy(finger->nx - prevNx, finger->ny - prevNy)",
    "if (!f.isPencil && f.startInSim)",                       # finger tap in sim does nothing
    "if (f.camera || (!f.isPencil && f.startInSim))",         # no finger long-press pick in sim
    "TouchMouseDown(tx, ty, SDL_BUTTON_LEFT)",                # Pencil tap / finger UI tap clicks
    "TouchBeginDrag(*finger)",                                # Pencil / finger-UI drag draws/scrolls
    "TouchViewZoomAt(GameController::Ref().GetViewZoom()",    # pinch zooms
    "TouchViewReset()",                                       # two-finger double tap resets
]
for g in guards:
    assert g in sdl, f"routing guard missing from PowderToySDL.cpp: {g}"
assert "PanWorldCamera" not in sdl and "ChunkWorld" not in sdl, "infinite-world routing leaked in"

# Decision table the guards encode.
def route(is_pencil, start_in_sim, game_view_on_top=True):
    in_sim = start_in_sim and game_view_on_top
    if not is_pencil and in_sim:
        return "camera"      # pan only; tap/hold do nothing; zero placement
    return "mouse"           # Pencil anywhere, finger on UI: click/drag
assert route(False, True) == "camera"
assert route(True, True) == "mouse"
assert route(False, False) == "mouse"
assert route(False, True, game_view_on_top=False) == "mouse"  # dialog on top: UI touch
print("routing guards + decision table: OK")

harness = r'''
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
// Real canvas constants (src/SimulationConfig.h): CELLS 153x96, CELL 4.
constexpr int CELL = 4, XRES = 612, YRES = 384;
constexpr int MENUSIZE = 40, BARSIZE = 17;
constexpr int WINDOWW = XRES + BARSIZE, WINDOWH = YRES + MENUSIZE;
template <typename T> struct Vec2 {
    T X, Y;
    constexpr Vec2() : X{}, Y{} {}
    constexpr Vec2(T x, T y) : X(x), Y(y) {}
    Vec2 operator+(Vec2 o) const { return { X + o.X, Y + o.Y }; }
    Vec2 operator*(T k) const { return { X * k, Y * k }; }
};
namespace ui { using Point = Vec2<int>; }
class GameModel {
public:
    static constexpr float ViewZoomMin = 1.0f;
    static constexpr float ViewZoomMax = 8.0f;
    float viewZoom = 1.0f;
    Vec2<float> viewPan = { 0.0f, 0.0f };
    void SetViewZoom(float, Vec2<float>);
    void PanViewBy(Vec2<float>);
    void ResetViewZoom();
    ui::Point ViewToSimPoint(ui::Point) const;
    Vec2<float> SimToFramePoint(Vec2<float>) const;
    bool CheckViewTransform();
};
''' + impl + r'''
static int checks = 0, failures = 0;
#define EXPECT(cond) do { checks++; if (!(cond)) { failures++; \
    std::printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)
static bool ptEq(ui::Point p, int x, int y) { return p.X == x && p.Y == y; }

int main() {
    GameModel m;
    // 1x: identity everywhere, pan is a no-op (classic canvas fully visible).
    EXPECT(ptEq(m.ViewToSimPoint({0, 0}), 0, 0));
    EXPECT(ptEq(m.ViewToSimPoint({611, 383}), 611, 383));
    EXPECT(ptEq(m.ViewToSimPoint({306, 192}), 306, 192));
    m.PanViewBy({100.0f, 50.0f});
    EXPECT(m.viewPan.X == 0.0f && m.viewPan.Y == 0.0f);
    EXPECT(ptEq(m.ViewToSimPoint({306, 192}), 306, 192)); // pencil tip cell at 1x

    // 2x anchored at centre: centre cell stays under centre.
    m.SetViewZoom(2.0f, {306.0f, 192.0f});
    EXPECT(m.GetViewZoomForTest() == 2.0f);
    EXPECT(ptEq(m.ViewToSimPoint({306, 192}), 306, 192)); // pencil tip cell at 2x
    EXPECT(ptEq(m.ViewToSimPoint({0, 0}), 153, 96));
    EXPECT(ptEq(m.ViewToSimPoint({611, 383}), 458, 287));
    // Pan by finger delta: content tracks finger, origin moves opposite /zoom.
    m.PanViewBy({20.0f, -10.0f});
    EXPECT(std::fabs(m.viewPan.X - 143.0f) < 0.001f);
    EXPECT(std::fabs(m.viewPan.Y - 101.0f) < 0.001f);
    EXPECT(ptEq(m.ViewToSimPoint({306, 192}), 296, 197));
    // Pan clamps at canvas edges, never beyond.
    m.PanViewBy({100000.0f, 100000.0f});
    EXPECT(m.viewPan.X == 0.0f && m.viewPan.Y == 0.0f);
    m.PanViewBy({-100000.0f, -100000.0f});
    EXPECT(std::fabs(m.viewPan.X - 306.0f) < 0.001f); // XRES - XRES/2
    EXPECT(std::fabs(m.viewPan.Y - 192.0f) < 0.001f);
    EXPECT(ptEq(m.ViewToSimPoint({611, 383}), 611, 383)); // last cell reachable, no overshoot

    // 8x: pencil tip cell, corners, round-trip.
    m.ResetViewZoom();
    EXPECT(m.viewZoom == 1.0f && m.viewPan.X == 0.0f && m.viewPan.Y == 0.0f);
    m.SetViewZoom(8.0f, {306.0f, 192.0f});
    EXPECT(ptEq(m.ViewToSimPoint({306, 192}), 306, 192)); // pencil tip cell at 8x
    EXPECT(ptEq(m.ViewToSimPoint({0, 0}), 267, 168));
    for (auto cell : { Vec2<float>{268.5f, 169.5f}, Vec2<float>{306.5f, 192.5f}, Vec2<float>{342.5f, 215.5f} }) {
        auto f = m.SimToFramePoint(cell);
        auto back = m.ViewToSimPoint({int(f.X), int(f.Y)});
        EXPECT(std::abs(back.X - int(cell.X)) <= 1 && std::abs(back.Y - int(cell.Y)) <= 1);
    }
    // Zoom clamps to [1, 8].
    m.SetViewZoom(100.0f, {306.0f, 192.0f}); EXPECT(m.viewZoom == 8.0f);
    m.SetViewZoom(0.01f, {306.0f, 192.0f});
    EXPECT(m.viewZoom == 1.0f && m.viewPan.X == 0.0f && m.viewPan.Y == 0.0f);

    // UI points unconverted at 1x, 2x and 8x (tool strip, bottom bar, corner).
    for (float z : {1.0f, 2.0f, 8.0f}) {
        m.ResetViewZoom(); m.SetViewZoom(z, {306.0f, 192.0f});
        EXPECT(ptEq(m.ViewToSimPoint({612, 192}), 612, 192));
        EXPECT(ptEq(m.ViewToSimPoint({306, 384}), 306, 384));
        EXPECT(ptEq(m.ViewToSimPoint({628, 423}), 628, 423));
        EXPECT(ptEq(m.ViewToSimPoint({620, 400}), 620, 400));
    }
    // Shipped self-check passes and restores live state.
    m.ResetViewZoom(); m.SetViewZoom(3.0f, {100.0f, 80.0f});
    float z0 = m.viewZoom; auto p0 = m.viewPan;
    EXPECT(m.CheckViewTransform());
    EXPECT(m.viewZoom == z0 && m.viewPan.X == p0.X && m.viewPan.Y == p0.Y);

    std::printf("classic zoom host test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
'''
# GetViewZoom is inline in the real header; mirror it in the stub.
harness = harness.replace("    void SetViewZoom(float, Vec2<float>);",
                          "    float GetViewZoomForTest() const { return viewZoom; }\n    void SetViewZoom(float, Vec2<float>);")
with tempfile.TemporaryDirectory() as td:
    src = pathlib.Path(td) / "test.cpp"; exe = pathlib.Path(td) / "test"
    src.write_text(harness)
    subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-o", str(exe), str(src)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    print(r.stdout, end=""); print(r.stderr, end="", file=sys.stderr)
    sys.exit(r.returncode)
