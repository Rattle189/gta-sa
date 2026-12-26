#!/bin/sh
# Writes the notice that goes into gta_sa beside the packed d3dx9_43.dll (and d3dcompiler_43.dll, wined3d.dll),
# after checking that each file is Wine's free build (LGPL) and not Microsoft's, which may not be passed on.
# Usage: tools/d3dx-notice.sh FILE... > notice
set -eu
f=$1
for x in "$@"; do
    [ -r "$x" ] || { echo "d3dx: cannot read $x" >&2; exit 1; }
    if ! head -c 128 "$x" | grep -aq "Wine builtin DLL"; then
        echo "d3dx: $x is not a library built by Wine, so it is not packed into gta_sa." >&2
        echo "      (Microsoft's own file may not be redistributed. For your own use, lay it beside the mod instead.)" >&2
        exit 1
    fi
done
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

==== Libraries of the Wine project, https://www.winehq.org ====

 This program contains unmodified copies of these libraries as built by the Wine project
 (version: $ver):
NOTE
for x in "$@"; do echo "   $(basename "$x")  sha256 $(sha256sum "$x" | cut -d' ' -f1)"; done
cat <<NOTE
 Copyright (c) the Wine project authors; wined3d.dll includes vkd3d, also of the Wine project. They
 are free software under the GNU Lesser General Public License, version 2.1 or later, whose text
 follows. Their source code is Wine's (dlls/d3dx9_36, dlls/d3dcompiler_43, dlls/wined3d, libs/vkd3d)
 at https://gitlab.winehq.org/wine/wine, at the tag of that version.
 The copies are separate libraries loaded at run time and can be replaced: a file of the same name
 beside the mod or the game (for d3dx9 also one named in SA_D3DX_LIB) is used instead of the packed one.

NOTE
cat "$lic"
