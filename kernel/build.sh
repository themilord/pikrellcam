#!/bin/sh
# Builds the patched bcm2835-codec module (H.264 inline motion vectors) out of
# tree, against the headers of an installed kernel (linux-headers-rpi-v6 on a
# Pi Zero / Pi 1: /lib/modules/<version>/build).
#
# Usage: build.sh [<kernel version>] [<build dir>]
#   <kernel version>  default: uname -r
#   <build dir>       default: ./bld-<kernel version> (next to this script, gitignored)
#
# Sources: vendor/ holds the unchanged driver and the headers it includes, from
# raspberrypi/linux (see vendor/UPSTREAM); the patch is applied to a copy in
# <build dir>. The result is <build dir>/bcm2835-codec/bcm2835-codec.ko.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
KVER=${1:-$(uname -r)}
OUT=${2:-$HERE/bld-$KVER}
KDIR=/lib/modules/$KVER/build

[ -d "$KDIR" ] || { echo "no kernel headers in $KDIR (apt install linux-headers-rpi-v6)" >&2; exit 1; }

rm -rf "$OUT"
mkdir -p "$OUT"
cp -r "$HERE/vendor/." "$OUT/"
rm -f "$OUT/UPSTREAM"
(cd "$OUT" && patch -p0 --quiet < "$HERE/0001-bcm2835-codec-h264-inline-motion-vectors.patch")
cp "$HERE/Kbuild.codec" "$OUT/bcm2835-codec/Kbuild"

make -C "$KDIR" M="$OUT/bcm2835-codec" modules
echo "built $OUT/bcm2835-codec/bcm2835-codec.ko"
