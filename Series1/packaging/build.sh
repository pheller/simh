#!/bin/sh
# Build a Series/1 simulator that needs no SDL2 installation, and pack it for download.
#
#   Series1/packaging/build.sh linux|macos|windows [version]
#
# Run it from the top directory.  SDL2 is compiled from source and linked in.  "windows"
# cross-compiles with MinGW-w64 on Linux.  "macos" makes one program for Apple silicon
# and Intel.  The package goes to BIN/release, the work files to BIN/release-work.

set -eu

SDL=SDL2-2.32.10
SDL_SHA256=5f5993c530f084535c65a6879e9b26ad441169b3e25d789d83287040a9ca5165
SDL_URL=https://github.com/libsdl-org/SDL/releases/download/release-${SDL#SDL2-}/$SDL.tar.gz

system=${1:?usage: build.sh linux|macos|windows [version]}
version=${2:-$(git rev-parse --short=8 HEAD)}
top=$(pwd)
work=$top/BIN/release-work
out=$top/BIN/release
[ -f Series1/series1_cpu.c ] || { echo "run this from the top directory" >&2; exit 1; }

sha256() { if command -v sha256sum >/dev/null; then sha256sum "$@"; else shasum -a 256 "$@"; fi; }

exe=
sdl_opts=
cflags="-O2 -DNDEBUG=1"
libs=
case $system in
linux)
    cc=${CC:-gcc}
    arch=$(uname -m)
    # SDL loads the display and sound libraries when it runs.  Without these headers it
    # would be built with no support for them, and nobody would notice.
    sdl_opts="-DSDL_X11=ON -DSDL_WAYLAND=ON -DSDL_LIBSAMPLERATE=OFF"
    cflags="$cflags -D_GNU_SOURCE -DHAVE_SEMAPHORE -DHAVE_SYS_IOCTL -DHAVE_LINUX_CDROM
        -DSIM_HAVE_DLOPEN=so -DHAVE_UTIME -DHAVE_GLOB -DHAVE_SHM_OPEN"
    libs="-lm -lrt -lpthread -ldl"
    ;;
macos)
    cc=${CC:-clang}
    arch=universal
    export MACOSX_DEPLOYMENT_TARGET=11.0
    sdl_opts="-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64 -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0"
    # SDL_MAIN_AVAILABLE keeps the windows on the main thread, as macOS requires
    cflags="$cflags -arch arm64 -arch x86_64 -DSDL_MAIN_AVAILABLE
        -DHAVE_SYS_IOCTL -DSIM_HAVE_DLOPEN=dylib
        -DHAVE_UTIME -DHAVE_GLOB -DHAVE_SHM_OPEN"
    libs="-lm -lpthread"
    ;;
windows)
    cc=${CC:-x86_64-w64-mingw32-gcc}
    arch=x86_64
    exe=.exe
    sdl_opts="-DCMAKE_SYSTEM_NAME=Windows -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc
        -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++ -DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres"
    libs="-static -lm -lpthread -lwsock32 -lws2_32 -lwinmm"
    ;;
*)
    echo "unknown system: $system" >&2; exit 1
    ;;
esac

# SDL2, as a static library

mkdir -p "$work" "$out"
prefix=$work/sdl-$system-$arch
if [ ! -x "$prefix/bin/sdl2-config" ]; then
    curl -fsSL --retry 3 -o "$work/$SDL.tar.gz" "$SDL_URL"
    got=$(sha256 "$work/$SDL.tar.gz" | cut -d' ' -f1)
    [ "$got" = "$SDL_SHA256" ] || { echo "$SDL.tar.gz has the wrong checksum: $got" >&2; exit 1; }
    tar xzf "$work/$SDL.tar.gz" -C "$work"
    # shellcheck disable=SC2086
    cmake -S "$work/$SDL" -B "$work/build-$system-$arch" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_FLAGS="-ffile-prefix-map=$work/=" \
        -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib \
        -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST=OFF $sdl_opts
    cmake --build "$work/build-$system-$arch" --parallel 4
    cmake --install "$work/build-$system-$arch"
    cp "$work/$SDL/LICENSE.txt" "$prefix/"
fi
if [ "$system" = linux ]; then
    for driver in X11 WAYLAND; do
        grep -q "^#define SDL_VIDEO_DRIVER_$driver 1" "$prefix/include/SDL2/SDL_config.h" ||
            { echo "SDL was built without $driver, are its headers installed?" >&2; exit 1; }
    done
fi
sdl_cflags=$("$prefix/bin/sdl2-config" --cflags)
sdl_libs=$("$prefix/bin/sdl2-config" --static-libs)
if [ "$system" = windows ]; then            # a console program with its own main
    sdl_cflags=$(echo "$sdl_cflags" | sed 's/-Dmain=SDL_main//')
    sdl_libs=$(echo "$sdl_libs" | sed 's/-lmingw32//; s/-lSDL2main//; s/-mwindows//')
fi

# The simulator, from the same list of files as the makefile

name=series1-$version-$system-$arch
rm -rf "${work:?}/$name"
mkdir "$work/$name"
commit=$(git rev-parse HEAD)
when=$(git log -1 --format=%cI | sed 's/\(..\):\(..\)$/\1\2/; s/Z$/+0000/')
# shellcheck disable=SC2046,SC2086
$cc -std=gnu99 -U__STRICT_ANSI__ $cflags \
    -DSIM_GIT_COMMIT_ID="$commit" -DSIM_GIT_COMMIT_TIME="$when" -DSIM_BUILD_TOOL=release \
    -I . -I Series1 -DUSE_SIM_VIDEO -DHAVE_LIBSDL $sdl_cflags \
    Series1/*.c scp.c sim_console.c sim_fio.c sim_timer.c sim_sock.c sim_tmxr.c \
    sim_ether.c sim_tape.c sim_disk.c sim_serial.c sim_video.c sim_imd.c sim_card.c \
    -o "$work/$name/series1$exe" $sdl_libs $libs

# Test it where it can run

prog=$work/$name/series1$exe
check()                                     # command words before the program, if any
{
"$@" "$prog" RegisterSanityCheck "$top/Series1/tests/series1_test.ini" </dev/null
panel=$("$@" "$prog" "$top/Series1/packaging/panel.ini" </dev/null) || { echo "$panel"; exit 1; }
echo "$panel"
echo "$panel" | grep -q "SDL Video Driver: $driver" ||
    { echo "The panel was not opened with SDL's $driver driver" >&2; exit 1; }
}
case $system in
linux)
    driver=dummy
    export SDL_VIDEODRIVER=dummy            # a build machine has no display
    check env
    if ldd "$prog" | grep -i sdl; then echo "SDL is not linked in" >&2; exit 1; fi
    ;;
macos)
    driver=cocoa
    check arch -arm64
    if arch -x86_64 /usr/bin/true 2>/dev/null; then
        check arch -x86_64
    else
        echo "WARNING: the Intel half was not tested, this Mac cannot run it"
    fi
    if otool -L "$prog" | grep -v ':$' | grep -v '^[[:space:]]*/usr/lib/\|^[[:space:]]*/System/'; then
        echo "a library that is not part of macOS is needed" >&2; exit 1
    fi
    ;;
windows)
    echo "Not tested here: run the suite on Windows"
    ;;
esac

# The package

cp LICENSE.txt "$work/$name/LICENSE.txt"
cp "$prefix/LICENSE.txt" "$work/$name/LICENSE-SDL2.txt"
cp Series1/README.md "$work/$name/README.md"
cp "Series1/packaging/README-$system.txt" "$work/$name/README-FIRST.txt"
cd "$work"
if [ "$system" = linux ]; then
    package=$name.tar.gz
    tar czf "$out/$package" "$name"
else
    package=$name.zip
    rm -f "$out/$package"
    zip -qr "$out/$package" "$name"
fi
cd "$out"
sha256 "$package" > "$package.sha256"
cat "$package.sha256"
