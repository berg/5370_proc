#!/bin/sh
# Run hp5370d against the board emulator instead of real hardware.
#
# usage: emu/run.sh [options] [app args...]       (run from firmware/5370, after "make all emu")
#   -p FILE     pinmux file (default emu/pinmux/kernel-6.18-overlay.txt; "" = overlay not loaded)
#   -a BIN      app binary (default ./build/<target>/hp5370d; hp5370d-debug is the debug build)
#   -q QEMU     run an ARM build under qemu user mode, e.g. -q qemu-arm
#   -L DIR      sysroot for qemu (an armhf Debian root filesystem)
#   -l LIB      emulator library (default build/<target>/libemu5370.so)
#   -b          run in the background; talk to it with emu/emuctl.py, stop with "emuctl.py quit"
# Other EMU_* settings are passed through from the environment (see emu/emu.c).
set -e
PIN=emu/pinmux/kernel-6.18-overlay.txt
BUILD=${EMU_BUILD:-build/$(cc -dumpmachine)}
APP=./$BUILD/hp5370d
LIB=$(pwd)/$BUILD/libemu5370.so
QEMU= SYSROOT= BG=
while getopts "p:a:q:L:l:b" o; do
	case $o in
	p) PIN=$OPTARG ;; a) APP=$OPTARG ;; q) QEMU=$OPTARG ;; L) SYSROOT=$OPTARG ;; l) LIB=$OPTARG ;; b) BG=1 ;;
	*) sed -n '2,13p' "$0"; exit 1 ;;
	esac
done
shift $((OPTIND - 1))

[ -f "$LIB" ] || { echo "$LIB missing: run 'make emu' (or pass -l)"; exit 1; }
[ -n "$PIN" ] && export EMU_PINMUX=$(readlink -f "$PIN")
rm -f "${EMU_SOCK:-./emu.sock}"

if [ -n "$QEMU" ]; then
	set -- "$QEMU" ${SYSROOT:+-L "$SYSROOT"} -E LD_PRELOAD="$LIB" "$APP" "$@"
else
	set -- env LD_PRELOAD="$LIB" "$APP" "$@"	# only the app gets the emulator, not helper commands
fi

if [ -n "$BG" ]; then
	setsid nohup "$@" > emu.out 2>&1 < /dev/null &
	for i in $(seq 1 100); do [ -S "${EMU_SOCK:-./emu.sock}" ] && break; sleep 0.1; done
	echo "running in background (pid $!), output in emu.out"
else
	exec "$@"
fi
