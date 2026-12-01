#!/usr/bin/env python3
"""Talk to the 5370 board emulator's control socket.

usage: emuctl.py [-s SOCKET] COMMAND [ARGS...]
  display                 current 7-segment text|lit LEDs
  key NAME [MS]           press a front panel key (e.g. reset, ti, freq, period, mean)
  wait REGEX [SECONDS]    wait until the display text matches
  power on|off            5370 power supply status (DSR_VOK)
  trace on|off            log every bus cycle
  stats                   bus/PRU counters, register access counts, problems found
  quit                    stop the emulated app
"""
import socket
import sys


def main():
    args = sys.argv[1:]
    path = './emu.sock'
    if args[:1] == ['-s']:
        path, args = args[1], args[2:]
    if not args:
        print(__doc__)
        return 2
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(path)
    s.sendall((' '.join(args) + '\n').encode())
    s.settimeout(600)
    out = b''
    multiline = args[0] in ('stats', 'problems')
    while True:
        chunk = s.recv(4096)
        if not chunk:
            break
        out += chunk
        if (multiline and out.endswith(b'END\n')) or (not multiline and out.endswith(b'\n')):
            break
    text = out.decode()
    sys.stdout.write(text)
    return 1 if text.startswith(('ERR', 'TIMEOUT')) else 0


if __name__ == '__main__':
    sys.exit(main())
