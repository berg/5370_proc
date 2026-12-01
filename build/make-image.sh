#!/bin/bash
# Make a ready-to-flash BeagleBone Black image with hp5370d installed, from an official
# BeagleBoard.org Debian image. Runs inside the build container (see build.sh); no root,
# loop devices or privileges needed: files are written into the ext4 root filesystem with debugfs.
#
# usage: make-image.sh [--flasher] <hp5370d.deb> <official .img.xz file or URL> [sha256]
#   --flasher   make the SD card flash itself onto the eMMC on first boot
# Output: out/<image name>-hp5370-<version>.img.xz (+ .sha256)
set -euo pipefail
cd "$(dirname "$0")/.."

FLASHER=
[ "${1:-}" = --flasher ] && { FLASHER=1; shift; }
DEB=$1; SRC=$2; SUM=${3:-}
OUT=out; W=$OUT/image-work
rm -rf "$W"; mkdir -p "$W/stage"

# ---- get and verify the official image ----
if [[ "$SRC" =~ ^https?:// ]]; then
	echo "downloading $SRC"
	curl -fL --progress-bar -o "$W/base.img.xz" "$SRC"
	[ -z "$SUM" ] && SUM=$(curl -fsL "$SRC.sha256sum" | awk '{print $1}')
	SRCFILE=$W/base.img.xz
else
	SRCFILE=$SRC
	[ -z "$SUM" ] && [ -f "$SRC.sha256sum" ] && SUM=$(awk '{print $1}' "$SRC.sha256sum")
fi
if [ -n "$SUM" ]; then
	echo "$SUM  $SRCFILE" | sha256sum -c --quiet && echo "checksum OK"
else
	echo "WARNING: no sha256 to check the base image against"
fi
BASE=$(basename "$SRC" .img.xz)
VERSION=$(dpkg-deb -f "$DEB" Version)
IMG=$W/image.img
echo "decompressing"
xz -dc -T0 "$SRCFILE" > "$IMG"

# ---- find the root filesystem: the largest Linux partition ----
read -r START SIZE < <(sfdisk -J "$IMG" | python3 -c '
import json, sys
parts = json.load(sys.stdin)["partitiontable"]["partitions"]
p = max((p for p in parts if p["type"] in ("83", "0fc63daf-8483-4772-8e79-3d69d8477de4")), key=lambda p: p["size"])
print(p["start"] * 512, p["size"] * 512)')
FS="$IMG?offset=$START"
dbg() { debugfs -R "$1" "$FS" 2>/dev/null; }
echo "root filesystem at offset $START ($((SIZE / 1048576)) MB)"

# ---- what kernel does it boot? pick the overlay variant from its device tree ----
dbg "dump /boot/uEnv.txt $W/uEnv.txt"
UNAME=$(sed -n 's/^uname_r=//p' "$W/uEnv.txt")
dbg "dump /boot/dtbs/$UNAME/am335x-boneblack-uboot.dtb $W/base.dtb"
PINMUX=$(fdtget -t s "$W/base.dtb" /__symbols__ am33xx_pinmux)
CELLS=$(fdtget -t i "$W/base.dtb" "$PINMUX" '#pinctrl-cells')
echo "kernel $UNAME, #pinctrl-cells = $CELLS"

# ---- stage the files: package contents + what hp5370-setup does on the device ----
dpkg-deb -x "$DEB" "$W/stage"
mkdir -p "$W/stage/boot" "$W/stage/opt/hp5370"
cp "$W/uEnv.txt" "$W/stage/boot/uEnv.txt"
cp "$DEB" "$W/stage/opt/hp5370/"
"$W/stage/usr/lib/hp5370d/hp5370-setup" --root "$W/stage" --cells "$CELLS"
if [ -n "$FLASHER" ]; then
	sed -i 's|^#cmdline=init=/usr/sbin/init-beagle-flasher|cmdline=init=/usr/sbin/init-beagle-flasher|' "$W/stage/boot/uEnv.txt"
	grep -q '^cmdline=init=/usr/sbin/init-beagle-flasher' "$W/stage/boot/uEnv.txt" || {
		echo "this image has no eMMC flasher option in uEnv.txt" >&2; exit 1; }
	echo "eMMC flasher enabled"
fi
# merged /usr (Debian 12+): /lib is a symlink into /usr, which debugfs won't follow
if dbg "stat /lib" | grep -q "Type: symlink" && [ -d "$W/stage/lib" ]; then
	cp -a "$W/stage/lib/." "$W/stage/usr/lib/" && rm -rf "$W/stage/lib"
fi

# ---- write them into the image ----
CMDS=$W/debugfs.cmds
( cd "$W/stage"
  find . -mindepth 1 -type d | sort | while read -r d; do
	echo "mkdir ${d#.}"
	echo "sif ${d#.} uid 0"; echo "sif ${d#.} gid 0"
  done
  find . -type f | sort | while read -r f; do
	p=${f#.}; mode=$(stat -c %a "$f")
	echo "rm $p"; echo "write $(pwd)/$f $p"
	echo "sif $p mode 0100$mode"; echo "sif $p uid 0"; echo "sif $p gid 0"
  done
  find . -type l | sort | while read -r l; do
	echo "rm ${l#.}"; echo "symlink ${l#.} $(readlink "$l")"
  done ) > "$CMDS"
debugfs -w -f "$CMDS" "$FS" > "$W/debugfs.log" 2>&1 || true
e2fsck -fn "$FS" > "$W/fsck.log" 2>&1 || { echo "filesystem check failed, see $W/fsck.log" >&2; exit 1; }

# ---- check the result by reading it back ----
for p in /usr/bin/hp5370d /usr/lib/hp5370d/pru_realtime.bin /usr/lib/firmware/BB-HP5370-00A0.dtbo \
		/usr/lib/systemd/system/hp5370d.service /etc/systemd/system/multi-user.target.wants/hp5370d.service; do
	dbg "stat $p" | grep -q "^Inode:" || { echo "missing in image: $p" >&2; exit 1; }
done
dbg "cat /boot/uEnv.txt" | grep -q '^uboot_overlay_addr4=/lib/firmware/BB-HP5370-00A0.dtbo' \
	|| { echo "uEnv.txt not updated in image" >&2; exit 1; }
echo "image contents verified"

NAME=$OUT/$BASE-hp5370-$VERSION${FLASHER:+-flasher}.img.xz
echo "compressing $NAME"
xz -T0 -6 -c "$IMG" > "$NAME"
(cd "$OUT" && sha256sum "$(basename "$NAME")" > "$(basename "$NAME").sha256")
rm -rf "$W"
echo "done: $NAME"
