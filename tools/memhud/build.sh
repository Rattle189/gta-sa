#!/bin/sh
# Builds memhud.asi, the memory overlay. Uses clang with lld (pacman -S clang lld llvm, apt install clang lld llvm)
# or, when that is missing, MinGW (pacman -S mingw-w64-gcc, apt install gcc-mingw-w64-i686).
set -e
cd "$(dirname "$0")"
if command -v clang >/dev/null 2>&1 && command -v lld-link >/dev/null 2>&1 && command -v llvm-dlltool >/dev/null 2>&1; then
    mkdir -p build
    llvm-dlltool -m i386 -k -d kernel32.def -l build/kernel32.lib
    llvm-dlltool -m i386 -k -d user32.def -l build/user32.lib
    clang --target=i686-pc-windows-msvc -O2 -Wall -Wextra -ffreestanding -fno-stack-protector -fno-builtin -c memhud.c -o build/memhud.obj
    lld-link /dll /entry:DllMain@12 /nodefaultlib /safeseh:no /out:memhud.asi build/memhud.obj build/kernel32.lib build/user32.lib
elif command -v i686-w64-mingw32-gcc >/dev/null 2>&1; then
    i686-w64-mingw32-gcc -O2 -Wall -Wextra -ffreestanding -fno-stack-protector -fno-builtin -shared -nostdlib -Wl,-e,_DllMain@12 -Wl,--enable-stdcall-fixup \
        -o memhud.asi memhud.c -lkernel32 -luser32
else
    echo "memhud needs clang, lld and llvm (pacman -S clang lld llvm) or MinGW (pacman -S mingw-w64-gcc)" >&2; exit 1
fi
rm -f memhud.lib
echo "built $(pwd)/memhud.asi"
echo "copy memhud.asi (and memhud.ini, if you want to change something) to ~/.local/share/sa-loader/mods/scripts"
