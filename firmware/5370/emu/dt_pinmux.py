#!/usr/bin/env python3
"""Compute AM335x pad values a kernel would program from a decompiled, merged device tree.

usage: dt_pinmux.py merged.dts > pinmux.txt

Build merged.dts from the base DTB and the overlays U-Boot applies, e.g.
    fdtoverlay -i am335x-boneblack-uboot.dtb -o merged.dtb <overlays...> BB-HP5370-00A0.dtbo
    dtc -I dtb -O dts merged.dtb -o merged.dts
Output lines are "0xOFFSET 0xVALUE" (offset relative to pinmux@800), the format EMU_PINMUX expects.
Pads claimed by more than one enabled device are reported on stderr.
"""
import re
import sys

text = open(sys.argv[1]).read()

nodes = []
stack, props_stack = [], []
for line in text.splitlines():
    s = line.strip()
    m = re.match(r'^(?:[\w-]+:\s*)?([\w@,.+-]+|/)\s*\{$', s)
    if m:
        stack.append(m.group(1))
        props_stack.append({})
        continue
    if s.startswith('};'):
        nodes.append(('/'.join(stack), props_stack.pop()))
        stack.pop()
        continue
    m = re.match(r'^([\w#,.+-]+)\s*=\s*(.*);$', s)
    if m and props_stack:
        props_stack[-1][m.group(1)] = m.group(2)


def cells(v):
    return [int(x, 16) if x.startswith('0x') else int(x) for x in re.findall(r'0x[0-9a-fA-F]+|\b\d+\b', v)]


paths = {p: d for p, d in nodes}
byphandle = {cells(d['phandle'])[0]: (p, d) for p, d in nodes if 'phandle' in d}


def enabled(path):
    parts = path.split('/')
    for i in range(1, len(parts) + 1):
        d = paths.get('/'.join(parts[:i]))
        if d and d.get('status', '"okay"').strip('"') not in ('okay', 'ok'):
            return False
    return True


ncells = 3
for p, d in nodes:
    if p.endswith('pinmux@800') and '#pinctrl-cells' in d:
        ncells = cells(d['#pinctrl-cells'])[0] + 1

pads = {}
for p, d in nodes:
    if not enabled(p):
        continue
    for k, v in d.items():
        # only the "default" state (pinctrl-0) is applied at probe time
        if k != 'pinctrl-0':
            continue
        for ph in cells(v):
            grp = byphandle.get(ph)
            if not grp or 'pinctrl-single,pins' not in grp[1]:
                continue
            c = cells(grp[1]['pinctrl-single,pins'])
            for i in range(0, len(c), ncells):
                val = 0
                for x in c[i + 1:i + ncells]:
                    val |= x
                off = c[i]
                if off in pads and pads[off][0] != val:
                    print(f"pad 0x{off:03x} claimed twice: 0x{pads[off][0]:02x} by {pads[off][1]}, 0x{val:02x} by {p}",
                          file=sys.stderr)
                pads[off] = (val, p)

for off in sorted(pads):
    print(f"0x{off:03x} 0x{pads[off][0]:02x}")
