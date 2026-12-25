#!/bin/sh
# Unpack the DXVK archives in third_party/ when their files or symlinks are missing (a new copy of
# the source, or a copy that lost its symlinks). The archives themselves come from tools/fetch-dxvk.sh.
set -eu
root="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$root/third_party"
cd "$root/third_party"
for v in 3.1.1 2.7.1 2.6.2; do
    [ -f "dxvk-native-$v.tar.gz" ] || continue
    if [ ! -e "dxvk-native-$v/usr/lib/libdxvk_d3d9.so" ] || [ ! -e "dxvk-native-$v/usr/include/dxvk/d3d9.h" ]; then
        echo "unpacking DXVK $v"
        mkdir -p "dxvk-native-$v"
        tar xzf "dxvk-native-$v.tar.gz" -C "dxvk-native-$v"
    fi
done
for v in 3.1.1 2.7.1 2.6.2; do
    [ -e "dxvk-native-$v/usr/lib/libdxvk_d3d9.so" ] && continue
    echo "DXVK $v is not in third_party/ yet. Run this once (it downloads about 42 MB from DXVK's releases on GitHub):"
    echo "  ./tools/fetch-dxvk.sh"
    exit 1
done
