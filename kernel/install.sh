#!/bin/sh
# Installs the patched bcm2835-codec module on the Pi (run as root).
#
# Usage: install.sh            build with DKMS and install, so that a kernel
#                              update from apt rebuilds it (needs dkms and
#                              the headers of the kernel flavour, e.g.
#                              linux-headers-rpi-v6 on a Pi Zero / 1)
#        install.sh --remove   remove it again (the in-tree module is used)
#        install.sh --kernel VERSION
#                              build and install for that kernel only, without
#                              loading it (SD card image builds in a chroot,
#                              tools/sdcard)
#
# The module goes to /lib/modules/<version>/updates/dkms/, which depmod prefers
# to the in-tree kernel/drivers/staging/.../bcm2835-codec.ko. Afterwards the
# module is reloaded and the new control is looked for on /dev/video11.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
NAME=bcm2835-codec-mv
VERSION=$(sed -n 's/^PACKAGE_VERSION="\(.*\)"/\1/p' "$HERE/dkms.conf")
SRC=/usr/src/$NAME-$VERSION

[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }

KERNEL=
if [ "$1" = "--kernel" ]; then
	[ -n "$2" ] || { echo "--kernel needs a version" >&2; exit 1; }
	KERNEL=$2
fi

reload() {
	# Nothing may hold /dev/video10..12 (the encoder, decoder, ISP nodes)
	# while the module is swapped; stop pikrellcam / rpicam-* first.
	modprobe -r bcm2835-codec 2>/dev/null || true
	modprobe bcm2835-codec
}

if [ "$1" = "--remove" ]; then
	dkms remove "$NAME/$VERSION" --all 2>/dev/null || true
	rm -rf "$SRC"
	depmod -a
	reload
	echo "removed $NAME; in-tree bcm2835-codec loaded"
	exit 0
fi

command -v dkms >/dev/null || { echo "apt install dkms linux-headers-$(uname -r | sed 's/.*+rpt-//')" >&2; exit 1; }

# DKMS source tree: the vendored driver with the patch applied (a fixed copy,
# so that dkms needs no patch step).
dkms remove "$NAME/$VERSION" --all 2>/dev/null || true
rm -rf "$SRC"
mkdir -p "$SRC"
cp -r "$HERE/vendor/." "$SRC/"
rm -f "$SRC/UPSTREAM"
(cd "$SRC" && for p in "$HERE"/0*.patch; do patch -p0 --quiet < "$p" || exit 1; done)
cp "$HERE/Kbuild.codec" "$SRC/bcm2835-codec/Kbuild"
cp "$HERE/dkms.conf" "$SRC/"

dkms add "$NAME/$VERSION"
if [ -n "$KERNEL" ]; then
	dkms build "$NAME/$VERSION" -k "$KERNEL"
	dkms install "$NAME/$VERSION" -k "$KERNEL" --force
	depmod -a "$KERNEL"
	modinfo -k "$KERNEL" -n bcm2835-codec
	echo "installed $NAME $VERSION for $KERNEL (not loaded)"
	exit 0
fi
dkms build "$NAME/$VERSION"
dkms install "$NAME/$VERSION" --force
depmod -a
reload

modinfo -n bcm2835-codec
if command -v v4l2-ctl >/dev/null; then
	# the reloaded module registers its devices a moment later
	t=0
	# v4l2-ctl -l prints the name as h264_inline_motion_vectors; the check
	# for "inline motion vectors" never matched and said "control not found"
	# after every successful install (Pi Zero W, 2026-11-30)
	until v4l2-ctl -d /dev/video11 -l 2>/dev/null | grep -i -E 'inline.motion.vectors'; do
		t=$((t + 1))
		[ $t -le 10 ] || { echo "control not found on /dev/video11" >&2; exit 1; }
		sleep 1
	done
fi
echo "installed $NAME $VERSION"
