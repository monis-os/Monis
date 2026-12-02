#!/usr/bin/env python3
"""Pre-render the anti-aliased fonts of the Monis desktop and its web browser.

usage: gen_fonts.py ui OUT.c    generate the CP437-only desktop fonts
       gen_fonts.py web OUT.c   generate the extended (UTF-8) browser fonts

Glyphs 0..255 are indexed by code page 437 byte (the character set Monis uses
everywhere), rendered with FreeType (via Pillow) from the DejaVu fonts, and
stored as 8-bit coverage bitmaps plus metrics. "web" fonts additionally carry
a sorted table of extra Unicode code points (Latin-1 Supplement, Latin
Extended-A and common punctuation/symbols) at glyph indices 256...
"""
import os
import struct
import sys
from PIL import Image, ImageDraw, ImageFont

# The apt package fonts-dejavu-core/fonts-dejavu-mono does not ship the
# oblique/italic faces (that's fonts-dejavu-extra, which requires a sudo
# password we don't have in this environment). Fall back to the identical
# upstream DejaVu files bundled by matplotlib elsewhere on this host.
FONTDIRS = [
    "/usr/share/fonts/truetype/dejavu/",
    "/mnt/d/Darela/.venv/Lib/site-packages/matplotlib/mpl-data/fonts/ttf/",
    os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "third_party", "fonts", "inter") + "/",
    os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "third_party", "fonts", "jetbrains-mono") + "/",
]

# Modern UI type per docs/design/rail.md #1: Inter (OFL, see
# third_party/fonts/inter/README.md) at 11 caps / 13 body / 15 emphasis /
# 20 section / 28 display / 72 lock clock. The Inter zip we have only ships
# Regular/Medium/SemiBold/Bold static faces (no Light) -- font_clock falls
# back to Regular per the spec's own fallback instruction.
# font_mono is now JetBrains Mono per docs/design/rail.md #7 ("Terminal:
# ... JetBrains Mono"): its glyph advance at 13px (7.8px) rounds to the same
# 8px the terminal's cell grid (gui.c render_cell: 8x16px cells) already
# uses for DejaVu Sans Mono (7.83px), and its ascent/descent (14/4) are
# close enough to DejaVu's (13/4) that the 16px row height still fits --
# the R1 note that a font swap needed the cell metrics checked first (see
# scripts/gen_fonts.py's history) turned out fine, measured with PIL's
# ImageFont.getlength()/getmetrics() against both ttf files.
UI_FONTS = [
    ("font_ui", "Inter-Regular.ttf", 13),
    ("font_ui_bold", "Inter-SemiBold.ttf", 13),
    ("font_caps", "Inter-SemiBold.ttf", 11),
    ("font_title", "Inter-SemiBold.ttf", 15),
    ("font_section", "Inter-SemiBold.ttf", 20),
    ("font_large", "Inter-SemiBold.ttf", 28),
    ("font_huge", "Inter-SemiBold.ttf", 36),     # WP-274: 2048 title
    ("font_clock", "Inter-Regular.ttf", 72),
    ("font_mono", "JetBrainsMono-Regular.ttf", 13),
    ("font_jbm11", "JetBrainsMono-Regular.ttf", 11),
    ("font_jbm13", "JetBrainsMono-Regular.ttf", 13),
    ("font_jbm15", "JetBrainsMono-Regular.ttf", 15),
]

# Kernel-only big faces (lock screen / desktop clock and date). Only the characters
# the clock and date need are rendered; every other glyph is empty.
_DIGITS = "0123456789: "
_ASCII = "".join(chr(c) for c in range(32, 127))
# WP-290: the date fonts also carry the Latin letters Turkish month/day names need
_TR_LETTERS = "ÇçĞğİıÖöŞşÜüÂâÎîÛû"
_DATE = _ASCII + _TR_LETTERS
BIG_FONTS = [
    ("font_big102", "Inter-Regular.ttf", 102, _DIGITS),
    ("font_big75", "Inter-Regular.ttf", 75, _DIGITS),
    ("font_big54", "Inter-Regular.ttf", 54, _DIGITS),
    ("font_date30", "Inter-Regular.ttf", 30, _DATE),
    ("font_date22", "Inter-Regular.ttf", 22, _DATE),
    ("font_date20", "Inter-Regular.ttf", 20, _DATE),
]

WEB_FONTS = [
    ("font_text", "DejaVuSans.ttf", 15),
    ("font_text_bold", "DejaVuSans-Bold.ttf", 15),
    ("font_text_italic", "DejaVuSans-Oblique.ttf", 15),
    ("font_text_mono", "DejaVuSansMono.ttf", 14),
    ("font_h1", "DejaVuSans-Bold.ttf", 28),
    ("font_h2", "DejaVuSans-Bold.ttf", 22),
    ("font_h3", "DejaVuSans-Bold.ttf", 18),
]

CP437_LOW = "\u0000â˜ºâ˜»â™¥â™¦â™£â™ â€¢â—˜â—‹â—™â™‚â™€â™ªâ™«â˜¼" \
            "â–ºâ—„â†•â€¼Â¶Â§â–¬â†¨â†‘â†“â†’â†âˆŸâ†”â–²â–¼"

# Latin-1 Supplement (that CP437 lacks) + Latin Extended-A + common
# punctuation/symbols, for the "web" extended fonts. Glyph index 256+k.
_EXTRA_RANGES = list(range(0x00A0, 0x0100)) + list(range(0x0100, 0x0180))
_EXTRA_SYMS = [
    0x0192, 0x02C6, 0x02DC, 0x2002, 0x2003, 0x2009,
    *range(0x2010, 0x2016), *range(0x2018, 0x201F), *range(0x2020, 0x2023),
    0x2026, 0x2030, 0x2032, 0x2033, 0x2039, 0x203A, 0x2044, 0x20AC, 0x20BA, 0x2122,
    *range(0x2190, 0x2196),
    0x2212, 0x2215, 0x2248, 0x2260, 0x2264, 0x2265,
    0x25B2, 0x25B6, 0x25BC, 0x25C0, 0x25CF, 0x2605, 0x2606,
    0x2713, 0x2714, 0x2715, 0x2717, 0xFFFD,
]


def cp437_set():
    s = set()
    for i in range(1, 32):
        s.add(ord(CP437_LOW[i]))
    for i in range(128, 256):
        s.add(ord(bytes([i]).decode("cp437")))
    return s


def extra_codepoints():
    have = cp437_set()
    out = sorted(set(cp for cp in _EXTRA_RANGES if cp not in have) | set(_EXTRA_SYMS))
    return out


def find_font(fname):
    import os
    for d in FONTDIRS:
        p = d + fname
        if os.path.exists(p):
            return p
    raise FileNotFoundError(f"{fname} not found in {FONTDIRS}")


def read_cmap(path):
    """Pure-python TTF cmap reader (no fonttools available): returns the set
    of Unicode code points that have an actual glyph in this font file."""
    with open(path, "rb") as f:
        data = f.read()
    numTables = struct.unpack(">H", data[4:6])[0]
    tables = {}
    off = 12
    for _ in range(numTables):
        tag, _checksum, off2, length = struct.unpack(">4sLLL", data[off:off + 16])
        tables[tag.decode("ascii", "replace")] = (off2, length)
        off += 16
    cmap_off = tables["cmap"][0]
    _version, numSub = struct.unpack(">HH", data[cmap_off:cmap_off + 4])
    subs = []
    o = cmap_off + 4
    for _ in range(numSub):
        pid, eid, offset = struct.unpack(">HHL", data[o:o + 8])
        subs.append((pid, eid, offset))
        o += 8
    chosen = None
    for pid, eid in [(3, 10), (0, 4), (0, 6), (3, 1), (0, 3), (0, 2), (0, 1), (0, 0)]:
        for p, e, off_ in subs:
            if p == pid and e == eid:
                chosen = off_
                break
        if chosen is not None:
            break
    if chosen is None and subs:
        chosen = subs[0][2]
    base = cmap_off + chosen
    fmt = struct.unpack(">H", data[base:base + 2])[0]
    cps = set()
    if fmt == 4:
        _length, _language, segX2 = struct.unpack(">HHH", data[base + 2:base + 8])
        segCount = segX2 // 2
        p = base + 14
        endCodes = struct.unpack(">%dH" % segCount, data[p:p + segX2]); p += segX2
        p += 2
        startCodes = struct.unpack(">%dH" % segCount, data[p:p + segX2]); p += segX2
        idDeltas = struct.unpack(">%dh" % segCount, data[p:p + segX2]); p += segX2
        roPos = p
        idRangeOffsets = struct.unpack(">%dH" % segCount, data[p:p + segX2]); p += segX2
        for i in range(segCount):
            start, end, delta, rangeOff = startCodes[i], endCodes[i], idDeltas[i], idRangeOffsets[i]
            if start == 0xFFFF and end == 0xFFFF:
                continue
            for c in range(start, end + 1):
                if rangeOff == 0:
                    gid = (c + delta) & 0xFFFF
                else:
                    addr = roPos + i * 2 + rangeOff + (c - start) * 2
                    if addr + 2 > len(data):
                        continue
                    gid = struct.unpack(">H", data[addr:addr + 2])[0]
                    if gid != 0:
                        gid = (gid + delta) & 0xFFFF
                if gid != 0:
                    cps.add(c)
    elif fmt == 12:
        _length, _language, numGroups = struct.unpack(">LLL", data[base + 4:base + 16])
        p = base + 16
        for _ in range(numGroups):
            startChar, endChar, _startGid = struct.unpack(">LLL", data[p:p + 12]); p += 12
            for c in range(startChar, endChar + 1):
                cps.add(c)
    elif fmt == 6:
        _length, _language, first, count = struct.unpack(">HHHH", data[base + 2:base + 10])
        for i in range(count):
            cps.add(first + i)
    elif fmt == 0:
        for c in range(256):
            if data[base + 6 + c] != 0:
                cps.add(c)
    else:
        raise RuntimeError("unsupported cmap format %d" % fmt)
    return cps


def cp437(i):
    if i == 0:
        return " "
    if i < 32:
        return CP437_LOW[i]
    if i == 127:
        return "âŒ‚"
    return bytes([i]).decode("cp437")


def _render_char(font, ch, bits, glyphs, adv_to=None):
    adv = int(round(font.getlength(ch)))
    x0, y0, x1, y1 = font.getbbox(ch)
    if adv_to is not None:          # fallback glyph from another face: centre it in the cell of this font
        x0 += (adv_to - adv) // 2
        adv = adv_to
    w, h = max(0, x1 - x0), max(0, y1 - y0)
    if w == 0 or h == 0 or ch == " ":
        glyphs.append((len(bits), 0, 0, 0, 0, adv))
        return
    img = Image.new("L", (w, h), 0)
    ImageDraw.Draw(img).text((-x0, -y0), ch, font=font, fill=255)
    off = len(bits)
    bits += img.tobytes()
    glyphs.append((off, w, h, x0, y0, adv))


def render(name, fname, size, out, extended, charset=None):
    path = find_font(fname)
    font = ImageFont.truetype(path, size)
    ascent, descent = font.getmetrics()
    bits = bytearray()
    glyphs = []
    for code in range(256):
        ch = cp437(code)
        if charset is not None and (code == 0 or ch not in charset):
            glyphs.append((len(bits), 0, 0, 0, 0, 0))
            continue
        _render_char(font, ch, bits, glyphs)

    extra_cps = []
    if extended:
        cov = read_cmap(path)
        # WP-290: JetBrains Mono has no Turkish lira sign U+20BA: borrow it from Inter in the mono cell
        fb = None
        if "JetBrains" in fname:
            fb_path = find_font("Inter-Regular.ttf")
            fb = (ImageFont.truetype(fb_path, size), read_cmap(fb_path))
        extra_cps = [cp for cp in extra_codepoints()
                     if (cp in cov or (fb and cp in fb[1] and cp == 0x20BA)) and (charset is None or chr(cp) in charset)]
        for cp in extra_cps:
            if cp in cov:
                _render_char(font, chr(cp), bits, glyphs)
            else:
                _render_char(fb[0], chr(cp), bits, glyphs, adv_to=int(round(font.getlength("0"))))

    nglyphs = 256 + len(extra_cps)
    out.write(f"static const uint8_t {name}_bits[{max(1, len(bits))}] = {{\n")
    for i in range(0, max(1, len(bits)), 24):
        chunk = bits[i:i + 24] or b"\0"
        out.write("    " + ", ".join(str(b) for b in chunk) + ",\n")
    out.write("};\n\n")
    out.write(f"static const struct glyph {name}_glyphs[{nglyphs}] = {{\n")
    for off, w, h, bx, by, adv in glyphs:
        out.write(f"    {{ {off}, {w}, {h}, {bx}, {by}, {adv} }},\n")
    out.write("};\n\n")
    extra_ptr = "NULL"
    if extended:
        extra_ptr = f"{name}_extra"
        out.write(f"static const uint32_t {name}_extra[{max(1, len(extra_cps))}] = {{\n")
        for i in range(0, max(1, len(extra_cps)), 12):
            chunk = extra_cps[i:i + 12] or [0]
            out.write("    " + ", ".join(f"0x{cp:X}" for cp in chunk) + ",\n")
        out.write("};\n\n")
    out.write(f"const struct font {name} = {{ {size}, {ascent}, {descent}, {ascent + descent}, "
              f"{name}_glyphs, {name}_bits, {nglyphs}, {extra_ptr} }};\n\n")
    return len(bits) + len(extra_cps) * 4


def main():
    mode = sys.argv[1]
    out_path = sys.argv[2]
    if mode == "big":
        with open(out_path, "w", encoding="ascii", newline=chr(10)) as out:
            out.write("/* Generated by scripts/gen_fonts.py (Inter, OFL). Do not edit. */" + chr(10))
            out.write("#include <monis/gfx.h>" + chr(10) + "#include <stddef.h>" + chr(10) + chr(10))
            total = sum(render(n, p, sz, out, len(cs) > 20, cs) for n, p, sz, cs in BIG_FONTS)
        print(f"{out_path}: {len(BIG_FONTS)} fonts, {total // 1024} KiB of glyph data")
        return
    if mode == "ui":
        fonts, extended = UI_FONTS, True      # WP-290: Latin-1/Latin Ext-A/lira/euro in every UI size
    elif mode == "web":
        fonts, extended = WEB_FONTS, True
    else:
        sys.exit(f"unknown mode {mode!r} (expected 'ui' or 'web')")
    with open(out_path, "w", encoding="ascii", newline="\n") as out:
        out.write("/* Generated by scripts/gen_fonts.py from the DejaVu fonts (Bitstream Vera\n"
                  " * license: free to embed and redistribute). Do not edit. */\n")
        out.write("#include <monis/gfx.h>\n")
        out.write("#include <stddef.h>\n\n")
        total = sum(render(n, p, s, out, extended) for n, p, s in fonts)
    print(f"{out_path}: {len(fonts)} fonts, {total // 1024} KiB of glyph data")


if __name__ == "__main__":
    main()
