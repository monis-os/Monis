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
import sys
from PIL import Image, ImageDraw, ImageFilter

SS = 4
# Enum order must match include/monis/gfx.h's ICON_* enum exactly.
ICONS = [
    "terminal", "monitor", "editor", "calc", "snake", "info", "logo", "reboot", "power",
    "files", "settings", "browser", "folder", "file", "file_text", "app", "user", "network",
    "search", "close", "minimise", "maximise", "wifi0", "wifi1", "wifi2", "wifi3",
    "battery", "volume", "moon", "back", "forward", "reload", "home", "plus",
]
# Actual rendered pixel sizes for slots ICON_48/ICON_40/ICON_32/ICON_16 (the
# enum slot names are historical; the Rail spec renders icons at 28/24/20 for
# the rail & command bar, 16 stays for tight legacy app layouts).
SIZES = [28, 24, 20, 16]
CURSORS = [("arrow", 1, 1), ("resize_h", 12, 12), ("resize_v", 12, 12),
           ("resize_nwse", 12, 12), ("resize_nesw", 12, 12), ("text", 12, 12)]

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
    elif name == "battery":
        p.rrect(3, 7, 19, 17, 2.5, width=2.0)
        p.d.rectangle(p.box(19.5, 10.5, 21.5, 13.5), fill=WHITE)
        p.d.rectangle(p.box(5.2, 9.2, 12, 14.8), fill=WHITE)
    return p.done()


def double_arrow(p):
    p.line([(5, 12), (19, 12)], 2.2)
    p.fill_poly([(2, 12), (7, 7), (7, 17)])
    p.fill_poly([(22, 12), (17, 7), (17, 17)])


def draw_cursor(name):
    size = 24
    img = Image.new("RGBA", (size * SS, size * SS), (0, 0, 0, 0))
    p = Pen(size)
    p.k = size * SS / 24.0
    p.img, p.d = img, ImageDraw.Draw(img)
    black = (0, 0, 0, 255)
    if name == "arrow":
        shape = [(1, 1), (1, 18), (5.5, 14), (8.6, 21), (11.2, 19.9), (8.2, 13.2), (14, 13.2)]
        p.d.polygon(p.pts(shape), fill=black, outline=WHITE, width=int(p.s(1.4)))
    elif name == "text":
        for pts in ([(12, 3), (12, 21)], [(8.5, 3), (15.5, 3)], [(8.5, 21), (15.5, 21)]):
            p.d.line(p.pts(pts), fill=WHITE, width=int(p.s(3.6)))
        for pts in ([(12, 3), (12, 21)], [(8.5, 3), (15.5, 3)], [(8.5, 21), (15.5, 21)]):
            p.d.line(p.pts(pts), fill=black, width=int(p.s(1.6)))
    else:
        layer = Image.new("RGBA", img.size, (0, 0, 0, 0))
        q = Pen(size)
        q.k, q.img, q.d = p.k, layer, ImageDraw.Draw(layer)
        double_arrow(q)
        outline = layer.getchannel("A").filter(ImageFilter.MaxFilter(int(p.s(1.4)) * 2 + 1))
        white = Image.new("RGBA", img.size, WHITE)
        white.putalpha(outline)
        white.alpha_composite(layer)
        angle = {"resize_h": 0, "resize_v": 90, "resize_nwse": -45, "resize_nesw": 45}[name]
        img = white.rotate(angle, resample=Image.BICUBIC)
    shadow = Image.new("RGBA", img.size, (0, 0, 0, 0))
    sa = img.getchannel("A").point(lambda v: v * 70 // 255).filter(ImageFilter.GaussianBlur(p.s(1.2)))
    shadow.putalpha(sa)
    out = Image.new("RGBA", img.size, (0, 0, 0, 0))
    out.alpha_composite(shadow, (int(p.s(1)), int(p.s(1.5))))
    out.alpha_composite(img)
    return out.resize((size, size), Image.LANCZOS)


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


def main():
    out_path, preview_path = sys.argv[1], sys.argv[2]
    preview = Image.new("RGBA", (len(ICONS) * 52 + 8, 52 * len(SIZES) + 8), (24, 26, 32, 255))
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
        for j, (name, hx, hy) in enumerate(CURSORS):
            img = draw_cursor(name)
            write_array(f, f"cursor_{name}", argb(img))
            preview.alpha_composite(img, (8 + j * 32, 124 + 0))
        f.write("const struct image cursors[CURSOR_COUNT] = {\n")
        for name, hx, hy in CURSORS:
            f.write(f"    {{ 24, 24, {hx}, {hy}, cursor_{name} }},\n")
        f.write("};\n")
    preview.save(preview_path)
    print(f"{out_path}: {len(ICONS)} icons x {len(SIZES)} sizes, {len(CURSORS)} cursors")


if __name__ == "__main__":
    main()
