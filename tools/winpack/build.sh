#!/bin/sh
# Builds safixes.asi, the Windows plugin with the loader's fixes, and runs its stand-in test. Uses clang with lld
# (pacman -S clang lld llvm, apt install clang lld llvm) or, when that is missing, MinGW (pacman -S mingw-w64-gcc,
# apt install gcc-mingw-w64-i686).
set -e
cd "$(dirname "$0")"
mkdir -p build
if command -v clang >/dev/null 2>&1 && command -v lld-link >/dev/null 2>&1 && command -v llvm-dlltool >/dev/null 2>&1; then
    llvm-dlltool -m i386 -k -d kernel32.def -l build/kernel32.lib
    clang --target=i686-pc-windows-msvc -O2 -Wall -Wextra -ffreestanding -fno-stack-protector -fno-builtin -c safixes.c -o build/safixes.obj
    lld-link /dll /entry:DllMain@12 /nodefaultlib /safeseh:no /out:safixes.asi build/safixes.obj build/kernel32.lib
elif command -v i686-w64-mingw32-gcc >/dev/null 2>&1; then
    i686-w64-mingw32-gcc -O2 -Wall -Wextra -ffreestanding -fno-stack-protector -fno-builtin -shared -nostdlib -Wl,-e,_DllMain@12 -Wl,--enable-stdcall-fixup \
        -o safixes.asi safixes.c -lkernel32
else
    echo "safixes needs clang, lld and llvm (pacman -S clang lld llvm) or MinGW (pacman -S mingw-w64-gcc)" >&2; exit 1
fi
rm -f safixes.lib
echo "built $(pwd)/safixes.asi"
if cc -O1 -w -o build/selftest selftest.c 2>/dev/null; then build/selftest | tail -n 1
else echo "stand-in test skipped: no C compiler for this machine"; fi
