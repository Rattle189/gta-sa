#!/bin/sh
# Build sa-loader against the system's own shared libraries.
# Meant for rolling distributions (Arch, CachyOS, Manjaro ...) that ship SDL3.
# Usage: ./build-dynamic.sh [--install-deps]
set -eu
cd "$(dirname "$0")"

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
    if [ "${1:-}" = "--install-deps" ]; then echo "+ $cmd"; $cmd
    else echo "Install them with:"; echo "  $cmd"; echo "or run: $0 --install-deps"; exit 1; fi
fi

./tools/unpack-dxvk.sh
make clean
make -j"$(nproc)"
echo
echo "Built ./gta_sa: one file with the loader and the DXVK libraries inside (other libraries come from the system)."
echo "Run it with: ./gta_sa /path/to/the/game/folder   (./gta_sa --licenses shows the packed libraries' licences)"
