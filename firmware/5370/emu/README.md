# 5370 board emulator

Runs the unmodified `hp5370d` app with no BeagleBone and no 5370, either natively on a Linux PC
or as the real armhf binary under `qemu-arm`. The app's HP ROM boots through the whole emulated path:

```
hp5370d (6800 interpreter + HP ROM)
  -> PRU command block -> PRU core running the real pru/pru_realtime.bin
  -> AM335x GPIO0-3 / timer4 / pinmux / PRCM models
  -> BeagleBone header wiring -> 74LVC4245 transceiver -> 5370 bus -> instrument model
```

`libemu5370.so` is loaded with `LD_PRELOAD`. It fakes `/dev/mem`, `/dev/uio0` and the `uio_pruss` sysfs files,
and never lets the app run `system()`/`popen()` (so the front-panel "halt" can't shut down your PC).

It reports things the real hardware would punish: pads not muxed as expected, data-bus contention, read/write
cycles with the transceiver set the wrong way, undriven data lines, access to clock-gated modules, the PRU using the
L3/L4 bus with its OCP master port disabled, and timer4 running from the wrong clock.

## Use

From `firmware/5370`:

```
make all emu
emu/run.sh -b                      # boot in the background (pinmux of a 6.18 kernel with the BB-HP5370 overlay)
emu/emuctl.py wait '^ +0\.00$' 60  # the ROM's idle TI display
emu/emuctl.py display              # 7-segment text | lit LEDs
emu/emuctl.py key freq             # press a front panel key
emu/emuctl.py stats                # bus/PRU counters, register access counts, problems found
emu/emuctl.py quit
make emu-check                     # PRU decoder check + boot scenarios (see scenarios.sh)
```

For the ARM binary: `emu/run.sh -q qemu-arm -L <armhf Debian root> -l <ARM build of libemu5370.so>`.

`emu/pinmux/*.txt` are pad settings computed with `dt_pinmux.py` from the BeagleBoard.org Debian 13 device trees,
with and without the 5370 overlay, so the app's own `check_pmux()` really tests the overlay.
Without `-p`/`EMU_PINMUX` the pads are in their reset state, as if no overlay was loaded.

## Status of the instrument model (hp5370.c)

Working: power-up, lamp test, the front panel (keys, LEDs, display), MAN ARM / LOCAL, and time-interval
measurements with ~20 ps vernier resolution: `EMU_TI_NS=1234.5` makes the original ROM display `1.23449` us,
and MEAN / STD DEV / sample size all work. Without an input signal it waits for a start pulse, like the real thing.

Not right yet: period/frequency modes, intervals over ~164 us (N0 overflow), the event counter and the sample-rate
timer. See the notes at the top of `hp5370.c`. `dis6800.py` disassembles the ROM to check what it expects.

Known emulation shortcuts: the app's direct ARM-side GPIO writes are applied by polling (fine at init, not for the
`-npru` debug mode); PRU delay loops are collapsed (`EMU_PRU_SLOW_LOOPS=1` to disable).
