#!/bin/sh
# Build sa-loader so that it depends on as little of the system as possible.
# Meant for Debian, Ubuntu, Mint (apt) and Fedora (dnf), including releases without SDL3.
#
#  - the C++ runtime, libgcc, Vorbis and Ogg are linked into the binary
#  - SDL3 comes from the system when it has it; otherwise this script downloads the
#    pinned SDL3 release from libsdl.org's GitHub, builds it and keeps it next to the
#    loader in third_party/sdl3-local (nothing is installed system-wide)
#  - glibc, FreeType, fontconfig, Vulkan and the graphics driver stay shared:
#    DXVK and the driver are loaded at run time and must share the process's C library,
#    and DXVK opens SDL3 as a shared library itself, so SDL3 cannot be linked in
#
# Usage: ./build-static.sh [--install-deps]
set -eu
cd "$(dirname "$0")"
SDL_VERSION=3.4.22
SDL_URL="https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VERSION/SDL3-$SDL_VERSION.tar.gz"
LOCAL="$PWD/third_party/sdl3-local"

if command -v apt-get >/dev/null 2>&1; then
    pm=apt
    base="build-essential pkg-config python3 libvorbis-dev libogg-dev libfreetype-dev libfontconfig-dev"
    sdlpkg="libsdl3-dev"
    sdlbuild="cmake curl ca-certificates libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxfixes-dev libxss-dev libxkbcommon-dev libwayland-dev wayland-protocols libegl-dev libgl-dev libdrm-dev libgbm-dev libasound2-dev libpulse-dev libpipewire-0.3-dev libdbus-1-dev libudev-dev libdecor-0-dev"
    have() { dpkg -s "$1" >/dev/null 2>&1; }
    avail() { apt-cache show "$1" >/dev/null 2>&1; }
    install="sudo apt-get install -y"
elif command -v dnf >/dev/null 2>&1; then
    pm=dnf
    base="gcc gcc-c++ make pkgconf-pkg-config python3 libvorbis-devel libogg-devel freetype-devel fontconfig-devel libstdc++-static"
    sdlpkg="SDL3-devel"
    sdlbuild="cmake curl libX11-devel libXext-devel libXrandr-devel libXcursor-devel libXi-devel libXfixes-devel libXScrnSaver-devel libxkbcommon-devel wayland-devel wayland-protocols-devel mesa-libEGL-devel mesa-libGL-devel libdrm-devel mesa-libgbm-devel alsa-lib-devel pulseaudio-libs-devel pipewire-devel dbus-devel systemd-devel libdecor-devel"
    have() { rpm -q "$1" >/dev/null 2>&1; }
    avail() { dnf -q info "$1" >/dev/null 2>&1; }
    install="sudo dnf install -y"
else
    echo "Neither apt nor dnf found. On Arch-like systems use ./build-dynamic.sh."; exit 1
fi

# SDL3: the system's, a copy this script built earlier, or a new local build.
sdl=system
if ! pkg-config --exists sdl3 2>/dev/null; then
    if [ -e "$LOCAL/lib/pkgconfig/sdl3.pc" ]; then sdl=local
    elif avail "$sdlpkg"; then base="$base $sdlpkg"
    else sdl=build; base="$base $sdlbuild"; fi
fi

missing=""
for p in $base; do have "$p" || missing="$missing $p"; done
if [ -n "$missing" ]; then
    echo "Missing packages:$missing"
    if [ "${1:-}" = "--install-deps" ]; then echo "+ $install$missing"; $install $missing
    else echo "Install them with:"; echo "  $install$missing"; echo "or run: $0 --install-deps"; exit 1; fi
fi

if [ "$sdl" = build ]; then
    echo "This system has no SDL3 package. Building SDL $SDL_VERSION into third_party/sdl3-local."
    work="$PWD/third_party/sdl3-build"
    rm -rf "$work"; mkdir -p "$work"
    curl -fL --retry 3 -o "$work/sdl3.tar.gz" "$SDL_URL"
    tar xzf "$work/sdl3.tar.gz" -C "$work"
    cmake -S "$work/SDL3-$SDL_VERSION" -B "$work/build" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$LOCAL" \
          -DCMAKE_INSTALL_LIBDIR=lib -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF
    cmake --build "$work/build" -j"$(nproc)"
    cmake --install "$work/build"
    rm -rf "$work"
    sdl=local
fi

LDFLAGS="-static-libstdc++ -static-libgcc"
if [ "$sdl" = local ]; then
    export PKG_CONFIG_PATH="$LOCAL/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
    # the binary finds its own SDL3 relative to where it lies
    LDFLAGS="$LDFLAGS -L$LOCAL/lib '-Wl,-rpath,\$\$ORIGIN/third_party/sdl3-local/lib'"
fi
LIBS="-lSDL3 -Wl,-Bstatic -lvorbisfile -lvorbis -logg -Wl,-Bdynamic $(pkg-config --libs freetype2 fontconfig)"

./tools/unpack-dxvk.sh
make clean
make -j"$(nproc)" LDFLAGS="$LDFLAGS" LIBS="$LIBS"
echo
echo "Built ./gta_sa: one file with the loader and the DXVK libraries inside. Copy it anywhere."
echo "Shared libraries it still needs from the system:"
ldd ./gta_sa | awk '{print "  " $1}' | grep -v "linux-vdso\|ld-linux"
[ "$sdl" = local ] && echo "This system had no SDL3, so third_party/sdl3-local must travel with it, in the same place beside it."
echo "Run it with: ./gta_sa /path/to/the/game/folder   (./gta_sa --licenses shows the packed libraries' licences)"
