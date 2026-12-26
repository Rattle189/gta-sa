#!/bin/sh
# Build gta_sa against the system's own shared libraries.
# Meant for rolling distributions (Arch, CachyOS, Manjaro ...) that ship SDL3.
# Usage: ./build-dynamic.sh [--install-deps] [--no-bundle-dxvk] [--d3dx FILE] [--no-bundle-d3dx] [--output DIR] [--help]
set -eu

usage() {
    cat <<USAGE
Usage: $0 [options]

Builds ./gta_sa, the one program of this project. It is linked against this system's own shared
libraries (meant for Arch-like systems that ship SDL3).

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

need="sdl3 vorbisfile freetype2 fontconfig"
missing=""
for p in $need; do pkg-config --exists "$p" 2>/dev/null || missing="$missing $p"; done
for t in gcc g++ make pkg-config python3; do command -v "$t" >/dev/null 2>&1 || missing="$missing $t"; done

if [ -n "$missing" ]; then
    echo "Missing:$missing"
    if command -v pacman >/dev/null 2>&1; then
        cmd="sudo pacman -S --needed base-devel python sdl3 libvorbis freetype2 fontconfig"
    elif command -v apt-get >/dev/null 2>&1; then
        cmd="sudo apt-get install build-essential pkg-config python3 libsdl3-dev libvorbis-dev libfreetype-dev libfontconfig-dev"
    elif command -v dnf >/dev/null 2>&1; then
        cmd="sudo dnf install gcc gcc-c++ make pkgconf-pkg-config python3 SDL3-devel libvorbis-devel freetype-devel fontconfig-devel"
    else
        echo "Install them with your package manager, then run this script again."; exit 1
    fi
    if [ "$install_deps" = 1 ]; then echo "+ $cmd"; $cmd
    else echo "Install them with:"; echo "  $cmd"; echo "or run: $0 --install-deps"; exit 1; fi
fi

./tools/unpack-dxvk.sh
make clean
make -j"$(nproc)" BUNDLE=$bundle D3DX="$d3dx"
echo
if [ "$bundle" = 1 ]; then
    echo "Built ./gta_sa: one file with the loader and the DXVK libraries inside (other libraries come from the system)."
    echo "Run it with: ./gta_sa /path/to/the/game/folder   (./gta_sa --licenses shows the packed libraries' licences)"
else
    echo "Built ./gta_sa without DXVK inside: it loads DXVK from the third_party folder beside it, so keep the two together."
    echo "Run it with: ./gta_sa /path/to/the/game/folder"
fi
if [ "$d3dx" != none ]; then echo "Packed in as well: Wine's d3dx9_43.dll from $d3dx, for mods with their own shaders."
else echo "No d3dx9_43.dll packed in: gta_sa looks for one when a mod needs it (beside the mod, SA_D3DX_LIB, Wine's folders). See --help for --d3dx."; fi
deliver
