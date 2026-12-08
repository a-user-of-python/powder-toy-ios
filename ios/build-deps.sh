#!/bin/bash
# Build The Powder Toy's dependencies for iOS (arm64, iphoneos SDK) into a
# prefix directory, with pkg-config files Meson can consume.
#
#   usage: bash ios/build-deps.sh <prefix> [workdir]
#
# Dependencies built from source (versions pinned):
#   SDL2 2.32.8, Lua 5.2.4, FFTW 3.3.10 (single precision), libpng 1.6.44,
#   jsoncpp 1.9.6
# zlib and bzip2 come from the iOS SDK itself. libcurl is not built; the game
# is configured with -Dhttp=false (see CHANGES.md).
set -euo pipefail

PREFIX="${1:?usage: build-deps.sh <prefix> [workdir]}"
WORK="${2:-$(pwd)/.deps-work}"
MINVER="15.0"
JOBS="$(sysctl -n hw.ncpu)"

mkdir -p "$PREFIX" "$WORK"
cd "$WORK"

export SDKROOT="$(xcrun --sdk iphoneos --show-sdk-path)"
export CFLAGS="-arch arm64 -miphoneos-version-min=$MINVER -isysroot $SDKROOT -O2"
export CXXFLAGS="$CFLAGS"
export CPPFLAGS="-isysroot $SDKROOT"
export LDFLAGS="-arch arm64 -miphoneos-version-min=$MINVER -isysroot $SDKROOT"
export CC="clang"
export CXX="clang++"

fetch() {
	# fetch <url> <dir>
	if [ ! -d "$2" ]; then
		echo "== downloading $1"
		curl -fL "$1" -o "_dl.tar.gz"
		mkdir -p "$2"
		tar -xzf "_dl.tar.gz" -C "$2" --strip-components=1
		rm -f "_dl.tar.gz"
	fi
}

# ---------------------------------------------------------------- SDL2
fetch "https://github.com/libsdl-org/SDL/releases/download/release-2.32.8/SDL2-2.32.8.tar.gz" sdl2
if [ ! -f "$PREFIX/lib/libSDL2.a" ]; then
	cmake -S sdl2 -B sdl2-build \
		-DCMAKE_SYSTEM_NAME=iOS \
		-DCMAKE_OSX_SYSROOT=iphoneos \
		-DCMAKE_OSX_ARCHITECTURES=arm64 \
		-DCMAKE_OSX_DEPLOYMENT_TARGET="$MINVER" \
		-DCMAKE_INSTALL_PREFIX="$PREFIX" \
		-DCMAKE_BUILD_TYPE=Release \
		-DSDL_SHARED=OFF -DSDL_STATIC=ON \
		-DSDL_TEST=OFF -DSDL_TEST_LIBRARY=OFF
	cmake --build sdl2-build -j "$JOBS"
	cmake --install sdl2-build
fi
ls -la "$PREFIX/lib/" | grep -i sdl || true
# SDL2's CMake install does not always provide libSDL2main.a on iOS; the UIKit
# main entry point lives in SDL_uikit_main.m upstream. If it is missing,
# build it ourselves into a libSDL2main.a so sdl2.pc's -lSDL2main resolves.
# SDL_MAIN_HANDLED is essential: without it, SDL_main.h renames this stub's
# main() to SDL_main as well (as it does the game's), and nothing provides
# the real main() the linker requires.
if [ ! -f "$PREFIX/lib/libSDL2main.a" ]; then
	echo "== building libSDL2main.a replacement (SDL_uikit_main)"
	cat > sdl_uikit_main.m <<'EOF'
#define SDL_MAIN_HANDLED
#include "SDL_main.h"
int main(int argc, char *argv[])
{
	return SDL_UIKitRunApp(argc, argv, SDL_main);
}
EOF
	clang -arch arm64 -miphoneos-version-min=$MINVER -isysroot "$SDKROOT" \
		-I"$PREFIX/include/SDL2" -c sdl_uikit_main.m -o sdl_uikit_main.o
	ar rc "$PREFIX/lib/libSDL2main.a" sdl_uikit_main.o
	ranlib "$PREFIX/lib/libSDL2main.a"
fi

# [port] sdl2.pc does not list SDL2main, but on iOS the executable needs
# it: SDL2main provides main(), which starts the app through
# SDL_UIKitRunApp. Append it to the pkg-config Libs line so Meson links
# it exactly like libSDL2. Idempotent: skipped if already present.
if ! grep -q 'lSDL2main' "$PREFIX/lib/pkgconfig/sdl2.pc"; then
	perl -pi -e 's/^Libs: (.*)$/Libs: $1 -lSDL2main/ if /^Libs:/' "$PREFIX/lib/pkgconfig/sdl2.pc"
fi
grep -q 'lSDL2main' "$PREFIX/lib/pkgconfig/sdl2.pc" || { echo 'sdl2.pc patch failed'; exit 1; }

# ---------------------------------------------------------------- Lua 5.2
fetch "https://www.lua.org/ftp/lua-5.2.4.tar.gz" lua
# [port] loslib.c calls system(), which the iOS SDK marks unavailable.
# Replace it with a constant failure result: os.execute() then reports
# failure to scripts instead of running a shell command (there is no
# shell on iOS). This patches the Lua dependency only, not TPT itself.
perl -pi -e 's/int stat = system\(cmd\);/int stat = 1; \/* port: no system() on iOS *\//' lua/src/loslib.c
grep -q 'system(cmd)' lua/src/loslib.c && { echo 'loslib patch failed'; exit 1; }
if [ ! -f "$PREFIX/lib/liblua.a" ]; then
	mkdir -p lua-obj
	for f in lua/src/*.c; do
		case "$f" in */lua.c|*/luac.c|*/print.c) continue ;; esac
		$CC $CFLAGS -DLUA_USE_MACOSX -I lua/src -c "$f" -o "lua-obj/$(basename "$f" .c).o"
	done
	ar rc "$PREFIX/lib/liblua.a" lua-obj/*.o
	ranlib "$PREFIX/lib/liblua.a"
	mkdir -p "$PREFIX/include/lua5.2"
	cp lua/src/lua.h lua/src/luaconf.h lua/src/lauxlib.h lua/src/lualib.h "$PREFIX/include/lua5.2/"
	for pc in lua5.2 lua5.2-c++; do
		cat > "$PREFIX/lib/pkgconfig/$pc.pc" <<EOF
prefix=$PREFIX
libdir=\${prefix}/lib
includedir=\${prefix}/include

Name: Lua
Description: Lua 5.2 (iOS cross build for The Powder Toy port)
Version: 5.2.4
Libs: -L\${libdir} -llua -lm
Cflags: -I\${includedir}/lua5.2
EOF
	done
fi

# ---------------------------------------------------------------- FFTW3f
fetch "https://www.fftw.org/fftw-3.3.10.tar.gz" fftw
if [ ! -f "$PREFIX/lib/libfftw3f.a" ]; then
	# the fftw.org release tarball ships a generated configure script;
	# autotools is FFTW's battle-tested cross-compilation path
	(
		cd fftw
		./configure --host=arm-apple-darwin --prefix="$PREFIX" \
			--enable-single --enable-neon --disable-fortran \
			--disable-shared --enable-static
		make -j "$JOBS"
		make install
	)
fi

# ---------------------------------------------------------------- libpng
fetch "https://github.com/pnggroup/libpng/archive/refs/tags/v1.6.44.tar.gz" libpng
if [ ! -f "$PREFIX/lib/libpng16.a" ]; then
	cmake -S libpng -B libpng-build \
		-DCMAKE_SYSTEM_NAME=iOS \
		-DCMAKE_OSX_SYSROOT=iphoneos \
		-DCMAKE_OSX_ARCHITECTURES=arm64 \
		-DCMAKE_OSX_DEPLOYMENT_TARGET="$MINVER" \
		-DCMAKE_INSTALL_PREFIX="$PREFIX" \
		-DCMAKE_BUILD_TYPE=Release \
		-DPNG_SHARED=OFF -DPNG_STATIC=ON -DPNG_TESTS=OFF -DPNG_FRAMEWORK=OFF
	cmake --build libpng-build -j "$JOBS"
	cmake --install libpng-build
fi

# ---------------------------------------------------------------- jsoncpp
fetch "https://github.com/open-source-parsers/jsoncpp/archive/refs/tags/1.9.6.tar.gz" jsoncpp
if [ ! -f "$PREFIX/lib/libjsoncpp.a" ]; then
	(
		cd jsoncpp
		python3 amalgamate.py
	)
	$CXX $CXXFLAGS -I jsoncpp/dist -c jsoncpp/dist/jsoncpp.cpp -o jsoncpp.o
	ar rc "$PREFIX/lib/libjsoncpp.a" jsoncpp.o
	ranlib "$PREFIX/lib/libjsoncpp.a"
	mkdir -p "$PREFIX/include/json"
	cp jsoncpp/dist/json/*.h "$PREFIX/include/json/"
	cat > "$PREFIX/lib/pkgconfig/jsoncpp.pc" <<EOF
prefix=$PREFIX
libdir=\${prefix}/lib
includedir=\${prefix}/include

Name: jsoncpp
Description: JsonCpp (iOS cross build for The Powder Toy port)
Version: 1.9.6
Libs: -L\${libdir} -ljsoncpp
Cflags: -I\${includedir}
EOF
fi

echo "== deps installed in $PREFIX:"
find "$PREFIX" -name "*.a" -o -name "*.pc" | sort
