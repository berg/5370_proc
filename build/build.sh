#!/bin/sh
# Build hp5370d in a container (Docker or Podman): no cross compiler or other tools needed on the host.
#
#   build/build.sh deb                          -> out/hp5370d_<ver>-1_armhf.deb
#   build/build.sh image [--flasher] [BASE]     -> out/<base>-hp5370-<ver>.img.xz, ready to flash to a micro-SD card
#        BASE = an official BeagleBoard.org AM335x Debian .img.xz file or URL (default: DEFAULT_IMAGE below)
#        --flasher: the SD card copies itself onto the eMMC on first boot
#   build/build.sh check                        -> builds natively in the container and runs "make emu-check"
#   build/build.sh shell                        -> interactive shell in the build container
set -e
cd "$(dirname "$0")/.."
REPO=$(pwd)

# BeagleBoard.org Debian 13, kernel 6.18 (the dated builds get removed over time; pass a newer one if so,
# from https://www.beagleboard.org/distros or https://rcn-ee.net/rootfs/)
DEFAULT_IMAGE=https://rcn-ee.net/rootfs/debian-armhf-13-base-v6.18/2026-11-25/am335x-debian-13.8-base-v6.18-armhf-2026-11-25-4gb.img.xz

if command -v docker >/dev/null 2>&1; then
	ENGINE=docker; USEROPT="--user $(id -u):$(id -g)"
elif command -v podman >/dev/null 2>&1; then
	ENGINE=podman; USEROPT="--userns=keep-id"
else
	echo "needs docker or podman" >&2; exit 1
fi

TAG=hp5370-build
$ENGINE build -q -t $TAG build/ >/dev/null
mkdir -p out

run() {	# run [extra engine options] -- command...
	opts=""
	while [ "$1" != -- ]; do opts="$opts $1"; shift; done; shift
	$ENGINE run --rm $USEROPT -e HOME=/tmp -v "$REPO:/src:Z" $opts $TAG "$@"
}

latest_deb() { ls -t out/hp5370d_*_armhf.deb 2>/dev/null | head -1; }

case "${1:-}" in
deb)
	run -- build/build-deb.sh
	;;
image)
	shift
	FLASHER=; [ "${1:-}" = --flasher ] && { FLASHER=--flasher; shift; }
	BASE=${1:-$DEFAULT_IMAGE}
	[ -n "$(latest_deb)" ] || run -- build/build-deb.sh
	DEB=$(latest_deb)
	if [ -f "$BASE" ]; then
		DIR=$(cd "$(dirname "$BASE")" && pwd)
		run -v "$DIR:/images:ro,Z" -- build/make-image.sh $FLASHER "$DEB" "/images/$(basename "$BASE")"
	else
		run -- build/make-image.sh $FLASHER "$DEB" "$BASE"
	fi
	;;
check)
	run -- sh -c 'cd firmware/5370 && make -j"$(nproc)" all emu-check'
	;;
shell)
	$ENGINE run --rm -it $USEROPT -e HOME=/tmp -v "$REPO:/src:Z" $TAG bash
	;;
*)
	sed -n '2,10p' "$0"; exit 1
	;;
esac
