#!/bin/sh
# Configure U-Boot (/boot/uEnv.txt) on BeagleBoard.org Debian images so that at boot:
#   - the 5370 pinmux overlay is loaded (uboot_overlay_addr4)
#   - the PRU is handed to uio_pruss (what hp5370d's prussdrv code uses), not remoteproc
#   - cape-universal is off (it would claim the 5370 bus pins)
#
# usage: uenv-setup.sh <uEnv.txt> <overlay.dtbo path>
#
# Safe to run more than once. The original file is saved once as <uEnv.txt>.pre-5370.
set -e

UENV=$1
DTBO=$2
PRU_UIO=AM335X-PRU-UIO-00A0.dtbo

if [ ! -f "$UENV" ] || [ -z "$DTBO" ]; then
	echo "usage: $0 <uEnv.txt> <overlay.dtbo>" >&2
	exit 1
fi

if ! grep -q '^enable_uboot_overlays=1' "$UENV"; then
	echo "$0: $UENV doesn't have enable_uboot_overlays=1; this image is too old (or too new) for this script." >&2
	echo "Add these lines by hand:  uboot_overlay_addr4=$DTBO  and  uboot_overlay_pru=$PRU_UIO" >&2
	exit 1
fi

[ -f "$UENV.pre-5370" ] || cp -p "$UENV" "$UENV.pre-5370"

TMP=$(mktemp)
trap 'rm -f "$TMP"' EXIT

awk -v dtbo="$DTBO" -v pru="$PRU_UIO" '
	# our overlay goes in slot 4 (first "additional custom cape" slot)
	/^#?uboot_overlay_addr4=/ {
		if (!done4) { print "uboot_overlay_addr4=" dtbo; done4 = 1 }
		next
	}
	# exactly one active PRU line, selecting uio_pruss (this rule must come before the next one)
	/^#?uboot_overlay_pru=AM335X-PRU-UIO-00A0.dtbo/ {
		if (!donepru) { print "uboot_overlay_pru=" pru; donepru = 1 }
		next
	}
	/^uboot_overlay_pru=/ { print "#" $0; next }
	/^enable_uboot_cape_universal=1/ { print "#" $0; next }
	{ print }
	END {
		if (!done4) print "uboot_overlay_addr4=" dtbo
		if (!donepru) print "uboot_overlay_pru=" pru
	}
' "$UENV" > "$TMP"

if cmp -s "$TMP" "$UENV"; then
	echo "$UENV already configured for the 5370"
else
	cat "$TMP" > "$UENV"
	echo "updated $UENV (original saved as $UENV.pre-5370):"
	diff "$UENV.pre-5370" "$UENV" || true
	echo "*** reboot for the overlay change to take effect ***"
fi

for slot in 0 1 2 3 5 6 7; do
	if grep -q "^uboot_overlay_addr$slot=" "$UENV"; then
		echo "note: $UENV also loads $(grep "^uboot_overlay_addr$slot=" "$UENV" | cut -d= -f2)." \
			"Make sure it doesn't use P8/P9 pins needed by the 5370 board." >&2
	fi
done
