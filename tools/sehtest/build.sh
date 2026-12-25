#!/bin/sh
# Builds sehtest.asi, a tiny plugin that raises, catches, unwinds and resumes Windows exceptions
# and reports through OutputDebugString ("SEHTEST ... pass"). Needs clang, lld-link, llvm-dlltool.
set -e
cd "$(dirname "$0")"
llvm-dlltool -m i386 -k -d kernel32.def -l kernel32.lib
clang --target=i686-pc-windows-msvc -O1 -ffreestanding -fno-stack-protector -fno-builtin -c sehtest.c -o sehtest.obj
lld-link /dll /entry:DllMain@12 /nodefaultlib /safeseh:no /out:sehtest.asi sehtest.obj kernel32.lib
echo "built $(pwd)/sehtest.asi; copy it into the mods folder for one run, then remove it"
