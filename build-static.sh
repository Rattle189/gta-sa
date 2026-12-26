#!/bin/sh
# Build gta_sa so that it depends on as little of the system as possible.
# Meant for Debian, Ubuntu, Mint (apt) and Fedora (dnf), including releases without SDL3.
#
#  - the C++ runtime, libgcc, Vorbis and Ogg are linked into the binary
#  - SDL3 comes from the system when it has it; otherwise this script downloads the
#    pinned SDL3 release from libsdl.org's GitHub, builds it and keeps it next to the
#    program in third_party/sdl3-local (nothing is installed system-wide)
#  - glibc, FreeType, fontconfig, Vulkan and the graphics driver stay shared:
#    DXVK and the driver are loaded at run time and must share the process's C library,
#    and DXVK opens SDL3 as a shared library itself, so SDL3 cannot be linked in
#
# Usage: ./build-static.sh [--install-deps] [--no-bundle-dxvk] [--d3dx FILE] [--no-bundle-d3dx] [--output DIR] [--help]
set -eu

usage() {
    cat <<USAGE
Usage: $0 [options]

Builds ./gta_sa, the one program of this project. It depends on as little of the system as
possible (meant for Debian, Ubuntu, Mint and Fedora, including releases without SDL3).

  --install-deps      install the packages the build needs (asks for your password through sudo);
                      without it the script only prints the command
  --no-bundle-dxvk    leave the DXVK libraries out of gta_sa. It then looks for them in
                      third_party/ beside itself, so that folder must travel with it.
                      By default the three DXVK versions are packed into gta_sa.
  --d3dx FILE         pack this d3dx9_43.dll into gta_sa, for mods that bring their own shaders.
                      It must be Wine's free build (for example
                      /usr/lib/wine/i386-windows/d3dx9_43.dll); Microsoft's file is refused.
                      Wine's d3dcompiler_43.dll and wined3d.dll from the same folder go in
                      with it, for mods that compile their shaders when the game starts.
                      Without this option a d3dx9_43.dll lying in third_party/dx9 is packed in,
                      and with neither gta_sa looks for the file when a mod needs it.
  --no-bundle-d3dx    pack no d3dx9_43.dll, even when third_party/dx9 has one
  -o DIR, --output DIR
                      after a successful build, also put gta_sa into DIR (your game folder, for
                      example). Only the file gta_sa there is replaced, nothing else is touched.
  -h, -H, --help      show this text
USAGE
}
install_deps=0; bundle=1; out=""; d3dx=""
while [ $# -gt 0 ]; do
    case "$1" in
        --install-deps) install_deps=1 ;;
        --no-bundle-dxvk) bundle=0 ;;
        --d3dx) [ $# -ge 2 ] || { echo "$0: $1 needs a file"; echo; usage; exit 2; }; d3dx=$2; shift ;;
        --d3dx=*) d3dx=${1#--d3dx=} ;;
        --no-bundle-d3dx) d3dx=none ;;
        -o|--output) [ $# -ge 2 ] || { echo "$0: $1 needs a folder"; echo; usage; exit 2; }; out=$2; shift ;;
        --output=*) out=${1#--output=} ;;
        -h|-H|--help) usage; exit 0 ;;
        *) echo "$0: unknown option $1"; echo; usage; exit 2 ;;
    esac
    shift
done
if [ -n "$out" ]; then
    [ -d "$out" ] || { echo "$0: the output folder \"$out\" does not exist. Nothing was built."; exit 2; }
    [ -w "$out" ] || { echo "$0: the output folder \"$out\" cannot be written to. Nothing was built."; exit 2; }
    out=$(cd "$out" && pwd)
fi
# Put the finished program into the output folder: a complete copy first, then renamed into place, so a game
# that is running from the old file is not disturbed.
deliver() {
    [ -n "$out" ] || return 0
    [ "$out" = "$PWD" ] && return 0
    cp ./gta_sa "$out/.gta_sa.new.$$" && mv -f "$out/.gta_sa.new.$$" "$out/gta_sa"
    echo "Copied to $out/gta_sa"
    [ "$bundle" = 1 ] || echo "Note: this gta_sa has no DXVK inside and looks for it in a third_party folder beside itself. In $out it will not find it: start it with SA_DXVK_LIB=$PWD/third_party/dxvk-native-3.1.1/usr/lib/libdxvk_d3d9.so, or build without --no-bundle-dxvk."
}
if [ -n "$d3dx" ] && [ "$d3dx" != none ]; then
    [ -r "$d3dx" ] || { echo "$0: cannot read \"$d3dx\". Nothing was built."; exit 2; }
    d3dx=$(cd "$(dirname "$d3dx")" && pwd)/$(basename "$d3dx")
fi
cd "$(dirname "$0")"
[ -n "$d3dx" ] || { [ -r third_party/dx9/d3dx9_43.dll ] && d3dx=third_party/dx9/d3dx9_43.dll || d3dx=none; }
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
    if [ "$install_deps" = 1 ]; then echo "+ $install$missing"; $install $missing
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
make -j"$(nproc)" BUNDLE=$bundle D3DX="$d3dx" LDFLAGS="$LDFLAGS" LIBS="$LIBS"
echo
if [ "$bundle" = 1 ]; then echo "Built ./gta_sa: one file with the loader and the DXVK libraries inside. Copy it anywhere."
else echo "Built ./gta_sa without DXVK inside: it loads DXVK from the third_party folder beside it, so keep the two together."; fi
echo "Shared libraries it still needs from the system:"
ldd ./gta_sa | awk '{print "  " $1}' | grep -v "linux-vdso\|ld-linux"
[ "$sdl" = local ] && echo "This system had no SDL3, so third_party/sdl3-local must travel with it, in the same place beside it."
echo "Run it with: ./gta_sa /path/to/the/game/folder"
[ "$bundle" = 1 ] && echo "(./gta_sa --licenses shows the packed libraries' licences)"
if [ "$d3dx" != none ]; then echo "Packed in as well: Wine's d3dx9_43.dll from $d3dx, for mods with their own shaders."
else echo "No d3dx9_43.dll packed in: gta_sa looks for one when a mod needs it (beside the mod, SA_D3DX_LIB, Wine's folders). See --help for --d3dx."; fi
deliver
[ -n "$out" ] && [ "$sdl" = local ] && echo "Note: this gta_sa uses the SDL3 built into $PWD/third_party/sdl3-local and will not start from $out without it: copy that folder to $out/third_party/sdl3-local as well."
exit 0
