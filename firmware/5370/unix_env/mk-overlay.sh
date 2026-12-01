#!/bin/sh
# Build the 5370 pinmux overlay for the running kernel.
#
# usage: mk-overlay.sh <src.dts> <out.dtbo> [pinctrl-cells]
#
# If pinctrl-cells (1 or 2) isn't given it is read from the live device tree:
# 5.10-ti kernels use 1, 6.x kernels use 2. See BB-HP5370-00A0.dts.
set -e

SRC=$1
OUT=$2
CELLS=$3
DTC=${DTC:-dtc}
CPP=${CPP:-cpp}

if [ -z "$SRC" ] || [ -z "$OUT" ]; then
	echo "usage: $0 <src.dts> <out.dtbo> [pinctrl-cells]" >&2
	exit 1
fi

if [ -z "$CELLS" ]; then
	PROP=$(find /proc/device-tree/ -path '*/pinmux@800/#pinctrl-cells' 2>/dev/null | head -1)
	if [ -z "$PROP" ]; then
		echo "$0: can't find pinmux@800/#pinctrl-cells in /proc/device-tree" >&2
		exit 1
	fi
	# 4-byte big-endian cell
	CELLS=$(od -An -tu1 "$PROP" | awk '{print $4}')
fi

case "$CELLS" in
	1|2) ;;
	*) echo "$0: unexpected #pinctrl-cells '$CELLS'" >&2; exit 1 ;;
esac

echo "building $OUT (#pinctrl-cells = $CELLS)"
$CPP -nostdinc -undef -P -x assembler-with-cpp -DPINCTRL_CELLS="$CELLS" "$SRC" |
	$DTC -q -@ -I dts -O dtb -o "$OUT" -
