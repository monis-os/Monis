#!/usr/bin/env python3
"""WP-290: compose the Turkish glyphs of the 8x16 pixel font and store them in
shared/font8x16.c at the cell slots 0x01-0x09, 0x0B, 0x0C and 0x0E (the CP437
smiley/card-suit glyphs they replace are never produced by UTF-8 text; see
include/monis/utf8.h TERM_SLOT_*). Idempotent: the base glyphs (ASCII and the
CP437 upper half) are read from the file itself and are never modified."""
import re
import sys

path = "shared/font8x16.c"
verbose = "-v" in sys.argv
src = open(path, encoding="utf-8").read()
rows = {}
for m in re.finditer(r"\{ ((?:0x[0-9A-F]{2}(?:, )?){16}) \},\s*/\* 0x([0-9A-F]{2}) \*/", src):
    rows[int(m.group(2), 16)] = [int(x, 16) for x in m.group(1).split(", ")]


def G(c):
    return list(rows[ord(c) if isinstance(c, str) else c])


def accent(g, top):
    """two accent rows on top, the body shifted down one row"""
    b = [0] + g[:15]
    b[0], b[1] = top
    return b


def tail(g, cedilla_from):
    r = list(g)
    r[12:16] = cedilla_from[12:16]
    return r


BREVE = (0x44, 0x38)
CIRC = (0x18, 0x24)
dotless = G('i')
nz = [i for i, v in enumerate(dotless) if v]
first_gap = next(i for i in range(nz[0], 16) if dotless[i] == 0)
dotless = [0 if i < first_gap else v for i, v in enumerate(dotless)]
ccedil = G(0x87)
g_breve = G('g')
g_breve[1], g_breve[2] = BREVE
euro = [0] * 16
for r, v in zip(range(2, 12), [0x1C, 0x36, 0x60, 0xFC, 0x60, 0xFC, 0x60, 0x60, 0x36, 0x1C]):
    euro[r] = v
lira = [0] * 16
for r, v in zip(range(2, 12), [0x30, 0x30, 0x34, 0xFC, 0x38, 0xFC, 0x30, 0x30, 0x32, 0x1C]):
    lira[r] = v
q = G('?')
repl = [0xFF] * 16
for i in range(2, 12):
    repl[i] = q[i] ^ 0xFF
repl[0] = repl[15] = 0
slots = {
    0x01: g_breve,
    0x02: accent(G('G'), BREVE),
    0x03: tail(G('s'), ccedil),
    0x04: tail(G('S'), ccedil),
    0x05: dotless,
    0x06: accent(G('I'), (0x18, 0x18)),
    0x07: accent(G('A'), CIRC),
    0x08: accent(G('I'), CIRC),
    0x09: accent(G('U'), CIRC),
    0x0B: euro,
    0x0C: lira,
    0x0E: repl,
}
for code, g in slots.items():
    line = "    { " + ", ".join("0x%02X" % v for v in g) + " },   /* 0x%02X */" % code
    pat = r"    \{ (?:0x[0-9A-F]{2}(?:, )?){16} \},   /\* 0x%02X \*/" % code
    src, n = re.subn(pat, lambda m: line, src)
    assert n == 1, code
open(path, "w", encoding="utf-8", newline="\n").write(src)
if verbose:
    for code, g in slots.items():
        print("slot 0x%02X" % code)
        for v in g:
            print("".join("#" if v & (0x80 >> b) else "." for b in range(8)))
