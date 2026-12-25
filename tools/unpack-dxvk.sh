#!/bin/sh
# Unpack the bundled DXVK archives again when their files or symlinks went missing in a copy.
set -eu
cd "$(dirname "$0")/../third_party"
for v in 3.1.1 2.7.1 2.6.2; do
    [ -f "dxvk-native-$v.tar.gz" ] || continue
    if [ ! -e "dxvk-native-$v/usr/lib/libdxvk_d3d9.so" ] || [ ! -e "dxvk-native-$v/usr/include/dxvk/d3d9.h" ]; then
        echo "unpacking DXVK $v"
        mkdir -p "dxvk-native-$v"
        tar xzf "dxvk-native-$v.tar.gz" -C "dxvk-native-$v"
    fi
done
[ -e dxvk-native-3.1.1/usr/include/dxvk/d3d9.h ] || { echo "third_party/dxvk-native-3.1.1 is missing and so is its archive"; exit 1; }
