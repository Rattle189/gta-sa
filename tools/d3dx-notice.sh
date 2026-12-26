#!/bin/sh
# Writes the notice that goes into gta_sa beside a packed d3dx9_43.dll, after checking that the file is
# Wine's free build (LGPL) and not Microsoft's, which may not be passed on.
# Usage: tools/d3dx-notice.sh FILE > notice
set -eu
f=$1
[ -r "$f" ] || { echo "d3dx: cannot read $f" >&2; exit 1; }
if ! head -c 128 "$f" | grep -aq "Wine builtin DLL"; then
    echo "d3dx: $f is not a library built by Wine, so it is not packed into gta_sa." >&2
    echo "      (Microsoft's own d3dx9 file may not be redistributed. For your own use, lay it beside the mod instead.)" >&2
    exit 1
fi
lic=""
for c in "$(dirname "$f")/COPYING.LIB" /usr/share/licenses/spdx/LGPL-2.1-or-later.txt /usr/share/licenses/spdx/LGPL-2.1-only.txt \
         /usr/share/licenses/common/LGPL2.1/license.txt /usr/share/common-licenses/LGPL-2.1 /usr/share/licenses/wine/COPYING.LIB; do
    [ -r "$c" ] && { lic=$c; break; }
done
[ -n "$lic" ] || { echo "d3dx: no text of the GNU Lesser General Public License 2.1 found on this system. Put Wine's COPYING.LIB beside $f." >&2; exit 1; }
ver="not recorded"
for sys in /usr/lib/wine/i386-windows/d3dx9_43.dll /usr/lib/i386-linux-gnu/wine/i386-windows/d3dx9_43.dll; do
    if [ -r "$sys" ] && cmp -s "$sys" "$f" && command -v wine >/dev/null 2>&1; then ver=$(wine --version 2>/dev/null || echo "not recorded"); fi
done
[ -r "$(dirname "$f")/VERSION" ] && ver=$(head -n 1 "$(dirname "$f")/VERSION")
cat <<NOTE

==== Wine's d3dx9_43.dll, https://www.winehq.org ====

 This program contains an unmodified copy of d3dx9_43.dll as built by the Wine project
 (version: $ver; sha256 $(sha256sum "$f" | cut -d' ' -f1)).
 Copyright (c) the Wine project authors. It is free software under the GNU Lesser General Public
 License, version 2.1 or later, whose text follows. Its source code is Wine's, in dlls/d3dx9_36 of
 https://gitlab.winehq.org/wine/wine at the tag of that version.
 The copy is a separate library loaded at run time and can be replaced: a d3dx9_43.dll beside the mod
 or the game, or one named in SA_D3DX_LIB, is used instead of the packed one.

NOTE
cat "$lic"
