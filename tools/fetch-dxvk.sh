#!/bin/sh
# Download the pinned DXVK native releases into third_party/ and unpack them. They are not kept in
# this repository; the build needs the headers of 3.1.1 and the program loads the libraries at run time.
set -eu
cd "$(dirname "$0")/../third_party" 2>/dev/null || { mkdir -p "$(dirname "$0")/../third_party"; cd "$(dirname "$0")/../third_party"; }
fetch() {   # version sha256
    f="dxvk-native-$1.tar.gz"
    [ -f "$f" ] || curl -fL -o "$f" "https://github.com/doitsujin/dxvk/releases/download/v$1/dxvk-native-$1-steamrt-sniper.tar.gz"
    echo "$2  $f" | sha256sum -c - || { echo "$f does not match its checksum; delete it and run this again"; exit 1; }
}
fetch 3.1.1 506fa1ea5bb6ce9a89e11436f7ab5191bc0196e8a577e0cf0b16a45bbc9991b7
fetch 2.7.1 bf0ebbc4bcdee52811b084abbedba51ccaaa304810ec633b76554e91957d2e20
fetch 2.6.2 6bdb955ff3c272f8a7da06a6ae89a636d03c65564e23eba47689009ee1064a50
exec sh ../tools/unpack-dxvk.sh
