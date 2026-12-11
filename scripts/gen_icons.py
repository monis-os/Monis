#!/usr/bin/env python3
"""Draw the Monis "Rail" icon family and mouse cursors.

usage: gen_icons.py OUT.c PREVIEW.png

One monochrome line-glyph family: 2px strokes (at the 24px design grid),
round caps/joins, drawn at 4x supersample and downsampled with LANCZOS so
edges come out anti-aliased. Icons are plain alpha masks (0xAA______, RGB
ignored/white) -- the desktop tints them at draw time (text.dim idle,
text.hi hover, the app's accent when focused). No coloured app tiles.

Output is straight (non-premultiplied) 0xAARRGGBB (RGB = 0xFFFFFF).
"""
import math
import os
import sys
from PIL import Image, ImageDraw, ImageFilter

SS = 4
# Enum order must match include/monis/gfx.h's ICON_* enum exactly.
ICONS = [
    "terminal", "monitor", "editor", "calc", "snake", "info", "logo", "reboot", "power",
    "files", "settings", "browser", "folder", "file", "file_text", "app", "user", "network",
    "search", "close", "minimise", "maximise", "wifi0", "wifi1", "wifi2", "wifi3",
    "battery", "volume", "moon", "back", "forward", "reload", "home", "plus",
    "download", "image", "music", "trash", "palette", "apps", "clock", "access", "display",
    "list", "tiles", "up", "chip", "check", "sort",
    "mines", "cards", "tiles2048", "bluetooth", "plane",
]
# Actual rendered pixel sizes for slots ICON_48/ICON_40/ICON_32/ICON_16 (the
# enum slot names are historical; the Rail spec renders icons at 28/24/20 for
# the rail & command bar, 16 stays for tight legacy app layouts).
SIZES = [28, 24, 20, 16]
CURSOR_SIZE = 32
CURSORS = [("arrow", 4, 3), ("resize_h", 16, 16), ("resize_v", 16, 16),
           ("resize_nwse", 16, 16), ("resize_nesw", 16, 16), ("text", 16, 16),
           ("hand", 13, 3), ("move", 16, 16), ("wait", 16, 16)]

WHITE = (255, 255, 255, 255)
STROKE = 2.0   # design-space stroke width at the 24px grid


class Pen:
    """Draws in a 24x24 design space on a canvas of `size` pixels, supersampled."""

    def __init__(self, size):
        self.size = size
        self.px = size * SS
        self.k = self.px / 24.0
        self.img = Image.new("RGBA", (self.px, self.px), (0, 0, 0, 0))
        self.d = ImageDraw.Draw(self.img)

    def s(self, v):
        return v * self.k

    def pts(self, pts):
        return [(self.s(x), self.s(y)) for x, y in pts]

    def box(self, x0, y0, x1, y1):
        return [self.s(x0), self.s(y0), self.s(x1), self.s(y1)]

    def w(self, width=STROKE):
        return max(1, int(round(self.s(width))))

    def line(self, pts, width=STROKE):
        self.d.line(self.pts(pts), fill=WHITE, width=self.w(width), joint="curve")
        for x, y in (pts[0], pts[-1]):
            self.circle(x, y, width / 2)

    def circle(self, cx, cy, r, fill=WHITE, outline=None, width=STROKE):
        self.d.ellipse(self.box(cx - r, cy - r, cx + r, cy + r), fill=fill,
                        outline=outline, width=self.w(width) if outline else 0)

    def arc(self, cx, cy, r, start, end, width=STROKE):
        self.d.arc(self.box(cx - r, cy - r, cx + r, cy + r), start, end, fill=WHITE, width=self.w(width))
        for a in (start, end):
            rad = math.radians(a)
            self.circle(cx + r * math.cos(rad), cy + r * math.sin(rad), width / 2)

    def poly_outline(self, pts, width=STROKE, close=True):
        p = list(pts) + ([pts[0]] if close else [])
        self.d.line(self.pts(p), fill=WHITE, width=self.w(width), joint="curve")
        for x, y in pts:
            self.circle(x, y, width / 2)

    def rrect(self, x0, y0, x1, y1, r, width=STROKE, fill=None):
        self.d.rounded_rectangle(self.box(x0, y0, x1, y1), self.s(r), outline=None if fill else WHITE,
                                  fill=WHITE if fill else None, width=self.w(width) if not fill else 0)

    def fill_poly(self, pts):
        self.d.polygon(self.pts(pts), fill=WHITE)

    def done(self):
        return self.img.resize((self.size, self.size), Image.LANCZOS)


def draw_icon(name, size):
    p = Pen(size)
    if name == "logo":                                   # orbit: the Monis mark
        # docs/design/rail.md #1: "a crisp geometric mark -- a 2px amber
        # circle with a small solid amber dot orbiting at about 45deg".
        # A single circle (not two overlapping rings, which read as a
        # planet-and-ring/Saturn glyph) plus one orbiting dot.
        orbit_r = 7.5
        p.circle(12, 12, orbit_r, fill=None, outline=WHITE, width=2.0)
        ang = math.radians(45)
        dx, dy = 12 + orbit_r * math.cos(ang), 12 - orbit_r * math.sin(ang)
        p.circle(dx, dy, 2.0)
    elif name == "terminal":
        p.rrect(2.5, 4, 21.5, 20, 3, width=2.0)
        p.line([(6.2, 9.2), (10, 12), (6.2, 14.8)])
        p.line([(12.2, 14.8), (16.8, 14.8)])
    elif name == "browser":                               # globe
        p.circle(12, 12, 9, fill=None, outline=WHITE, width=2.0)
        p.d.ellipse(p.box(7.2, 3, 16.8, 21), outline=WHITE, width=p.w(2.0))
        p.line([(3, 12), (21, 12)])
    elif name == "files":
        p.poly_outline([(3, 6), (9.5, 6), (11.5, 8.5), (21, 8.5), (21, 19), (3, 19)])
    elif name == "editor":                                # note
        p.poly_outline([(5, 3), (15, 3), (19, 7), (19, 21), (5, 21)])
        p.line([(15, 3), (15, 7), (19, 7)])
        p.line([(8, 12), (16, 12)])
        p.line([(8, 16), (14, 16)])
    elif name == "calc":
        p.rrect(4, 2.5, 20, 21.5, 3, width=2.0)
        p.line([(6.5, 6.5), (17.5, 6.5)])
        for r in range(3):
            for c in range(3):
                cx, cy = 7.6 + c * 4.4, 11.6 + r * 4.0
                p.circle(cx, cy, 1.05)
    elif name == "snake":
        p.line([(4, 18), (4, 8), (10, 8), (10, 16), (17, 16)])
        p.circle(19.4, 16, 2.4, fill=None, outline=WHITE, width=2.0)
    elif name == "mines":                                  # mine: ring with spikes
        p.circle(12, 12, 5.2, fill=None, outline=WHITE, width=2.0)
        for a in range(0, 360, 45):
            r0, r1 = 7.4, 10.3
            ca, sa = math.cos(math.radians(a)), math.sin(math.radians(a))
            p.line([(12 + r0 * ca, 12 + r0 * sa), (12 + r1 * ca, 12 + r1 * sa)])
        p.circle(10.4, 10.4, 1.0)
    elif name == "cards":                                  # two playing cards
        p.poly_outline([(3.5, 19), (3.5, 6.5), (6, 4.2), (12.5, 4.2)], close=False)
        p.rrect(8.5, 7.5, 20.5, 21, 2.6, width=2.0)
        p.poly_outline([(14.5, 11.8), (17, 14.6), (14.5, 17.4), (12, 14.6)], width=1.6)
    elif name == "tiles2048":                              # 2x2 tiles, one filled
        p.rrect(3, 3, 21, 21, 3.5, width=2.0)
        p.line([(12, 3.5), (12, 20.5)], width=1.6)
        p.line([(3.5, 12), (20.5, 12)], width=1.6)
        p.fill_poly([(5.6, 5.6), (9.6, 5.6), (9.6, 9.6), (5.6, 9.6)])
        p.fill_poly([(14.4, 14.4), (18.4, 14.4), (18.4, 18.4), (14.4, 18.4)])
    elif name == "info":
        p.circle(12, 12, 9, fill=None, outline=WHITE, width=2.0)
        p.circle(12, 7.6, 1.05)
        p.line([(12, 10.8), (12, 16.8)])
    elif name == "monitor":                                # pulse
        p.rrect(2.5, 4.5, 21.5, 17.5, 3, width=2.0)
        p.line([(5, 13), (8.5, 13), (10.3, 8), (13, 17.5), (15, 10), (16.4, 13), (19, 13)])
    elif name == "settings":                               # sliders
        for i, y in enumerate((6, 12, 18)):
            p.line([(3.5, y), (20.5, y)])
            cx = (8, 16, 11)[i]
            p.circle(cx, y, 2.1, fill=WHITE, outline=None)
            p.circle(cx, y, 2.1, fill=None, outline=WHITE, width=1.6)
    elif name == "reboot":
        p.arc(12, 12, 7.5, 40, 320, width=2.0)
        p.fill_poly([(19.6, 6.2), (16.3, 5.3), (17.9, 8.9)])
    elif name == "power":
        p.arc(12, 12.5, 7.5, -60, 240, width=2.0)
        p.line([(12, 4), (12, 12)])
    elif name == "folder":
        p.poly_outline([(3, 6), (9.5, 6), (11.5, 8.5), (21, 8.5), (21, 19), (3, 19)])
    elif name == "file":
        p.poly_outline([(6, 3), (15, 3), (18.5, 6.5), (18.5, 21), (6, 21)])
        p.line([(15, 3), (15, 6.5), (18.5, 6.5)])
    elif name == "file_text":
        p.poly_outline([(6, 3), (15, 3), (18.5, 6.5), (18.5, 21), (6, 21)])
        p.line([(15, 3), (15, 6.5), (18.5, 6.5)])
        for y in (11, 14.5, 18):
            p.line([(8.6, y), (16 if y != 18 else 13, y)], width=1.4)
    elif name == "app":
        p.poly_outline([(12, 3), (21, 12), (12, 21), (3, 12)])
    elif name == "user":
        p.circle(12, 8.4, 3.6, fill=None, outline=WHITE, width=2.0)
        p.d.arc(p.box(4, 12, 20, 28), 195, 345, fill=WHITE, width=p.w(2.0))
    elif name == "network":
        for r in (4.5, 8.5, 12.5):
            p.arc(12, 19, r, 222, 318, width=2.0)
        p.circle(12, 19, 1.3)
    elif name == "search":
        p.circle(10.5, 10.5, 6.5, fill=None, outline=WHITE, width=2.0)
        p.line([(15.3, 15.3), (20, 20)])
    elif name == "close":
        p.line([(6, 6), (18, 18)])
        p.line([(18, 6), (6, 18)])
    elif name == "minimise":
        p.line([(6, 12), (18, 12)])
    elif name == "maximise":
        p.rrect(5, 5, 19, 19, 2, width=2.0)
    elif name == "back":
        p.line([(15, 5), (7, 12), (15, 19)])
    elif name == "forward":
        p.line([(9, 5), (17, 12), (9, 19)])
    elif name == "reload":
        p.arc(12, 12, 7, -200, 160, width=2.0)
        p.fill_poly([(18.6, 5.8), (19.6, 9.4), (15.9, 8.4)])
    elif name == "home":
        p.line([(4, 12), (12, 4.5), (20, 12)])
        p.poly_outline([(6.5, 10.5), (17.5, 10.5), (17.5, 20), (6.5, 20)])
    elif name == "plus":
        p.line([(12, 5), (12, 19)])
        p.line([(5, 12), (19, 12)])
    elif name == "moon":
        p.d.pieslice(p.box(3, 3, 21, 21), 0, 360, fill=WHITE)
        cut = Image.new("L", p.img.size, 0)
        ImageDraw.Draw(cut).ellipse(p.box(7.5, 1.5, 23.5, 17.5), fill=255)
        a = p.img.split()[3]
        a = Image.composite(Image.new("L", a.size, 0), a, cut)
        p.img.putalpha(a)
    elif name == "volume":
        p.poly_outline([(3, 9.5), (7.5, 9.5), (12.5, 5), (12.5, 19), (7.5, 14.5), (3, 14.5)])
        p.arc(15.5, 12, 4, -50, 50, width=1.8)
        p.arc(15.5, 12, 7, -50, 50, width=1.8)
    elif name.startswith("wifi"):
        level = int(name[-1])                      # 0..3 active arcs (outermost = strongest)
        for i, r in enumerate((5, 9.5, 14)):
            width = 2.2 if i < level else 1.1
            p.arc(12, 19, r, 225, 315, width=width)
        p.circle(12, 19, 1.4, fill=WHITE if level > 0 else None, outline=None if level > 0 else WHITE,
                 width=1.4)
    elif name == "download":
        p.line([(12, 4), (12, 15)])
        p.line([(7, 10.5), (12, 15.5), (17, 10.5)])
        p.line([(5, 19.5), (19, 19.5)])
    elif name == "image":
        p.rrect(3.5, 5, 20.5, 19, 2.5, width=2.0)
        p.circle(9, 10, 1.6)
        p.line([(4.5, 17), (10, 12.5), (13.5, 15.5), (16.5, 13), (19.5, 16)], 1.8)
    elif name == "music":
        p.line([(9.5, 17), (9.5, 5.5), (18.5, 4)])
        p.line([(18.5, 4), (18.5, 15.5)])
        p.circle(7.2, 17.4, 2.5, fill=None, outline=WHITE, width=2.0)
        p.circle(16.2, 15.8, 2.5, fill=None, outline=WHITE, width=2.0)
    elif name == "trash":
        p.line([(4.5, 7), (19.5, 7)])
        p.line([(9.5, 7), (9.5, 4.5), (14.5, 4.5), (14.5, 7)])
        p.poly_outline([(6.5, 7), (7.5, 20), (16.5, 20), (17.5, 7)], close=False)
        p.line([(10.3, 10.5), (10.6, 16.5)], 1.6)
        p.line([(13.7, 10.5), (13.4, 16.5)], 1.6)
    elif name == "palette":
        p.circle(12, 12, 9, fill=None, outline=WHITE, width=2.0)
        for cx, cy in ((8, 9.5), (12, 7.2), (16, 9.5)):
            p.circle(cx, cy, 1.25)
        p.circle(15, 15.5, 2.2, fill=None, outline=WHITE, width=1.8)
    elif name == "apps":
        for cx in (4.5, 13.5):
            for cy in (4.5, 13.5):
                p.rrect(cx, cy, cx + 6, cy + 6, 1.6, width=2.0)
    elif name == "clock":
        p.circle(12, 12, 9, fill=None, outline=WHITE, width=2.0)
        p.line([(12, 6.5), (12, 12), (16, 14.5)])
    elif name == "access":
        p.circle(12, 12, 9, fill=None, outline=WHITE, width=2.0)
        p.circle(12, 7.6, 1.3)
        p.line([(7, 10.4), (12, 11.4), (17, 10.4)], 1.8)
        p.line([(12, 11.4), (12, 15)], 1.8)
        p.line([(12, 15), (9.6, 19)], 1.8)
        p.line([(12, 15), (14.4, 19)], 1.8)
    elif name == "display":
        p.rrect(2.5, 4, 21.5, 16.5, 2.5, width=2.0)
        p.line([(8.5, 20), (15.5, 20)])
        p.line([(12, 16.5), (12, 20)])
    elif name == "list":
        for y in (7, 12, 17):
            p.line([(4, y), (6, y)], 2.4)
            p.line([(9, y), (20, y)])
    elif name == "tiles":
        for cx in (4, 13.5):
            for cy in (4, 13.5):
                p.rrect(cx, cy, cx + 6.5, cy + 6.5, 1.4, width=2.0)
    elif name == "up":
        p.line([(5, 15), (12, 8), (19, 15)])
    elif name == "chip":
        p.rrect(6, 6, 18, 18, 2, width=2.0)
        for v in (9.5, 14.5):
            p.line([(v, 2.5), (v, 6)], 1.6)
            p.line([(v, 18), (v, 21.5)], 1.6)
            p.line([(2.5, v), (6, v)], 1.6)
            p.line([(18, v), (21.5, v)], 1.6)
    elif name == "check":
        p.line([(5, 12.5), (10, 17.5), (19, 7)], 2.4)
    elif name == "sort":
        p.fill_poly([(12, 6), (16.5, 11.5), (7.5, 11.5)])
    elif name == "bluetooth":
        p.line([(6.5, 7.5), (17, 16.5), (12, 21), (12, 3), (17, 7.5), (6.5, 16.5)], 1.9)
    elif name == "plane":
        p.poly_outline([(12, 2.5), (13.6, 4.2), (13.6, 9.6), (21, 14), (21, 16.2), (13.6, 13.6),
                        (13.6, 18.4), (16, 20), (16, 21.5), (12, 20.4), (8, 21.5), (8, 20),
                        (10.4, 18.4), (10.4, 13.6), (3, 16.2), (3, 14), (10.4, 9.6), (10.4, 4.2)], 1.8)
    elif name == "battery":
        p.rrect(3, 7, 19, 17, 2.5, width=2.0)
        p.d.rectangle(p.box(19.5, 10.5, 21.5, 13.5), fill=WHITE)
        p.d.rectangle(p.box(5.2, 9.2, 12, 14.8), fill=WHITE)
    return p.done()


def rr_mask(d, k, x0, y0, x1, y1, r):
    d.rounded_rectangle([x0 * k, y0 * k, x1 * k, y1 * k], r * k, fill=255)


def cursor_mask(name, k, frame=0):
    """White silhouette of a cursor on a 32-unit design grid (k px per unit)."""
    S = CURSOR_SIZE
    m = Image.new("L", (S * k, S * k), 0)
    d = ImageDraw.Draw(m)
    P = lambda pts: [(x * k, y * k) for x, y in pts]
    if name == "arrow":
        d.polygon(P([(4, 3), (4, 24.5), (9.4, 19.4), (13.2, 28), (17.2, 26.2), (13.4, 17.8), (20.8, 17.8)]), fill=255)
    elif name == "text":
        d.rectangle([14.8 * k, 5 * k, 17.2 * k, 27 * k], fill=255)
        d.rectangle([11 * k, 4 * k, 21 * k, 6.4 * k], fill=255)
        d.rectangle([11 * k, 25.6 * k, 21 * k, 28 * k], fill=255)
    elif name == "hand":
        rr_mask(d, k, 11.2, 3, 15.8, 17, 2.3)       # index finger
        rr_mask(d, k, 15.8, 11, 19.6, 19, 1.9)      # middle
        rr_mask(d, k, 19.6, 12.2, 23.4, 20, 1.9)    # ring
        rr_mask(d, k, 23.4, 13.8, 27.2, 21, 1.9)    # little
        rr_mask(d, k, 10.6, 14.5, 27.2, 27.5, 5)    # palm
        d.polygon(P([(11.5, 17), (7.8, 13.2), (5.8, 15), (9.6, 23.5)]), fill=255)   # thumb
    elif name == "move":
        d.rectangle([14.6 * k, 6 * k, 17.4 * k, 26 * k], fill=255)
        d.rectangle([6 * k, 14.6 * k, 26 * k, 17.4 * k], fill=255)
        for pts in ([(16, 1.5), (11, 8), (21, 8)], [(16, 30.5), (11, 24), (21, 24)],
                    [(1.5, 16), (8, 11), (8, 21)], [(30.5, 16), (24, 11), (24, 21)]):
            d.polygon(P(pts), fill=255)
    elif name == "wait":
        r = 8.6
        box = [(16 - r) * k, (16 - r) * k, (16 + r) * k, (16 + r) * k]
        d.arc(box, frame * 45, frame * 45 + 270, fill=255, width=int(3.2 * k))
        for a in (frame * 45, frame * 45 + 270):
            cx, cy = 16 + r * math.cos(math.radians(a)), 16 + r * math.sin(math.radians(a))
            d.ellipse([(cx - 1.6) * k, (cy - 1.6) * k, (cx + 1.6) * k, (cy + 1.6) * k], fill=255)
    else:                                              # resize arrows (double-headed)
        d.rectangle([6 * k, 14.7 * k, 26 * k, 17.3 * k], fill=255)
        d.polygon(P([(1.5, 16), (9, 9.2), (9, 22.8)]), fill=255)
        d.polygon(P([(30.5, 16), (23, 9.2), (23, 22.8)]), fill=255)
        angle = {"resize_h": 0, "resize_v": 90, "resize_nwse": -45, "resize_nesw": 45}[name]
        m = m.rotate(angle, resample=Image.BICUBIC)
    return m


def draw_cursor(name, frame=0):
    k = SS
    S = CURSOR_SIZE
    mask = cursor_mask(name, k, frame)
    ol = mask.filter(ImageFilter.MaxFilter(2 * int(1.25 * k) + 1))      # soft dark outline (~1.25 units)
    shadow = ol.point(lambda v: v * 95 // 255).filter(ImageFilter.GaussianBlur(1.6 * k))
    out = Image.new("RGBA", mask.size, (0, 0, 0, 0))
    sh = Image.new("RGBA", mask.size, (0, 0, 0, 255))
    sh.putalpha(shadow)
    out.alpha_composite(sh, (int(0.8 * k), int(1.4 * k)))
    dark = Image.new("RGBA", mask.size, (0x12, 0x13, 0x16, 255))
    dark.putalpha(ol)
    out.alpha_composite(dark)
    white = Image.new("RGBA", mask.size, (255, 255, 255, 255))
    white.putalpha(mask)
    out.alpha_composite(white)
    if name == "hand":                                      # finger separators
        dl = ImageDraw.Draw(out)
        for x, y0, y1 in ((15.8, 12.5, 18), (19.6, 14, 19), (23.4, 15.5, 20)):
            dl.line([(x * k, y0 * k), (x * k, y1 * k)], fill=(0x30, 0x32, 0x38, 255), width=max(1, int(0.7 * k)))
    return out.resize((S, S), Image.LANCZOS)


def argb(img):
    out = []
    for r, g, b, a in img.getdata():
        out.append((a << 24) | (r << 16) | (g << 8) | b)
    return out


def write_array(f, name, vals):
    f.write(f"static const uint32_t {name}[{len(vals)}] = {{\n")
    for i in range(0, len(vals), 8):
        f.write("    " + ", ".join(f"0x{v:08X}" for v in vals[i:i + 8]) + ",\n")
    f.write("};\n\n")


APP_ICON_SRC = [   # (rail app ids, PNG) found at build time; missing files are skipped
    (["firefox", "firefox-esr", "org.mozilla.firefox"], "third_party/firefox-esr/browser/chrome/icons/default/default128.png"),
    (["prismlauncher", "Prism Launcher", "minecraft"], "scripts/prism_icon.png"),
]


def scan_hicolor():
    """Linux apps: usr/share/icons/hicolor/*/apps/<id>.png of the sysroot (WP-232). Largest size wins."""
    import glob
    out = {}
    for p in sorted(glob.glob("third_party/linux-sysroot/usr/share/icons/hicolor/*/apps/*.png")):
        out[os.path.splitext(os.path.basename(p))[0]] = p
    return out


def write_app_icons(f):
    """Colour app icons, 4 slots like icons[] (28/24/20/16), downscaled with Lanczos."""
    entries = [(ids, p) for ids, p in APP_ICON_SRC if os.path.exists(p)]
    known = {i for ids, _ in entries for i in ids}
    for i, p in list(scan_hicolor().items())[:24]:
        if i not in known:
            entries.append(([i], p))
    rows = []
    for n, (ids, p) in enumerate(entries):
        src = Image.open(p).convert("RGBA")
        for s in SIZES:
            write_array(f, f"capp_{n}_{s}", argb(src.resize((s, s), Image.LANCZOS)))
        for i in ids:
            rows.append((i, n))
    f.write("const struct app_icon app_icons[] = {\n")
    for i, n in rows:
        slots = ", ".join("{ %d, %d, 0, 0, capp_%d_%d }" % (s, s, n, s) for s in SIZES)
        f.write('    { "%s", { %s } },\n' % (i, slots))
    f.write("    { 0 }\n};\n")
    f.write("const int app_icons_n = %d;\n\n" % len(rows))


def main():
    out_path, preview_path = sys.argv[1], sys.argv[2]
    preview = Image.new("RGBA", (len(ICONS) * 52 + 8, 52 * len(SIZES) + 220), (24, 26, 32, 255))
    preview_y = {28: 8, 24: 64, 20: 116, 16: 152}
    with open(out_path, "w", encoding="ascii", newline="\n") as f:
        f.write("/* Generated by scripts/gen_icons.py. Do not edit. */\n#include <monis/gfx.h>\n\n")
        for i, name in enumerate(ICONS):
            for size in SIZES:
                img = draw_icon(name, size)
                write_array(f, f"icon_{name}_{size}", argb(img))
                preview.alpha_composite(img, (8 + i * 52 + (28 - size) // 2, preview_y.get(size, 8)))
        f.write(f"const struct image icons[ICON_COUNT][{len(SIZES)}] = {{\n")
        for name in ICONS:
            f.write("    { " + ", ".join(f"{{ {s}, {s}, 0, 0, icon_{name}_{s} }}" for s in SIZES) + " },\n")
        f.write("};\n\n")
        write_app_icons(f)
        for j, (name, hx, hy) in enumerate(CURSORS):
            if name == "wait":
                for fr in range(8):
                    img = draw_cursor(name, fr)
                    write_array(f, f"cursor_wait_{fr}", argb(img))
                    preview.alpha_composite(img, (8 + fr * 34, 330))
                continue
            img = draw_cursor(name)
            write_array(f, f"cursor_{name}", argb(img))
            preview.alpha_composite(img, (8 + j * 34, 290))
        f.write("const struct image cursors[CURSOR_COUNT] = {\n")
        for name, hx, hy in CURSORS:
            ref = "cursor_wait_0" if name == "wait" else f"cursor_{name}"
            f.write(f"    {{ {CURSOR_SIZE}, {CURSOR_SIZE}, {hx}, {hy}, {ref} }},\n")
        f.write("};\n")
        f.write("const struct image cursor_wait_frames[8] = {\n")
        for fr in range(8):
            f.write(f"    {{ {CURSOR_SIZE}, {CURSOR_SIZE}, 16, 16, cursor_wait_{fr} }},\n")
        f.write("};\n")
    preview.save(preview_path)
    print(f"{out_path}: {len(ICONS)} icons x {len(SIZES)} sizes, {len(CURSORS)} cursors")


if __name__ == "__main__":
    main()
