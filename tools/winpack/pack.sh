#!/bin/sh
# Puts the Windows pack together in build/gta_sa-windows-pack and zips it: safixes.asi with its settings, the
# large-address script, the memory overlay from ../memhud, and the 32-bit d3d9.dll of three DXVK releases, downloaded
# from DXVK's own release page and checked against the sums below. None of that is kept in this repository.
#   ./pack.sh            build everything and make build/gta_sa-windows-pack.zip
#   ./pack.sh --no-dxvk  leave DXVK out (no download)
set -eu
cd "$(dirname "$0")"
dxvk=1; [ "${1:-}" = "--no-dxvk" ] && dxvk=0
./build.sh
sh ../memhud/build.sh >/dev/null
out=build/gta_sa-windows-pack
rm -rf "$out" "$out.zip"
mkdir -p "$out/1-fixes" "$out/2-four-gigabytes" "$out/extras-memory-overlay"
crlf() { sed 's/\r$//; s/$/\r/' "$1" > "$2"; }             # Windows line ends, for Notepad and for cmd
crlf README.txt "$out/README.txt"
cp safixes.asi "$out/1-fixes/"; crlf safixes.ini "$out/1-fixes/safixes.ini"
crlf set-laa.bat "$out/2-four-gigabytes/set-laa.bat"; crlf set-laa.ps1 "$out/2-four-gigabytes/set-laa.ps1"
cp ../memhud/memhud.asi "$out/extras-memory-overlay/"; crlf ../memhud/memhud.ini "$out/extras-memory-overlay/memhud.ini"
if [ $dxvk = 1 ]; then
    mkdir -p build/dl
    fetch() {   # version sha256 folder
        f="build/dl/dxvk-$1.tar.gz"
        [ -f "$f" ] || curl -fL -o "$f" "https://github.com/doitsujin/dxvk/releases/download/v$1/dxvk-$1.tar.gz"
        echo "$2  $f" | sha256sum -c - >/dev/null || { echo "$f does not match its checksum; delete it and run this again" >&2; exit 1; }
        mkdir -p "$out/3-dxvk/$3"
        tar xzf "$f" -O "dxvk-$1/x32/d3d9.dll" > "$out/3-dxvk/$3/d3d9.dll"
    }
    fetch 2.7.1 d85ce7c79f57ecd765aaa1b9e7007cb875e6fde9f6d331df799bce73d513ce87 "dxvk-2.7.1 (try this first)"
    fetch 3.1.1 40565b4a724aadc4433fa4e010b4b23916d9b1f1baeee64e17186db94f54e608 "dxvk-3.1.1 (newest graphics cards and drivers)"
    fetch 2.6.2 17761876556afd55736cb895d184f5a1c55d43350f1b1e3b129f8d28706d7992 "dxvk-2.6.2 (older Intel graphics)"
    [ -f build/dl/LICENSE-DXVK ] || curl -fL -o build/dl/LICENSE-DXVK https://raw.githubusercontent.com/doitsujin/dxvk/v2.7.1/LICENSE
    { echo "The d3d9.dll files in this folder are unmodified 32-bit builds from DXVK's releases 2.7.1, 3.1.1 and 2.6.2,"
      echo "https://github.com/doitsujin/dxvk/releases. Their licence:"; echo; cat build/dl/LICENSE-DXVK; } | sed 's/\r$//; s/$/\r/' > "$out/3-dxvk/LICENSE-DXVK.txt"
fi
(cd build && python3 -c "import shutil; shutil.make_archive('gta_sa-windows-pack', 'zip', '.', 'gta_sa-windows-pack')")
echo "packed $(pwd)/$out.zip"
