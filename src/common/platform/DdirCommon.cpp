#include "Platform.h"
#include "common/String.h"
#include "Config.h"
#include <SDL.h>
#include <cstdlib>
#include <memory>

namespace Platform
{
ByteString DefaultDdir()
{
#ifdef TPT_IOS
	// [port] On iOS, SDL_GetPrefPath resolves into Library/Application
	// Support inside the app sandbox, which the user cannot see or back up.
	// Put the data folder in the app's Documents directory instead, so
	// saves, stamps and screenshots are visible in the Files app (the
	// bundle sets UIFileSharingEnabled). $HOME is the app container root
	// on iOS. See CHANGES.md.
	if (auto *home = std::getenv("HOME"))
	{
		return ByteString(home) + "/Documents";
	}
	// fall through to the SDL path if HOME is somehow unavailable
#endif
	auto ddir = std::unique_ptr<char, decltype(&SDL_free)>(SDL_GetPrefPath(nullptr, APPDATA), SDL_free);
	return ddir.get();
}
}
