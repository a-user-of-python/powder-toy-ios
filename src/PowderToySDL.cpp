#include "PowderToySDL.h"
#include "SimulationConfig.h"
#include "WindowIcon.h"
#include "Config.h"
#include "gui/interface/Engine.h"
#include "gui/game/GameController.h" // [port] for the touch layer's zoom window control
#include "graphics/Graphics.h"
#include "common/platform/Platform.h"
#include "common/clipboard/Clipboard.h"
#include "FrameSchedule.h"
#include <cmath> // [port]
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

void blit(pixel *vid)
{
	SDL_UpdateTexture(sdl_texture, nullptr, vid, WINDOWW * sizeof (Uint32));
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
//   tap              -> left click
//   drag             -> left-button drag (draws in the simulation, drags
//                       scroll panels via the upstream TouchUI panning,
//                       scrolls the tool strip via its mouse-position logic)
//   long press       -> middle click (picks/samples the element under the
//                       finger; the desktop middle-click behaviour)
//   two-finger tap   -> right click (draws with the secondary element,
//                       the eraser by default)
//   pinch            -> mouse wheel at the pinch midpoint (brush size, or
//                       zoom window size while the zoom window is up)
//   two-finger drag  -> mouse wheel at the midpoint (scrolls panels)
//
// While a one-finger drag draws in the simulation, the game's own zoom
// window (the desktop magnifier) is switched on and follows the finger, so
// the finger does not hide the exact cells being placed; it is switched
// back off when the stroke ends, unless the user had it on already.
//
// See CHANGES.md.
namespace
{
	constexpr int touchDragThreshold = 6;    // logical px before a press becomes a drag
	constexpr Uint32 touchLongPressMs = 450; // hold time for a long press (pick)
	constexpr Uint32 touchTapMaxMs = 350;    // max duration of a two-finger tap
	constexpr int touchWheelStepPx = 12;     // pinch/drag distance per wheel step

	struct TouchFinger
	{
		SDL_FingerID id = -1;
		bool active = false;
		bool dragging = false; // a left-button press is currently held for this finger
		bool consumed = false; // long press fired, or this finger is a gesture leftover
		int startX = 0, startY = 0; // logical coordinates
		int x = 0, y = 0;           // logical coordinates
		Uint32 downTime = 0;
	};

	struct TouchState
	{
		TouchFinger fingers[2];
		int fingerCount = 0;
		bool gesture = false;      // two fingers are down
		bool gestureMoved = false; // the gesture turned into a pinch/drag
		Uint32 gestureStartTime = 0;
		int gestureLastDist = 0;
		int gestureMidY = 0;
		int pinchRemainder = 0; // pinch distance not yet emitted as wheel steps
		int dragRemainder = 0;  // two-finger drag not yet emitted as wheel steps
		bool autoZoom = false;  // the touch layer switched the zoom window on
	};
	TouchState touchState;

	void TouchToLogical(float nx, float ny, int &lx, int &ly)
	{
		int ww = 0, wh = 0;
		SDL_GetWindowSize(sdl_window, &ww, &wh);
		float fx = 0, fy = 0;
		SDL_RenderWindowToLogical(sdl_renderer, int(nx * float(ww)), int(ny * float(wh)), &fx, &fy);
		lx = int(fx);
		ly = int(fy);
	}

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
	}

	void TouchBeginDrag(TouchFinger &f)
	{
		TouchMouseDown(f.startX, f.startY, SDL_BUTTON_LEFT);
		f.dragging = true;
		if (f.startX < XRES && f.startY < YRES)
		{
			// drawing in the simulation: bring up the magnifier
			TouchSetAutoZoom(true);
		}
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
			f.downTime = SDL_GetTicks();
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
			f1.downTime = SDL_GetTicks();
			touchState.fingerCount = 2;
			touchState.gesture = true;
			touchState.gestureMoved = false;
			touchState.gestureStartTime = SDL_GetTicks();
			touchState.gestureLastDist = TouchFingerDistance();
			touchState.gestureMidY = (f0.y + f1.y) / 2;
			touchState.pinchRemainder = 0;
			touchState.dragRemainder = 0;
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
		if (touchState.gesture)
		{
			auto &f0 = touchState.fingers[0];
			auto &f1 = touchState.fingers[1];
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
			int dx = finger->x - finger->startX, dy = finger->y - finger->startY;
			if (dx * dx + dy * dy >= touchDragThreshold * touchDragThreshold)
			{
				TouchBeginDrag(*finger);
			}
		}
		else
		{
			TouchMouseMove(x, y);
		}
	}

	void TouchFingerUp(const SDL_TouchFingerEvent &tf)
	{
		int x, y;
		TouchToLogical(tf.x, tf.y, x, y);
		if (touchState.gesture)
		{
			// first release ends the gesture; a quick, still two-finger
			// press is a tap -> right click where the first finger landed
			if (!touchState.gestureMoved && SDL_GetTicks() - touchState.gestureStartTime < touchTapMaxMs)
			{
				auto &f0 = touchState.fingers[0];
				TouchMouseDown(f0.startX, f0.startY, SDL_BUTTON_RIGHT);
				TouchMouseUp(f0.startX, f0.startY, SDL_BUTTON_RIGHT);
			}
			touchState.gesture = false;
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
			}
			else if (!f.consumed)
			{
				// a tap: press and release in place
				TouchMouseDown(x, y, SDL_BUTTON_LEFT);
				TouchMouseUp(x, y, SDL_BUTTON_LEFT);
			}
			f.active = false;
			touchState.fingerCount = 0;
			return;
		}
	}

	// Called every frame from EngineProcess: turns a still, held finger
	// into a long press (middle click = pick/sample element).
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
			TouchMouseDown(f.x, f.y, SDL_BUTTON_MIDDLE);
			TouchMouseUp(f.x, f.y, SDL_BUTTON_MIDDLE);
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
