#!/usr/bin/env python3
"""Tiny 6800 disassembler using the app's own opcode table (6800/6800.trace.c old_deco[]).
usage: dis6800.py ROM.bin START END   (hex addresses; ROM.bin is the 8 KB image the app runs at 0x6000,
       e.g. extracted from 5370/rom_5370b.h. Note firmware/5370B.ROM is a different dump/byte order.)"""
import re, sys
src = open(sys.argv[4] if len(sys.argv) > 4 else
           __import__('os').path.join(__import__('os').path.dirname(__import__('os').path.abspath(__file__)), '..', '6800', '6800.trace.c')).read()
tab = re.search(r'old_deco\[N_OP\] = \{(.*?)\};', src, re.S).group(1)
names = re.findall(r'"([^"]*)"', tab)
assert len(names) == 256
rom = open(sys.argv[1], 'rb').read()
base = 0x6000
pc, end = int(sys.argv[2], 16), int(sys.argv[3], 16)
REGS = {0x51:'LDACSR', 0x52:'SWITCHES', 0x53:'I1', 0x54:'ST/O2', 0x55:'N0ST/O1', 0x56:'N0H/O3', 0x60:'KEYSCAN', 0x6f:'LEDS', 0x00:'HPIB0', 0x01:'HPIB1', 0x02:'HPIB2', 0x03:'HPIB3'}
def b(a): return rom[a - base]
while pc < end:
    op = b(pc); n = names[op]; m = n.split('-')[-1].lstrip('ab') if '-' in n else ''
    if m.startswith('x@'): m = 'x@'
    if n.startswith(('b', 'bsr')) and op in range(0x20, 0x30) or op == 0x8d:
        off = b(pc + 1); off -= 256 if off > 127 else 0
        txt, ln = f"{n} {pc + 2 + off:04x}", 2
    elif m in ('#',):
        if op in (0x8c, 0x8e, 0xce):
            txt, ln = f"{n} #{b(pc+1)<<8|b(pc+2):04x}", 3
        else:
            txt, ln = f"{n} #{b(pc+1):02x}", 2
    elif m == '@':
        a = b(pc + 1); txt, ln = f"{n} ${a:02x}" + (f"  ; {REGS[a]}" if a in REGS else ''), 2
    elif m == 'x@':
        txt, ln = f"{n} {b(pc+1):02x},x", 2
    elif m == '##':
        a = b(pc+1) << 8 | b(pc+2); txt, ln = f"{n} ${a:04x}" + (f"  ; {REGS[a]}" if a in REGS else ''), 3
    else:
        txt, ln = n, 1
    print(f"{pc:04x}: {' '.join(f'{b(pc+i):02x}' for i in range(ln)):9} {txt}")
    pc += ln
