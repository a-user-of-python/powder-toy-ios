#include "PowderToySDL.h"
#include "SimulationConfig.h"
#include "WindowIcon.h"
#include "Config.h"
#include "gui/interface/Engine.h"
#include "gui/game/GameController.h" // [port] for the touch layer's zoom window control
#include "prefs/GlobalPrefs.h" // [port] for the touch layer's Pencil pressure setting
#include "graphics/Graphics.h"
#include "common/platform/Platform.h"
#include "common/clipboard/Clipboard.h"
#include "FrameSchedule.h"
#include <cmath> // [port]
#include <cstdlib> // [port] for std::abs in the transform self-check
#include <iostream>

int desktopWidth = 1280;
int desktopHeight = 1024;
SDL_Window *sdl_window = nullptr;
SDL_Renderer *sdl_renderer = nullptr;
SDL_Texture *sdl_texture = nullptr;
bool vsyncHint = false;
WindowFrameOps currentFrameOps;
bool momentumScroll = true;
bool showAvatars = true;
bool showLargeScreenDialog = false;
int mousex = 0;
int mousey = 0;
int mouseButton = 0;
bool mouseDown = false;
bool calculatedInitialMouse = false;
bool hasMouseMoved = false;
double correctedFrameTimeAvg = 0;
static bool prevContributesToFps = false;

static FrameSchedule tickSchedule;
static FrameSchedule drawSchedule;
static FrameSchedule clientTickSchedule;
static FrameSchedule fpsUpdateSchedule;

void StartTextInput()
{
	SDL_StartTextInput();
}

void StopTextInput()
{
	SDL_StopTextInput();
}

void SetTextInputRect(int x, int y, int w, int h)
{
	// Why does SDL_SetTextInputRect not take logical coordinates???
	SDL_Rect rect;
#if SDL_VERSION_ATLEAST(2, 0, 18)
	int wx, wy, wwx, why;
	SDL_RenderLogicalToWindow(sdl_renderer, float(x), float(y), &wx, &wy);
	SDL_RenderLogicalToWindow(sdl_renderer, float(x + w), float(y + h), &wwx, &why);
	rect.x = wx;
	rect.y = wy;
	rect.w = wwx - wx;
	rect.h = why - wy;
#else
	// TODO: use SDL_RenderLogicalToWindow when ubuntu deigns to update to sdl 2.0.18
	auto scale = ui::Engine::Ref().windowFrameOps.scale;
	rect.x = x * scale;
	rect.y = y * scale;
	rect.w = w * scale;
	rect.h = h * scale;
#endif
	SDL_SetTextInputRect(&rect);
}

void ClipboardPush(ByteString text)
{
	SDL_SetClipboardText(text.c_str());
}

ByteString ClipboardPull()
{
	return ByteString(SDL_GetClipboardText());
}

int GetModifiers()
{
	return SDL_GetModState();
}

unsigned int GetTicks()
{
	return SDL_GetTicks();
}

uint64_t GetNowNs()
{
	return uint64_t(SDL_GetTicks()) * UINT64_C(1'000'000);
}

static void CalculateMousePosition(int *x, int *y)
{
	int globalMx, globalMy;
	SDL_GetGlobalMouseState(&globalMx, &globalMy);
	int windowX, windowY;
	SDL_GetWindowPosition(sdl_window, &windowX, &windowY);

	if (x)
		*x = (globalMx - windowX) / currentFrameOps.scale;
	if (y)
		*y = (globalMy - windowY) / currentFrameOps.scale;
}

#ifdef TPT_IOS
// [port] One display/input transform for the whole port.
//
// The renderer state (viewport + scale) is the single transform shared
// by presentation and by every pointer conversion there is:
//   - blit() presents the game texture through it;
//   - TouchToLogical (below) converts touch positions with
//     SDL_RenderWindowToLogical, which inverts the current state;
//   - SDL's renderer event watch converts mouse events (a paired
//     mouse/trackpad — touch itself never generates them, both
//     touch/mouse emulation hints are off) with the same state;
//   - SetTextInputRect converts with SDL_RenderLogicalToWindow.
//
// In landscape, when the display aspect differs from the game's
// 612x384, the transform stretches the game over the full output: no
// logical size, a full-output viewport and a non-uniform scale of
// (outW/612, outH/384) (about a 1.11x vertical stretch on an 11"
// iPad). blit() installs it through TouchApplyDisplayTransform and
// deliberately LEAVES it installed after presenting, so the input
// conversions that happen before the next frame use the same mapping
// the last frame was displayed with. In portrait (or on a display
// whose aspect matches the game's) the standard logical-size
// letterbox state is installed instead, again for display and input
// alike; a landscape game in a portrait screen would need a ~2.3x
// vertical stretch to fill it.
//
// Port v100.1.1 stretched only for the duration of blit() and
// restored the letterbox logical size before returning, so input kept
// converting through the letterbox while the picture was stretched.
// The error was zero at the vertical centre and grew toward the top
// and bottom edges — about 20 logical px at the edges on an 11" iPad,
// more than the full height of the bottom tool strip, which is why
// the element palette could not be tapped at all while mid-screen
// menus still worked (third device verdict). See CHANGES.md.
//
// Port v100.1.4 adds pinch zoom of the view. The zoom is a camera over
// this same transform, never a second mapping: the view state is a
// zoom factor and a pan (in game coordinates), and
// TouchApplyDisplayTransform folds them into the same renderer state —
// scale = base scale x zoom, viewport origin = base origin - pan x
// scale, viewport size = the game size x scale — so presentation,
// TouchToLogical, SDL's own mouse conversion and SetTextInputRect all
// keep inverting exactly what is on screen, at any zoom and pan. The
// base transform (the zoom-1 state for the current output) is
// captured from SDL's own state rather than recomputed, so the zoomed
// state cannot drift from the base it extends. Only the view changes:
// the simulation grid, saves and element behaviour are untouched. The
// self-check below probes the visible region (not just the full game
// frame) and runs when the view settles after a zoom or pan, as well
// as on output geometry changes.

// Convert a normalised touch position (0..1 across the window) to
// game coordinates, through the renderer's current transform state.
static void TouchToLogical(float nx, float ny, int &lx, int &ly)
{
	int ww = 0, wh = 0;
	SDL_GetWindowSize(sdl_window, &ww, &wh);
	float fx = 0, fy = 0;
	SDL_RenderWindowToLogical(sdl_renderer, int(nx * float(ww)), int(ny * float(wh)), &fx, &fy);
	lx = int(fx);
	ly = int(fy);
}

static bool TouchStretchActive(int outW, int outH)
{
	return outW > 0 && outW >= outH && outW * WINDOWH != outH * WINDOWW;
}

// [port] The pinch-zoom view state (v100.1.4): a zoom factor and the
// game-coordinate point the visible region is anchored at. The pan is
// the game point that sits at the base transform's origin; the game
// point under any output position is pan + (base-frame position) /
// zoom, where the base frame measures an output position in game
// units at zoom 1: (output px - base origin) / base scale.
constexpr float touchViewZoomMax = 8.0f;
static float touchViewZoom = 1.0f;
static float touchViewPanX = 0.0f;
static float touchViewPanY = 0.0f;

// The base transform for the current output, captured from SDL's own
// state (see TouchCaptureBase) so the zoomed state extends exactly
// what SDL installed at zoom 1.
static bool touchBaseValid = false;
static bool touchBaseStretch = false;
static int touchBaseOutW = 0, touchBaseOutH = 0;
static float touchBaseScaleX = 1.0f, touchBaseScaleY = 1.0f;   // output px per game px at zoom 1
static float touchBaseOriginX = 0.0f, touchBaseOriginY = 0.0f; // output px of game (0, 0) at zoom 1
static SDL_Renderer *touchBaseRenderer = nullptr;

// What TouchApplyDisplayTransform last installed, so unchanged state
// is not re-issued every frame; and whether the viewport currently
// holds a zoom state that the rest state must explicitly reset.
static SDL_Renderer *touchAppliedRenderer = nullptr;
static int touchAppliedOutW = -1, touchAppliedOutH = -1;
static float touchAppliedZoom = -1.0f;
static int touchAppliedPanX = 0, touchAppliedPanY = 0;
static bool touchViewportCustomised = false;

// The self-check runs when the view has settled: set on output
// geometry changes and by the gesture layer when a zoom/pan gesture
// ends or the view is reset; cleared when the check runs. While a
// gesture is active the flag is held off so a pinch does not spam it.
static bool touchCheckPending = true;
static bool touchViewGestureActive = false;

// Keep the visible region over the game: on each axis, if the region
// is at least as large as the game (low zoom in the letterboxed
// orientation, where the bars are part of the region) it is centred
// on the game, otherwise it is clamped inside it.
static void TouchClampViewPan()
{
	if (!touchBaseValid)
	{
		touchViewPanX = 0.0f;
		touchViewPanY = 0.0f;
		return;
	}
	float z = touchViewZoom;
	auto clampAxis = [z](float pan, float origin, float baseScale, int out, float game) {
		float span = float(out) / (baseScale * z);
		float off = origin / (baseScale * z);
		float left = pan - off; // visible region's left edge, game coords
		if (span >= game)
		{
			left = (game - span) / 2.0f;
		}
		else if (left < 0.0f)
		{
			left = 0.0f;
		}
		else if (left > game - span)
		{
			left = game - span;
		}
		return left + off;
	};
	touchViewPanX = clampAxis(touchViewPanX, touchBaseOriginX, touchBaseScaleX, touchBaseOutW, float(WINDOWW));
	touchViewPanY = clampAxis(touchViewPanY, touchBaseOriginY, touchBaseScaleY, touchBaseOutH, float(WINDOWH));
}

// Convert a normalised touch position (0..1 across the window) to the
// base frame: its position in game units at zoom 1.
static void TouchNormalisedToBase(float nx, float ny, float &u, float &v)
{
	if (!touchBaseValid)
	{
		u = nx * float(WINDOWW);
		v = ny * float(WINDOWH);
		return;
	}
	u = (nx * float(touchBaseOutW) - touchBaseOriginX) / touchBaseScaleX;
	v = (ny * float(touchBaseOutH) - touchBaseOriginY) / touchBaseScaleY;
}

// Zoom about a normalised anchor position: the game point under the
// anchor stays under the anchor. Used by the pinch gesture with the
// pinch midpoint as the anchor.
static void TouchViewZoomAt(float newZoom, float anchorNx, float anchorNy)
{
	if (!touchBaseValid)
	{
		return;
	}
	float u, v;
	TouchNormalisedToBase(anchorNx, anchorNy, u, v);
	float gx = touchViewPanX + u / touchViewZoom;
	float gy = touchViewPanY + v / touchViewZoom;
	if (newZoom < 1.0f)
	{
		newZoom = 1.0f;
	}
	if (newZoom > touchViewZoomMax)
	{
		newZoom = touchViewZoomMax;
	}
	touchViewZoom = newZoom;
	if (newZoom <= 1.0f)
	{
		touchViewPanX = 0.0f;
		touchViewPanY = 0.0f;
		return;
	}
	touchViewPanX = gx - u / newZoom;
	touchViewPanY = gy - v / newZoom;
	TouchClampViewPan();
}

// Pan by a normalised midpoint delta (a two-finger drag): the game
// point under the midpoint tracks the midpoint.
static void TouchViewPanBy(float dNx, float dNy)
{
	if (!touchBaseValid || touchViewZoom <= 1.0f)
	{
		return;
	}
	touchViewPanX -= dNx * float(touchBaseOutW) / touchBaseScaleX / touchViewZoom;
	touchViewPanY -= dNy * float(touchBaseOutH) / touchBaseScaleY / touchViewZoom;
	TouchClampViewPan();
}

// [port] World travel at zoom 1 (v100.2.0): the same two-finger drag
// moves the chunked world's camera, content following the fingers.
// Sub-cell motion accumulates so slow drags still travel.
static float touchWorldPanRemX = 0.0f, touchWorldPanRemY = 0.0f;
static void TouchWorldPanBy(float dNx, float dNy)
{
	if (!touchBaseValid || touchViewZoom > 1.0f)
	{
		return;
	}
	touchWorldPanRemX -= dNx * float(touchBaseOutW) / touchBaseScaleX;
	touchWorldPanRemY -= dNy * float(touchBaseOutH) / touchBaseScaleY;
	int dx = int(touchWorldPanRemX);
	int dy = int(touchWorldPanRemY);
	if (dx || dy)
	{
		touchWorldPanRemX -= float(dx);
		touchWorldPanRemY -= float(dy);
		GameController::Ref().PanWorldCamera(dx, dy);
	}
}

static void TouchViewReset()
{
	touchViewZoom = 1.0f;
	touchViewPanX = 0.0f;
	touchViewPanY = 0.0f;
	touchCheckPending = true;
}

// [port] Proof, printed to stderr (visible in the device console
// log), that the input transform is the display transform, at the
// current zoom and pan as well as at rest. The probes are the
// corners, the centre and the edge midpoints of the *visible region*
// (which is the whole game frame at zoom 1):
//   - coverage, in stretch mode: a probe's window position must be
//     the same fraction of the window as the probe is of the visible
//     region — the property the v100.1.1 build violated, because its
//     input conversion still described a letterboxed image inside
//     the stretched display;
//   - agreement: the conversion pair must map each probe back to
//     itself — within 1 game px through the float conversion
//     (SDL_RenderWindowToLogical on the window position
//     SDL_RenderLogicalToWindow produced), and within 2 game px
//     through TouchToLogical itself, whose extra slack is the
//     integer quantisation of the event path (window points and the
//     final int conversion), not transform error.
static void TouchCheckTransform(bool stretch, int outW, int outH)
{
	int winW = 0, winH = 0;
	SDL_GetWindowSize(sdl_window, &winW, &winH);
	if (winW <= 0 || winH <= 0)
	{
		return;
	}
	float left = 0.0f, top = 0.0f;
	float spanX = float(WINDOWW), spanY = float(WINDOWH);
	if (touchBaseValid)
	{
		spanX = float(touchBaseOutW) / (touchBaseScaleX * touchViewZoom);
		spanY = float(touchBaseOutH) / (touchBaseScaleY * touchViewZoom);
		left = touchViewPanX - touchBaseOriginX / (touchBaseScaleX * touchViewZoom);
		top = touchViewPanY - touchBaseOriginY / (touchBaseScaleY * touchViewZoom);
	}
	static const float fractions[][2] = {
		{ 0.0f, 0.0f }, { 1.0f, 0.0f }, { 0.0f, 1.0f }, { 1.0f, 1.0f },
		{ 0.5f, 0.5f },
		{ 0.5f, 0.0f }, { 0.5f, 1.0f },
		{ 0.0f, 0.5f }, { 1.0f, 0.5f },
	};
	bool ok = true;
	for (auto &frac : fractions)
	{
		float gx = left + frac[0] * spanX;
		float gy = top + frac[1] * spanY;
		int wx = 0, wy = 0;
		SDL_RenderLogicalToWindow(sdl_renderer, gx, gy, &wx, &wy);
		if (stretch)
		{
			if (std::abs(float(wx) / float(winW) - frac[0]) > 0.01f ||
			    std::abs(float(wy) / float(winH) - frac[1]) > 0.01f)
			{
				ok = false;
			}
		}
		float fx = 0.0f, fy = 0.0f;
		SDL_RenderWindowToLogical(sdl_renderer, wx, wy, &fx, &fy);
		if (std::abs(fx - gx) > 1.0f || std::abs(fy - gy) > 1.0f)
		{
			ok = false;
		}
		int lx = 0, ly = 0;
		TouchToLogical(float(wx) / float(winW), float(wy) / float(winH), lx, ly);
		if (std::abs(float(lx) - gx) > 2.0f || std::abs(float(ly) - gy) > 2.0f)
		{
			ok = false;
		}
	}
	fprintf(stderr, "[port] touch transform self-check (%s, output %dx%d, zoom %.2f, pan %.0f,%.0f): %s\n",
	        stretch ? "full-screen stretch" : "letterbox", outW, outH,
	        double(touchViewZoom), double(touchViewPanX), double(touchViewPanY),
	        ok ? "PASS" : "FAIL");
}

// Install the zoom-1 (base) display transform for the current output
// size if it is not already in place. This is exactly the state port
// v100.1.3 shipped: the full-output stretch in landscape, the
// logical-size letterbox otherwise.
static void TouchInstallBaseTransform(bool stretch, int outW, int outH)
{
	int logicalW = 0, logicalH = 0;
	SDL_RenderGetLogicalSize(sdl_renderer, &logicalW, &logicalH);
	float scaleX = 1.f, scaleY = 1.f;
	SDL_RenderGetScale(sdl_renderer, &scaleX, &scaleY);
	if (stretch)
	{
		float wantX = float(outW) / float(WINDOWW);
		float wantY = float(outH) / float(WINDOWH);
		if (logicalW != 0 || logicalH != 0 || scaleX != wantX || scaleY != wantY)
		{
			SDL_RenderSetLogicalSize(sdl_renderer, 0, 0);
			SDL_RenderSetScale(sdl_renderer, wantX, wantY);
		}
		if (touchViewportCustomised)
		{
			// a zoomed frame left a camera viewport behind; the rest
			// state wants the full-output one
			SDL_RenderSetViewport(sdl_renderer, nullptr);
			touchViewportCustomised = false;
		}
	}
	else if (logicalW != WINDOWW || logicalH != WINDOWH)
	{
		// the logical-size install recomputes the viewport itself
		SDL_RenderSetLogicalSize(sdl_renderer, WINDOWW, WINDOWH);
		touchViewportCustomised = false;
	}
}

// Capture the base transform from the renderer state that is
// currently installed (the base install above must have run first).
// The scale is read directly; the origin — the output position of
// game (0, 0) — comes from SDL_RenderLogicalToWindow, converted from
// window points to output pixels.
static void TouchCaptureBase(bool stretch, int outW, int outH)
{
	float sx = 1.0f, sy = 1.0f;
	SDL_RenderGetScale(sdl_renderer, &sx, &sy);
	int wx = 0, wy = 0;
	SDL_RenderLogicalToWindow(sdl_renderer, 0.0f, 0.0f, &wx, &wy);
	int winW = 0, winH = 0;
	SDL_GetWindowSize(sdl_window, &winW, &winH);
	touchBaseScaleX = sx;
	touchBaseScaleY = sy;
	touchBaseOriginX = winW > 0 ? float(wx) * float(outW) / float(winW) : 0.0f;
	touchBaseOriginY = winH > 0 ? float(wy) * float(outH) / float(winH) : 0.0f;
	touchBaseStretch = stretch;
	touchBaseOutW = outW;
	touchBaseOutH = outH;
	touchBaseRenderer = sdl_renderer;
	touchBaseValid = true;
}

// Install the zoomed camera state over the captured base: no logical
// size, scale = base scale x zoom, and a viewport whose origin is
// base origin - pan x scale (so game point g is presented at
// baseOrigin + (g - pan) x scale, exactly the mapping
// TouchToLogical inverts) and whose size is the game size x scale
// (so RenderCopy with no destination rect draws the whole texture
// through it). SDL_RenderSetViewport stores the rect multiplied by
// the current scale, so the rect is passed in game units; the pan is
// quantised to whole game pixels, which is also the granularity the
// self-check's 1 px agreement bound is stated in.
static void TouchInstallZoomTransform()
{
	float z = touchViewZoom;
	float sx = touchBaseScaleX * z;
	float sy = touchBaseScaleY * z;
	int panX = int(std::lround(touchViewPanX));
	int panY = int(std::lround(touchViewPanY));
	SDL_RenderSetLogicalSize(sdl_renderer, 0, 0);
	SDL_RenderSetScale(sdl_renderer, sx, sy);
	SDL_Rect vp;
	vp.x = int(std::lround(touchBaseOriginX / sx)) - panX;
	vp.y = int(std::lround(touchBaseOriginY / sy)) - panY;
	vp.w = WINDOWW;
	vp.h = WINDOWH;
	SDL_RenderSetViewport(sdl_renderer, &vp);
	touchViewportCustomised = true;
	touchAppliedZoom = z;
	touchAppliedPanX = panX;
	touchAppliedPanY = panY;
}

// Install the display transform for the current output size and view
// state, and return whether blit() should present through it (the
// stretch, or any zoomed view) rather than through the upstream
// letterbox path. Called from blit() every frame; deriving the state
// from the live output size (rather than remembering what was set)
// makes it self-healing after SDLSetScreen recreates the renderer,
// which resets the state to the letterbox logical size.
static bool TouchApplyDisplayTransform()
{
	int outW = 0, outH = 0;
	SDL_GetRendererOutputSize(sdl_renderer, &outW, &outH);
	if (outW <= 0 || outH <= 0)
	{
		return false;
	}
	bool stretch = TouchStretchActive(outW, outH);
	bool geometryChanged = outW != touchAppliedOutW || outH != touchAppliedOutH ||
	                       sdl_renderer != touchAppliedRenderer;
	if (geometryChanged)
	{
		touchCheckPending = true;
	}
	if (touchViewZoom <= 1.0f)
	{
		TouchInstallBaseTransform(stretch, outW, outH);
		TouchCaptureBase(stretch, outW, outH);
		touchAppliedZoom = 1.0f;
		touchAppliedPanX = 0;
		touchAppliedPanY = 0;
	}
	else
	{
		if (!touchBaseValid || touchBaseOutW != outW || touchBaseOutH != outH ||
		    touchBaseStretch != stretch || touchBaseRenderer != sdl_renderer)
		{
			// No base capture for this geometry: install the base
			// state for one pass (nothing is presented with it —
			// the zoom state below replaces it before the copy),
			// capture it, and re-clamp the pan against the new
			// spans before installing the camera over it.
			TouchInstallBaseTransform(stretch, outW, outH);
			TouchCaptureBase(stretch, outW, outH);
			TouchClampViewPan();
			touchAppliedZoom = -1.0f; // force the zoom install below
		}
		int panX = int(std::lround(touchViewPanX));
		int panY = int(std::lround(touchViewPanY));
		if (touchAppliedZoom != touchViewZoom || touchAppliedPanX != panX ||
		    touchAppliedPanY != panY || geometryChanged)
		{
			TouchInstallZoomTransform();
		}
	}
	touchAppliedOutW = outW;
	touchAppliedOutH = outH;
	touchAppliedRenderer = sdl_renderer;
	if (touchCheckPending && !touchViewGestureActive)
	{
		touchCheckPending = false;
		TouchCheckTransform(stretch, outW, outH);
	}
	return stretch || touchViewZoom > 1.0f;
}
#endif // TPT_IOS

void blit(pixel *vid)
{
	SDL_UpdateTexture(sdl_texture, nullptr, vid, WINDOWW * sizeof (Uint32));
#ifdef TPT_IOS
	// [port] Present through the shared display/input transform (see
	// TouchApplyDisplayTransform above). When it manages the
	// presentation (the landscape stretch, or any zoomed view) the
	// renderer state already describes the mapping, so a plain
	// full-target copy presents through it, and the state is left in
	// place afterwards for input conversion. At rest in the letterbox
	// orientation the upstream path below runs, with the letterbox
	// state installed.
	if (TouchApplyDisplayTransform())
	{
		SDL_RenderClear(sdl_renderer);
		SDL_RenderCopy(sdl_renderer, sdl_texture, nullptr, nullptr);
		SDL_RenderPresent(sdl_renderer);
		return;
	}
#endif
	// need to clear the renderer if there are black edges (fullscreen, or resizable window)
	if (currentFrameOps.fullscreen || currentFrameOps.resizable)
		SDL_RenderClear(sdl_renderer);
	SDL_RenderCopy(sdl_renderer, sdl_texture, nullptr, nullptr);
	SDL_RenderPresent(sdl_renderer);
}

void UpdateRefreshRate()
{
	RefreshRate refreshRate;
	int displayIndex = SDL_GetWindowDisplayIndex(sdl_window);
	if (displayIndex >= 0)
	{
		SDL_DisplayMode displayMode;
		if (!SDL_GetCurrentDisplayMode(displayIndex, &displayMode) && displayMode.refresh_rate)
		{
			refreshRate = RefreshRateQueried{ displayMode.refresh_rate };
		}
	}
	ui::Engine::Ref().SetRefreshRate(refreshRate);
}

void SDLOpen()
{
	if (SDL_InitSubSystem(SDL_INIT_VIDEO) < 0)
	{
		fprintf(stderr, "Initializing SDL (video subsystem): %s\n", SDL_GetError());
		Platform::Exit(-1);
	}
	Clipboard::Init();

	SDLSetScreen();

	int displayIndex = SDL_GetWindowDisplayIndex(sdl_window);
	if (displayIndex >= 0)
	{
		SDL_Rect rect;
		if (!SDL_GetDisplayUsableBounds(displayIndex, &rect))
		{
			desktopWidth = rect.w;
			desktopHeight = rect.h;
		}
	}
	UpdateRefreshRate();

	StopTextInput();
}

void SDLClose()
{
	if (SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_OPENGL)
	{
		// * nvidia-460 egl registers callbacks with x11 that end up being called
		//   after egl is unloaded unless we grab it here and release it after
		//   sdl closes the display. this is an nvidia driver weirdness but
		//   technically an sdl bug. glfw has this fixed:
		//   https://github.com/glfw/glfw/commit/9e6c0c747be838d1f3dc38c2924a47a42416c081
		SDL_GL_LoadLibrary(nullptr);
		SDL_QuitSubSystem(SDL_INIT_VIDEO);
		SDL_GL_UnloadLibrary();
	}
	SDL_Quit();
}

void SDLSetScreen()
{
	auto newFrameOps = ui::Engine::Ref().windowFrameOps;
	auto newVsyncHint = false; // TODO: DrawLimitVsync
	if (FORCE_WINDOW_FRAME_OPS == forceWindowFrameOpsEmbedded)
	{
		newFrameOps.resizable = false;
		newFrameOps.fullscreen = false;
		newFrameOps.changeResolution = false;
		newFrameOps.forceIntegerScaling = false;
	}
	if (FORCE_WINDOW_FRAME_OPS == forceWindowFrameOpsHandheld)
	{
		newFrameOps.resizable = false;
		newFrameOps.fullscreen = true;
		newFrameOps.changeResolution = false;
		newFrameOps.forceIntegerScaling = false;
	}

	auto currentFrameOpsNorm = currentFrameOps.Normalize();
	auto newFrameOpsNorm = newFrameOps.Normalize();
	auto recreate = !sdl_window ||
	                // Recreate the window when toggling fullscreen, due to occasional issues
	                newFrameOpsNorm.fullscreen       != currentFrameOpsNorm.fullscreen       ||
	                // Also recreate it when enabling resizable windows, to fix bugs on windows,
	                //  see https://github.com/jacob1/The-Powder-Toy/issues/24
	                newFrameOpsNorm.resizable        != currentFrameOpsNorm.resizable        ||
	                newFrameOpsNorm.changeResolution != currentFrameOpsNorm.changeResolution ||
	                newFrameOpsNorm.blurryScaling    != currentFrameOpsNorm.blurryScaling    ||
	                newVsyncHint != vsyncHint;

	if (!(recreate ||
	      newFrameOpsNorm.scale               != currentFrameOpsNorm.scale               ||
	      newFrameOpsNorm.forceIntegerScaling != currentFrameOpsNorm.forceIntegerScaling))
	{
		return;
	}

	auto size = WINDOW * newFrameOpsNorm.scale;
	if (sdl_window && newFrameOpsNorm.resizable)
	{
		SDL_GetWindowSize(sdl_window, &size.X, &size.Y);
	}

	if (recreate)
	{
		if (sdl_texture)
		{
			SDL_DestroyTexture(sdl_texture);
			sdl_texture = nullptr;
		}
		if (sdl_renderer)
		{
			SDL_DestroyRenderer(sdl_renderer);
			sdl_renderer = nullptr;
		}
		if (sdl_window)
		{
			SaveWindowPosition();
			SDL_DestroyWindow(sdl_window);
			sdl_window = nullptr;
		}

		unsigned int flags = 0;
		unsigned int rendererFlags = 0;
		if (newFrameOpsNorm.fullscreen)
		{
			flags = newFrameOpsNorm.changeResolution ? SDL_WINDOW_FULLSCREEN : SDL_WINDOW_FULLSCREEN_DESKTOP;
		}
		if (newFrameOpsNorm.resizable)
		{
			flags |= SDL_WINDOW_RESIZABLE;
		}
		if (vsyncHint)
		{
			rendererFlags |= SDL_RENDERER_PRESENTVSYNC;
		}
		sdl_window = SDL_CreateWindow(APPNAME, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, size.X, size.Y, flags);
		if (!sdl_window)
		{
			fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
			Platform::Exit(-1);
		}
		if constexpr (SET_WINDOW_ICON)
		{
			WindowIcon(sdl_window);
		}
		SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
		SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, newFrameOpsNorm.blurryScaling ? "linear" : "nearest");
		sdl_renderer = SDL_CreateRenderer(sdl_window, -1, rendererFlags);
		if (!sdl_renderer)
		{
			fprintf(stderr, "SDL_CreateRenderer failed; available renderers:\n");
			int num = SDL_GetNumRenderDrivers();
			for (int i = 0; i < num; ++i)
			{
				SDL_RendererInfo info;
				SDL_GetRenderDriverInfo(i, &info);
				fprintf(stderr, " - %s\n", info.name);
			}
			Platform::Exit(-1);
		}
		SDL_RenderSetLogicalSize(sdl_renderer, WINDOWW, WINDOWH);
		sdl_texture = SDL_CreateTexture(sdl_renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, WINDOWW, WINDOWH);
		if (!sdl_texture)
		{
			fprintf(stderr, "SDL_CreateTexture failed: %s\n", SDL_GetError());
			Platform::Exit(-1);
		}
		SDL_RaiseWindow(sdl_window);
		Clipboard::RecreateWindow();
	}
	SDL_RenderSetIntegerScale(sdl_renderer, newFrameOpsNorm.forceIntegerScaling ? SDL_TRUE : SDL_FALSE);
	if (!(newFrameOpsNorm.resizable && SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_MAXIMIZED))
	{
		SDL_SetWindowSize(sdl_window, size.X, size.Y);
		LoadWindowPosition();
	}
	ApplyFpsLimit();
	if (newFrameOpsNorm.fullscreen)
	{
		SDL_RaiseWindow(sdl_window);
	}
	currentFrameOps = newFrameOps;
	vsyncHint = newVsyncHint;
}

#ifdef TPT_IOS
// [port] Touch input translation.
//
// SDL's own touch-to-mouse emulation is disabled (see PowderToy.cpp) and
// finger events are translated here into the same engine calls the
// SDL_MOUSE* cases in EventProcess make, so the entire interface below this
// layer is unchanged upstream code:
//
// All positions go through TouchToLogical, which converts with the
// renderer's current transform state — the same state blit() presents
// through, including the full-screen landscape stretch. Display and
// input share one transform by construction; see the block above
// blit() for the details and for the v100.1.1 mismatch this replaced.
//
//   tap              -> left click
//   drag             -> left-button drag (draws in the simulation, drags
//                       scroll panels via the upstream TouchUI panning,
//                       scrolls the tool strip via its mouse-position logic)
//   long press       -> middle click (picks/samples the element under the
//                       finger; the desktop middle-click behaviour)
//   two-finger tap   -> right click (draws with the secondary element,
//                       the eraser by default)
//   two-finger double tap -> reset the view to full size (zoom 1)
//   pinch in the simulation area
//                    -> zoom the view (1x-8x), centred on the pinch
//                       midpoint: the game point under the fingers
//                       stays under the fingers. Since port v100.1.4
//                       the pinch no longer resizes the brush; brush
//                       size is set in the game's own brush menu.
//   two-finger drag in the simulation area
//                    -> pan the zoomed view; at zoom 1 there is no view
//                       pan, so the drag travels the chunked world
//                       camera instead (port v100.2.0): the world
//                       content follows the fingers
//   pinch / two-finger drag starting outside the simulation area
//                    -> mouse wheel at the midpoint, as before (scrolls
//                       panels and menus; the view does not move)
//
// While a one-finger drag draws in the simulation, the game's own zoom
// window (the desktop magnifier) is switched on and follows the finger, so
// the finger does not hide the exact cells being placed; it is switched
// back off when the stroke ends, unless the user had it on already.
//
// Apple Pencil: SDL2's UIKit backend reports the Pencil as a DIRECT touch
// device, exactly like a finger (SDL_GetTouchDeviceType cannot tell them
// apart), but it forwards the raw UITouch.force as the event pressure —
// and on iPad a finger always reports force 0 while a Pencil reports its
// real force. A slot that reports pressure is therefore treated as a
// Pencil. A Pencil is a full pointing device, exactly like a finger: a
// tap is a click anywhere (palette, buttons, dialogs), delivered at the
// exact tip-down position, and a stroke presses at the exact tip-down
// position and draws from there. The finger magnifier is never switched
// on for it, and, if the Touch.PencilPressureBrush pref is enabled, its
// pressure drives the brush size for the duration of the stroke. The one
// difference from a finger is a smaller hold radius (see TouchFingerMoved
// for how a press is decided between tap, hold and drag, and why the
// radius must not be zero).
//
// See CHANGES.md.
namespace
{
	constexpr int touchHoldRadius = 12;       // logical px a finger press may wander before it becomes a drag (see TouchFingerMoved)
	constexpr int touchPencilHoldRadius = 6;  // same for a Pencil: smaller (its tip has no settle transient), never 0
	constexpr Uint32 touchLongPressMs = 450; // hold time for a long press (pick)
	constexpr Uint32 touchTapMaxMs = 350;    // max duration of a two-finger tap
	constexpr Uint32 touchDoubleTapMs = 400; // two two-finger taps this close together reset the view
	constexpr float touchGestureTapDrift = 0.05f;   // max |pinch distance change| for a gesture to count as a tap
	constexpr float touchGestureTapMidMove = 14.0f; // max midpoint movement (window points) for a gesture to count as a tap
	constexpr int touchWheelStepPx = 12;     // pinch/drag distance per wheel step
	constexpr float touchPencilPressureMin = 0.05f; // UITouch.force above this means Apple Pencil (fingers report 0 on iPad)
	constexpr float touchPencilForceMax = 4.1667f;  // UITouch.maximumPossibleForce for Apple Pencil

	struct TouchFinger
	{
		SDL_FingerID id = -1;
		bool active = false;
		bool dragging = false; // a left-button press is currently held for this finger
		bool consumed = false; // long press fired, or this finger is a gesture leftover
		int startX = 0, startY = 0; // logical coordinates
		int x = 0, y = 0;           // logical coordinates
		float nx = 0, ny = 0;       // normalised window position (0..1)
		Uint32 downTime = 0;
		bool isPencil = false; // latched once this slot reports pressure (see TouchNotePressure)
		float pressure = 0;    // last raw UITouch.force reported for this slot
	};

	struct TouchState
	{
		TouchFinger fingers[2];
		int fingerCount = 0;
		bool gesture = false;      // two fingers are down
		bool gestureMoved = false; // the gesture turned into a pinch/drag (not a tap)
		Uint32 gestureStartTime = 0;
		int gestureLastDist = 0;
		int gestureMidY = 0;
		int pinchRemainder = 0; // pinch distance not yet emitted as wheel steps
		int dragRemainder = 0;  // two-finger drag not yet emitted as wheel steps
		bool gestureZoom = false;   // the gesture started in the simulation area: it zooms/pans the view
		float gestureStartDist = 0; // finger distance (window points) at gesture start
		float gestureLastDistF = 0; // finger distance at the previous motion event
		float gestureStartMidNx = 0, gestureStartMidNy = 0; // normalised midpoint at gesture start
		float gestureLastMidNx = 0, gestureLastMidNy = 0;   // normalised midpoint at the previous motion event
		float gestureMaxDrift = 0;    // largest |distance / start distance - 1| seen (tap detection)
		float gestureMaxMidMove = 0;  // largest midpoint displacement from the start (window points; tap detection)
		Uint32 lastTwoFingerTapTime = 0; // for two-finger double tap (view reset)
		bool autoZoom = false;  // the touch layer switched the zoom window on
		bool pencilBrushActive = false; // a Pencil stroke is pressure-sizing the brush
		ui::Point pencilBaseBrush{ 0, 0 };    // the user's brush size, restored when the stroke ends
		ui::Point pencilBrushCurrent{ 0, 0 }; // the size currently applied for the stroke
	};
	TouchState touchState;

	// TouchToLogical is defined above blit(), next to the shared
	// display/input transform it converts through.

	void TouchMouseDown(int x, int y, unsigned button)
	{
		mousex = x;
		mousey = y;
		mouseButton = int(button);
		hasMouseMoved = true;
		ui::Engine::Ref().onMouseDown(x, y, button);
		mouseDown = true;
	}

	void TouchMouseUp(int x, int y, unsigned button)
	{
		mousex = x;
		mousey = y;
		mouseButton = int(button);
		ui::Engine::Ref().onMouseUp(x, y, button);
		mouseDown = false;
	}

	void TouchMouseMove(int x, int y)
	{
		mousex = x;
		mousey = y;
		hasMouseMoved = true;
		ui::Engine::Ref().onMouseMove(x, y);
	}

	void TouchSetAutoZoom(bool on)
	{
		auto &controller = GameController::Ref();
		if (on && !controller.GetZoomEnabled())
		{
			controller.SetZoomEnabled(true);
			touchState.autoZoom = true;
		}
		else if (!on && touchState.autoZoom)
		{
			controller.SetZoomEnabled(false);
			touchState.autoZoom = false;
		}
	}

	// [port] Record a slot's pressure and latch the Pencil classification.
	// If the stroke already switched the finger magnifier on before the
	// first pressure report arrived, switch it back off: a Pencil draws
	// exactly at its tip and must not be magnified.
	void TouchNotePressure(TouchFinger &f, float pressure)
	{
		f.pressure = pressure;
		if (!f.isPencil && pressure > touchPencilPressureMin)
		{
			f.isPencil = true;
			TouchSetAutoZoom(false);
		}
	}

	// [port] Optional pressure -> brush size for Pencil strokes, behind
	// the Touch.PencilPressureBrush pref (default off, read at stroke
	// start). Light touch draws at half the chosen brush size, full force
	// at 1.5x; the user's own brush size is restored when the stroke ends.
	void TouchApplyPressureBrush(TouchFinger &f)
	{
		if (!touchState.pencilBrushActive)
		{
			return;
		}
		float p = f.pressure / touchPencilForceMax;
		if (p < 0.f)
		{
			p = 0.f;
		}
		if (p > 1.f)
		{
			p = 1.f;
		}
		float scale = 0.5f + p;
		ui::Point base = touchState.pencilBaseBrush;
		ui::Point target{ std::max(0, int(std::lround(float(base.X) * scale))),
		                  std::max(0, int(std::lround(float(base.Y) * scale))) };
		if (target.X != touchState.pencilBrushCurrent.X || target.Y != touchState.pencilBrushCurrent.Y)
		{
			touchState.pencilBrushCurrent = target;
			GameController::Ref().SetBrushSize(target);
		}
	}

	void TouchBeginPressureBrush(TouchFinger &f)
	{
		if (!f.isPencil || !GlobalPrefs::Ref().Get("Touch.PencilPressureBrush", false))
		{
			return;
		}
		touchState.pencilBaseBrush = GameController::Ref().GetBrushSize();
		touchState.pencilBrushCurrent = touchState.pencilBaseBrush;
		touchState.pencilBrushActive = true;
		TouchApplyPressureBrush(f);
	}

	void TouchEndPressureBrush()
	{
		if (touchState.pencilBrushActive)
		{
			GameController::Ref().SetBrushSize(touchState.pencilBaseBrush);
			touchState.pencilBrushActive = false;
		}
	}

	// End the first finger's mouse stroke, if any, without a click.
	void TouchEndStroke()
	{
		auto &f = touchState.fingers[0];
		if (f.dragging)
		{
			TouchMouseUp(f.x, f.y, SDL_BUTTON_LEFT);
			f.dragging = false;
		}
		TouchSetAutoZoom(false);
		TouchEndPressureBrush();
	}

	void TouchBeginDrag(TouchFinger &f)
	{
		TouchMouseDown(f.startX, f.startY, SDL_BUTTON_LEFT);
		f.dragging = true;
		if (f.startX < XRES && f.startY < YRES && !f.isPencil)
		{
			// drawing in the simulation: bring up the magnifier (fingers
			// only; a Pencil tip is exact and gets no magnifier)
			TouchSetAutoZoom(true);
		}
		TouchBeginPressureBrush(f);
		if (f.x != f.startX || f.y != f.startY)
		{
			TouchMouseMove(f.x, f.y);
		}
	}

	int TouchFingerDistance()
	{
		auto &a = touchState.fingers[0];
		auto &b = touchState.fingers[1];
		int dx = a.x - b.x, dy = a.y - b.y;
		return int(std::sqrt(float(dx * dx + dy * dy)));
	}

	// Distance between the two gesture fingers in window points
	// (normalised positions scaled by the window size): the space the
	// pinch ratio and the tap thresholds are judged in, undistorted
	// by the game's non-uniform display stretch.
	float TouchFingerDistancePoints()
	{
		auto &a = touchState.fingers[0];
		auto &b = touchState.fingers[1];
		int winW = 0, winH = 0;
		SDL_GetWindowSize(sdl_window, &winW, &winH);
		float dx = (a.nx - b.nx) * float(winW);
		float dy = (a.ny - b.ny) * float(winH);
		return std::sqrt(dx * dx + dy * dy);
	}

	// A normalised midpoint's displacement from the gesture's start
	// midpoint, in window points.
	float TouchMidpointMovePoints(float midNx, float midNy)
	{
		int winW = 0, winH = 0;
		SDL_GetWindowSize(sdl_window, &winW, &winH);
		float dx = (midNx - touchState.gestureStartMidNx) * float(winW);
		float dy = (midNy - touchState.gestureStartMidNy) * float(winH);
		return std::sqrt(dx * dx + dy * dy);
	}

	void TouchFingerDown(const SDL_TouchFingerEvent &tf)
	{
		int x, y;
		TouchToLogical(tf.x, tf.y, x, y);
		if (touchState.fingerCount == 1 && !touchState.gesture &&
		    touchState.fingers[0].consumed && !touchState.fingers[0].dragging)
		{
			// a consumed leftover from a finished gesture is still down;
			// forget it and treat this press as a fresh first finger
			touchState.fingers[0].active = false;
			touchState.fingerCount = 0;
		}
		if (touchState.fingerCount == 0)
		{
			auto &f = touchState.fingers[0];
			f = TouchFinger{};
			f.id = tf.fingerId;
			f.active = true;
			f.startX = f.x = x;
			f.startY = f.y = y;
			f.nx = tf.x;
			f.ny = tf.y;
			f.downTime = SDL_GetTicks();
			TouchNotePressure(f, tf.pressure);
			touchState.fingerCount = 1;
		}
		else if (touchState.fingerCount == 1 && !touchState.gesture)
		{
			auto &f0 = touchState.fingers[0];
			TouchEndStroke();
			f0.consumed = true; // its release must not turn into a click
			auto &f1 = touchState.fingers[1];
			f1 = TouchFinger{};
			f1.id = tf.fingerId;
			f1.active = true;
			f1.consumed = true;
			f1.startX = f1.x = x;
			f1.startY = f1.y = y;
			f1.nx = tf.x;
			f1.ny = tf.y;
			f1.downTime = SDL_GetTicks();
			TouchNotePressure(f1, tf.pressure);
			touchState.fingerCount = 2;
			touchState.gesture = true;
			touchState.gestureMoved = false;
			touchState.gestureStartTime = SDL_GetTicks();
			touchState.gestureLastDist = TouchFingerDistance();
			touchState.gestureMidY = (f0.y + f1.y) / 2;
			touchState.pinchRemainder = 0;
			touchState.dragRemainder = 0;
			// A gesture that starts in the simulation area drives the
			// view (pinch zooms, drag pans); one that starts outside
			// it (the tool strip, the menus) keeps the wheel behaviour
			// it had before the view could zoom.
			int midX = (f0.startX + f1.startX) / 2;
			int midY = (f0.startY + f1.startY) / 2;
			touchState.gestureZoom = midX >= 0 && midX < XRES && midY >= 0 && midY < YRES;
			touchState.gestureStartDist = touchState.gestureLastDistF = TouchFingerDistancePoints();
			touchState.gestureStartMidNx = touchState.gestureLastMidNx = (f0.nx + f1.nx) / 2.0f;
			touchState.gestureStartMidNy = touchState.gestureLastMidNy = (f0.ny + f1.ny) / 2.0f;
			touchState.gestureMaxDrift = 0.0f;
			touchState.gestureMaxMidMove = 0.0f;
			touchViewGestureActive = true;
		}
		// third and further fingers are ignored
	}

	void TouchFingerMoved(const SDL_TouchFingerEvent &tf)
	{
		int x, y;
		TouchToLogical(tf.x, tf.y, x, y);
		TouchFinger *finger = nullptr;
		for (auto &f : touchState.fingers)
		{
			if (f.active && f.id == tf.fingerId)
			{
				finger = &f;
				break;
			}
		}
		if (!finger)
		{
			return;
		}
		finger->x = x;
		finger->y = y;
		finger->nx = tf.x;
		finger->ny = tf.y;
		TouchNotePressure(*finger, tf.pressure);
		if (touchState.gesture)
		{
			auto &f0 = touchState.fingers[0];
			auto &f1 = touchState.fingers[1];
			if (touchState.gestureZoom)
			{
				// View gesture: spread/pinch zooms about the midpoint
				// (the game point under it stays under it), and the
				// midpoint's own movement pans. Nothing is forwarded
				// to the engine; whether this was really a zoom/pan
				// or just a fat two-finger tap is decided by how far
				// things moved, in TouchFingerUp.
				float midNx = (f0.nx + f1.nx) / 2.0f;
				float midNy = (f0.ny + f1.ny) / 2.0f;
				float dist = TouchFingerDistancePoints();
				if (touchState.gestureLastDistF > 0.0f && dist > 0.0f)
				{
					TouchViewZoomAt(touchViewZoom * dist / touchState.gestureLastDistF, midNx, midNy);
				}
				TouchViewPanBy(midNx - touchState.gestureLastMidNx, midNy - touchState.gestureLastMidNy);
				TouchWorldPanBy(midNx - touchState.gestureLastMidNx, midNy - touchState.gestureLastMidNy);
				if (touchState.gestureStartDist > 0.0f)
				{
					float drift = std::fabs(dist / touchState.gestureStartDist - 1.0f);
					if (drift > touchState.gestureMaxDrift)
					{
						touchState.gestureMaxDrift = drift;
					}
				}
				float midMove = TouchMidpointMovePoints(midNx, midNy);
				if (midMove > touchState.gestureMaxMidMove)
				{
					touchState.gestureMaxMidMove = midMove;
				}
				if (touchState.gestureMaxDrift > touchGestureTapDrift ||
				    touchState.gestureMaxMidMove > touchGestureTapMidMove)
				{
					touchState.gestureMoved = true;
				}
				touchState.gestureLastDistF = dist;
				touchState.gestureLastMidNx = midNx;
				touchState.gestureLastMidNy = midNy;
				return;
			}
			int midX = (f0.x + f1.x) / 2;
			int midY = (f0.y + f1.y) / 2;
			int dist = TouchFingerDistance();
			touchState.pinchRemainder += dist - touchState.gestureLastDist;
			touchState.gestureLastDist = dist;
			touchState.dragRemainder += -(midY - touchState.gestureMidY);
			touchState.gestureMidY = midY;
			while (touchState.pinchRemainder >= touchWheelStepPx)
			{
				ui::Engine::Ref().onMouseWheel(midX, midY, 1);
				touchState.pinchRemainder -= touchWheelStepPx;
				touchState.gestureMoved = true;
			}
			while (touchState.pinchRemainder <= -touchWheelStepPx)
			{
				ui::Engine::Ref().onMouseWheel(midX, midY, -1);
				touchState.pinchRemainder += touchWheelStepPx;
				touchState.gestureMoved = true;
			}
			while (touchState.dragRemainder >= touchWheelStepPx)
			{
				ui::Engine::Ref().onMouseWheel(midX, midY, 1);
				touchState.dragRemainder -= touchWheelStepPx;
				touchState.gestureMoved = true;
			}
			while (touchState.dragRemainder <= -touchWheelStepPx)
			{
				ui::Engine::Ref().onMouseWheel(midX, midY, -1);
				touchState.dragRemainder += touchWheelStepPx;
				touchState.gestureMoved = true;
			}
			return;
		}
		if (finger->consumed)
		{
			return;
		}
		if (!finger->dragging)
		{
			// A press stays undecided until it is released (a tap),
			// held (a long press, see TouchUpdate) or dragged. It
			// becomes a drag only once it has wandered at least the
			// hold radius from the touchdown point; below the radius no
			// mouse events are forwarded at all, so a tap's release can
			// synthesise a clean click (see TouchFingerUp) and a hold
			// can still become a long press. Forwarding motion during
			// a tap breaks clicks throughout the upstream UI: a
			// ScrollPanel in TouchUI mode treats a moved press as a
			// pan and disarms its child buttons, and a Button cancels
			// its pending click if the pointer leaves it while pressed
			// (with a zero radius, every Pencil tap was turned into a
			// drag on the first micro-motion and no UI element could
			// be tapped with the Pencil at all — first device verdict).
			//
			// The radius is also what makes the long press reachable
			// on real hardware. A fingertip's contact centroid
			// migrates by millimetres as the finger settles after
			// touchdown, and trembles while held; the previous radii
			// (6 logical px for a finger, 3 for a Pencil — about
			// 2.2 mm and 1.1 mm on an 11" iPad) were crossed by that
			// alone long before the 450 ms hold time elapsed, the
			// press latched into a drag, and the long press could
			// then never fire (second device verdict: the finger pick
			// never fired at all). The finger radius now allows about
			// 4.4 mm of wander, comfortably above the settle-and-
			// tremble envelope; a Pencil tip has no settle transient,
			// so its radius can stay smaller. Once a drag does begin,
			// TouchBeginDrag presses at the recorded start point and
			// moves to the current point, so no drawn content or pan
			// displacement is lost to the deferral.
			int radius = finger->isPencil ? touchPencilHoldRadius : touchHoldRadius;
			int dx = finger->x - finger->startX, dy = finger->y - finger->startY;
			if (dx * dx + dy * dy >= radius * radius)
			{
				TouchBeginDrag(*finger);
			}
		}
		else
		{
			TouchMouseMove(x, y);
			TouchApplyPressureBrush(*finger);
		}
	}

	void TouchFingerUp(const SDL_TouchFingerEvent &tf)
	{
		int x, y;
		TouchToLogical(tf.x, tf.y, x, y);
		if (touchState.gesture)
		{
			// First release ends the gesture. A quick, still two-finger
			// press is a tap -> right click where the first finger
			// landed — unless it is the second such tap in quick
			// succession, which is a double tap and resets the view
			// instead (and does not right-click). A gesture that
			// zoomed or panned is neither, and breaks any tap pairing.
			if (!touchState.gestureMoved && SDL_GetTicks() - touchState.gestureStartTime < touchTapMaxMs)
			{
				Uint32 now = SDL_GetTicks();
				if (now - touchState.lastTwoFingerTapTime < touchDoubleTapMs)
				{
					TouchViewReset();
					touchState.lastTwoFingerTapTime = 0;
				}
				else
				{
					auto &f0 = touchState.fingers[0];
					TouchMouseDown(f0.startX, f0.startY, SDL_BUTTON_RIGHT);
					TouchMouseUp(f0.startX, f0.startY, SDL_BUTTON_RIGHT);
					touchState.lastTwoFingerTapTime = now;
				}
			}
			else if (touchState.gestureMoved)
			{
				touchState.lastTwoFingerTapTime = 0;
			}
			touchState.gesture = false;
			touchViewGestureActive = false;
			touchCheckPending = true; // verify the settled view state
			// Whichever finger is still down stays consumed until it is
			// released; compact it into slot 0 so the single-finger logic
			// below (and TouchUpdate) only ever has to look there.
			TouchFinger remaining;
			bool haveRemaining = false;
			for (auto &f : touchState.fingers)
			{
				if (f.active && f.id != tf.fingerId)
				{
					remaining = f;
					haveRemaining = true;
				}
				f.active = false;
			}
			if (haveRemaining)
			{
				remaining.consumed = true;
				touchState.fingers[0] = remaining;
				touchState.fingerCount = 1;
			}
			else
			{
				touchState.fingerCount = 0;
			}
			return;
		}
		for (auto &f : touchState.fingers)
		{
			if (!f.active || f.id != tf.fingerId)
			{
				continue;
			}
			f.x = x;
			f.y = y;
			if (f.dragging)
			{
				TouchMouseMove(x, y);
				TouchMouseUp(x, y, SDL_BUTTON_LEFT);
				f.dragging = false;
				TouchSetAutoZoom(false);
				TouchEndPressureBrush();
			}
			else if (!f.consumed)
			{
				// a tap: press and release in place, with no mouse motion
				// in between, so the upstream click machinery (down and
				// up on the same component, pointer never leaving it)
				// fires exactly as for a mouse click. A Pencil tap is
				// delivered at the exact tip-down position; a finger tap
				// at the release position (a fingertip has no exact point).
				int tx = f.isPencil ? f.startX : x;
				int ty = f.isPencil ? f.startY : y;
				TouchMouseDown(tx, ty, SDL_BUTTON_LEFT);
				TouchMouseUp(tx, ty, SDL_BUTTON_LEFT);
			}
			f.active = false;
			touchState.fingerCount = 0;
			return;
		}
	}

	// Called every frame from EngineProcess: turns a held finger into a
	// long press (middle click = pick/sample element). A press reaches
	// this only if it never left the hold radius (see TouchFingerMoved):
	// wander inside the radius is the natural settle and tremble of a
	// held finger, not the start of a drag, and it does not reset the
	// hold timer, which runs from the touchdown time.
	void TouchUpdate()
	{
		if (touchState.gesture || touchState.fingerCount != 1)
		{
			return;
		}
		auto &f = touchState.fingers[0];
		if (!f.active || f.dragging || f.consumed)
		{
			return;
		}
		if (SDL_GetTicks() - f.downTime >= touchLongPressMs)
		{
			f.consumed = true;
			// The pick is delivered at the touchdown point — the spot
			// the user aimed at. The live position is wherever the
			// contact centroid has settled, which can be a few px away
			// and could sample a neighbouring element, or nothing at
			// all. The down/up pair is a complete click: the game's
			// sample tool acts on the down (it sets the active element
			// to the one under that point), and nothing on the up
			// undoes it.
			TouchMouseDown(f.startX, f.startY, SDL_BUTTON_MIDDLE);
			TouchMouseUp(f.startX, f.startY, SDL_BUTTON_MIDDLE);
		}
	}
}
#endif // TPT_IOS

static void EventProcess(const SDL_Event &event)
{
	auto &engine = ui::Engine::Ref();
	switch (event.type)
	{
#ifdef TPT_IOS
	// [port] finger input, translated above; see CHANGES.md
	case SDL_FINGERDOWN:
		TouchFingerDown(event.tfinger);
		break;
	case SDL_FINGERMOTION:
		TouchFingerMoved(event.tfinger);
		break;
	case SDL_FINGERUP:
		TouchFingerUp(event.tfinger);
		break;
#endif
	case SDL_QUIT:
		if (ALLOW_QUIT && (engine.GetFastQuit() || engine.CloseWindow()))
		{
			engine.Exit();
		}
		break;
	case SDL_KEYDOWN:
		if (SDL_GetModState() & KMOD_GUI)
		{
			break;
		}
		if (engine.GetGlobalQuit() && ALLOW_QUIT && !event.key.repeat && event.key.keysym.sym == 'q' && (event.key.keysym.mod&KMOD_CTRL) && !(event.key.keysym.mod&KMOD_ALT))
			engine.ConfirmExit();
		else
			engine.onKeyPress(event.key.keysym.sym, event.key.keysym.scancode, event.key.repeat, event.key.keysym.mod&KMOD_SHIFT, event.key.keysym.mod&KMOD_CTRL, event.key.keysym.mod&KMOD_ALT);
		break;
	case SDL_KEYUP:
		if (SDL_GetModState() & KMOD_GUI)
		{
			break;
		}
		engine.onKeyRelease(event.key.keysym.sym, event.key.keysym.scancode, event.key.repeat, event.key.keysym.mod&KMOD_SHIFT, event.key.keysym.mod&KMOD_CTRL, event.key.keysym.mod&KMOD_ALT);
		break;
	case SDL_TEXTINPUT:
		if (SDL_GetModState() & KMOD_GUI)
		{
			break;
		}
		engine.onTextInput(ByteString(event.text.text).FromUtf8());
		break;
	case SDL_TEXTEDITING:
		if (SDL_GetModState() & KMOD_GUI)
		{
			break;
		}
		engine.onTextEditing(ByteString(event.edit.text).FromUtf8(), event.edit.start);
		break;
	case SDL_MOUSEWHEEL:
	{
		// int x = event.wheel.x;
		int y = event.wheel.y;
		if (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED)
		{
			// x *= -1;
			y *= -1;
		}

		engine.onMouseWheel(mousex, mousey, y); // TODO: pass x?
		break;
	}
	case SDL_MOUSEMOTION:
		mousex = event.motion.x;
		mousey = event.motion.y;
		engine.onMouseMove(mousex, mousey);

		hasMouseMoved = true;
		break;
	case SDL_DROPFILE:
		engine.onFileDrop(event.drop.file);
		SDL_free(event.drop.file);
		break;
	case SDL_MOUSEBUTTONDOWN:
		// if mouse hasn't moved yet, sdl will send 0,0. We don't want that
		if (hasMouseMoved)
		{
			mousex = event.button.x;
			mousey = event.button.y;
		}
		mouseButton = event.button.button;
		engine.onMouseDown(mousex, mousey, mouseButton);

		mouseDown = true;
		if constexpr (!DEBUG)
		{
			SDL_CaptureMouse(SDL_TRUE);
		}
		break;
	case SDL_MOUSEBUTTONUP:
		// if mouse hasn't moved yet, sdl will send 0,0. We don't want that
		if (hasMouseMoved)
		{
			mousex = event.button.x;
			mousey = event.button.y;
		}
		mouseButton = event.button.button;
		engine.onMouseUp(mousex, mousey, mouseButton);

		mouseDown = false;
		if constexpr (!DEBUG)
		{
			SDL_CaptureMouse(SDL_FALSE);
		}
		break;
	case SDL_WINDOWEVENT:
	{
		switch (event.window.event)
		{
		case SDL_WINDOWEVENT_SHOWN:
			if (!calculatedInitialMouse)
			{
				//initial mouse coords, sdl won't tell us this if mouse hasn't moved
				CalculateMousePosition(&mousex, &mousey);
				engine.initialMouse(mousex, mousey);
				engine.onMouseMove(mousex, mousey);
				calculatedInitialMouse = true;
			}
			break;

		case SDL_WINDOWEVENT_DISPLAY_CHANGED:
			UpdateRefreshRate();
			break;
		}
		break;
	}
	}
}

std::optional<uint64_t> EngineProcess()
{
	auto &engine = ui::Engine::Ref();

	{
		auto nowNs = GetNowNs();
		if (clientTickSchedule.HasElapsed(nowNs))
		{
			TickClient();
			clientTickSchedule.SetNow(nowNs);
		}
		clientTickSchedule.Arm(10);
		if (fpsUpdateSchedule.HasElapsed(nowNs))
		{
			engine.SetFps(1e9f / correctedFrameTimeAvg);
			fpsUpdateSchedule.SetNow(nowNs);
		}
		fpsUpdateSchedule.Arm(5);
	}

	if (showLargeScreenDialog)
	{
		showLargeScreenDialog = false;
		LargeScreenDialog();
	}

	SDL_Event event;
	while (SDL_PollEvent(&event))
	{
		EventProcess(event);
	}
#ifdef TPT_IOS
	TouchUpdate(); // [port] long-press detection for the touch layer
#endif

	std::optional<uint64_t> delay;
	auto nowNs = GetNowNs();
	auto effectiveDrawLimit = engine.GetEffectiveDrawCap();
	auto doDraw = !effectiveDrawLimit || drawSchedule.HasElapsed(nowNs);
	auto fpsLimit = ui::Engine::Ref().GetFpsLimit();
	auto doSimTick = true;
	if (std::holds_alternative<FpsLimitExplicit>(fpsLimit))
	{
		doSimTick = tickSchedule.HasElapsed(nowNs);
	}
	else if (std::holds_alternative<FpsLimitFollowDraw>(fpsLimit))
	{
		doSimTick = doDraw;
	}
	if (doDraw)
	{
		engine.Tick();
	}
	if (doSimTick)
	{
		auto thisContributesToFps = engine.GetContributesToFps();
		if (prevContributesToFps && thisContributesToFps)
		{
			auto correctedFrameTime = tickSchedule.GetFrameTime();
			correctedFrameTimeAvg = correctedFrameTimeAvg + (correctedFrameTime - correctedFrameTimeAvg) * 0.05;
		}
		prevContributesToFps = thisContributesToFps;
		engine.SimTick();
		tickSchedule.SetNow(nowNs);
	}
	if (doDraw)
	{
		engine.Draw();
		drawSchedule.SetNow(nowNs);
		SDLSetScreen();
		blit(engine.g->Data());
	}
	if (effectiveDrawLimit)
	{
		delay = drawSchedule.Arm(float(*effectiveDrawLimit)) / UINT64_C(1'000'000);
	}
	if (auto *fpsLimitExplicit = std::get_if<FpsLimitExplicit>(&fpsLimit))
	{
		auto simDelay = tickSchedule.Arm(fpsLimitExplicit->value) / UINT64_C(1'000'000);
		if (delay.has_value() && simDelay < *delay)
		{
			delay = simDelay;
		}
	}
	else if (std::holds_alternative<FpsLimitNone>(fpsLimit))
	{
		delay.reset();
	}
	return delay;
}
