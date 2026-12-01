#!/bin/bash
# Boot hp5370d against the emulator in several BeagleBone configurations and check the outcome.
# Run from firmware/5370 after "make all emu". Extra arguments go to emu/run.sh (e.g. -q qemu-arm -L root).
cd "$(dirname "$0")/.." || exit 1
RUNARGS=("$@")
CTL="python3 -I emu/emuctl.py"
P=emu/pinmux
pass=0; fail=0

stop() { $CTL quit >/dev/null 2>&1; sleep 0.5; }

# scenario <name> <expect: "rom" or a regex the app's panic message must match> <pinmux> [VAR=value...]
scenario() {
	local name=$1 expect=$2 pin=$3; shift 3
	local result ok=0
	stop
	( for kv in "$@"; do export "$kv"; done; emu/run.sh -b -p "$pin" "${RUNARGS[@]}" >/dev/null )
	if [ "$expect" = rom ]; then
		if $CTL wait '^ +0\.00$' 120 >/dev/null; then
			local probs; probs=$($CTL stats | grep PROBLEM)
			result="HP ROM idle, display '$($CTL display)'"
			[ -z "$probs" ] && ok=1 || result="$result; $probs"
		else
			result="ROM never reached its idle display"
		fi
	else
		for i in $(seq 1 120); do [ -S emu.sock ] && $CTL display >/dev/null 2>&1 || break; sleep 1; done
		result=$(grep -a PANIC emu.out | head -1)
		echo "$result" | grep -q -E "$expect" && ok=1
	fi
	if [ $ok = 1 ]; then pass=$((pass + 1)); echo "PASS  $name: $result"
	else fail=$((fail + 1)); echo "FAIL  $name: $result"; fi
	stop
}

scenario kernel-6.18-overlay          rom                          $P/kernel-6.18-overlay.txt
scenario kernel-5.10-overlay          rom                          $P/kernel-5.10-overlay.txt
scenario no-overlay                   'pinmux wrong'               $P/kernel-6.18-no-overlay.txt
scenario wrong-overlay-variant        'pinmux wrong'               $P/kernel-5.10-wrong-overlay-variant.txt
scenario spi0-owns-bus-pins           'pinmux wrong'               $P/kernel-6.18-spi0-owns-bus-pins.txt
scenario no-uio_pruss                 'need uio_pruss'             $P/kernel-6.18-overlay.txt EMU_NO_UIO=1
scenario timer4-clock-mux-wrong       rom                          $P/kernel-6.18-overlay.txt EMU_TIMER4_CLKSEL=2
grep -a -q "timer4 clksel was 2, setting to CLK_M_OSC" emu.out && echo "      (app corrected the timer4 clock mux)"
echo "$pass passed, $fail failed"
[ $fail = 0 ]
