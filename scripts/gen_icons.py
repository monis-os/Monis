#!/usr/bin/env python3
"""Draw the icons and mouse cursors of the Monis desktop.

usage: gen_icons.py OUT.c PREVIEW.png

Every image is drawn at 4x its size and scaled down with LANCZOS, so edges
come out anti-aliased. Output is straight (non-premultiplied) 0xAARRGGBB.
"""
import math
import sys
from PIL import Image, ImageDraw, ImageFilter

SS = 4
ICONS = ["terminal", "monitor", "editor", "calc", "snake", "info", "logo", "reboot", "power",
         "files", "settings", "browser", "folder", "file", "file_text", "app", "user", "network"]
SIZES = [48, 40, 32, 16]
CURSORS = [("arrow", 1, 1), ("resize_h", 12, 12), ("resize_v", 12, 12),
           ("resize_nwse", 12, 12), ("resize_nesw", 12, 12), ("text", 12, 12)]


def hexc(s, a=255):
    s = s.lstrip("#")
    return (int(s[0:2], 16), int(s[2:4], 16), int(s[4:6], 16), a)


class Pen:
    """Draws in a 48x48 design space on a canvas of `size` pixels, supersampled."""

    def __init__(self, size):
        self.size = size
        self.px = size * SS
        self.k = self.px / 48.0
        self.img = Image.new("RGBA", (self.px, self.px), (0, 0, 0, 0))
        self.d = ImageDraw.Draw(self.img)

    def s(self, v):
        return v * self.k

    def pts(self, pts):
        return [(self.s(x), self.s(y)) for x, y in pts]

    def box(self, x0, y0, x1, y1):
        return [self.s(x0), self.s(y0), self.s(x1), self.s(y1)]

    def gradient_shape(self, draw_mask, top, bottom):
        mask = Image.new("L", self.img.size, 0)
        draw_mask(ImageDraw.Draw(mask))
        grad = Image.new("RGBA", self.img.size)
        gd = ImageDraw.Draw(grad)
        t, b = hexc(top), hexc(bottom)
        for y in range(self.px):
            f = y / max(1, self.px - 1)
            gd.line([(0, y), (self.px, y)], fill=tuple(int(t[i] + (b[i] - t[i]) * f) for i in range(4)))
        self.img.paste(grad, (0, 0), mask)

    def app_square(self, top, bottom):
        r = self.s(10.5)
        self.gradient_shape(lambda m: m.rounded_rectangle(self.box(2, 2, 46, 46), r, fill=255), top, bottom)
        # soft highlight on the upper edge
        hl = Image.new("L", self.img.size, 0)
        ImageDraw.Draw(hl).rounded_rectangle(self.box(2, 2, 46, 46), r, outline=70, width=max(1, int(self.s(1))))
        shade = Image.new("RGBA", self.img.size, (255, 255, 255, 0))
        cut = Image.new("L", self.img.size, 0)
        ImageDraw.Draw(cut).rectangle(self.box(0, 0, 48, 20), fill=255)
        hl = Image.composite(hl, Image.new("L", self.img.size, 0), cut)
        shade.putalpha(hl)
        self.img.alpha_composite(shade)

    def circle(self, cx, cy, r, fill=None, outline=None, width=1.0):
        self.d.ellipse(self.box(cx - r, cy - r, cx + r, cy + r), fill=fill, outline=outline,
                       width=max(1, int(self.s(width))) if outline else 0)

    def gradient_circle(self, cx, cy, r, top, bottom):
        self.gradient_shape(lambda m: m.ellipse(self.box(cx - r, cy - r, cx + r, cy + r), fill=255), top, bottom)

    def line(self, pts, color, width, joint="curve"):
        self.d.line(self.pts(pts), fill=color, width=max(1, int(self.s(width))), joint=joint)
        # round caps
        for x, y in (pts[0], pts[-1]):
            self.circle(x, y, width / 2, fill=color)

    def arc(self, cx, cy, r, start, end, color, width):
        self.d.arc(self.box(cx - r, cy - r, cx + r, cy + r), start, end, fill=color,
                   width=max(1, int(self.s(width))))

    def poly(self, pts, fill):
        self.d.polygon(self.pts(pts), fill=fill)

    def rrect(self, x0, y0, x1, y1, r, fill=None, outline=None, width=1.0):
        self.d.rounded_rectangle(self.box(x0, y0, x1, y1), self.s(r), fill=fill, outline=outline,
                                 width=max(1, int(self.s(width))) if outline else 0)

    def done(self):
        return self.img.resize((self.size, self.size), Image.LANCZOS)


WHITE = (255, 255, 255, 255)


def page(p, lines):
    p.poly([(12, 6), (29, 6), (37, 14), (37, 42), (12, 42)], hexc("#FAFAFA"))
    p.d.line(p.pts([(12, 6), (29, 6), (37, 14), (37, 42), (12, 42), (12, 6)]), fill=hexc("#9AA0A6"),
             width=max(1, int(p.s(1.2))), joint="curve")
    p.poly([(29, 6), (29, 14), (37, 14)], hexc("#D1D5DB"))
    if lines:
        for y in (20, 25, 30, 35):
            p.line([(17, y), (32 if y != 35 else 26, y)], hexc("#9CA3AF"), 1.6)


def folder(p, x0=6, y0=11, x1=42, y1=39):
    p.rrect(x0, y0, x0 + 15, y0 + 8, 2.5, fill=hexc("#F59E0B"))
    p.rrect(x0, y0 + 4, x1, y1, 3, fill=hexc("#FBBF24"))
    p.rrect(x0, y0 + 9, x1, y1, 3, fill=hexc("#FCD34D"))


def draw_icon(name, size):
    p = Pen(size)
    if name == "terminal":
        p.app_square("#3B4252", "#1B1F27")
        p.line([(13, 17), (21, 24), (13, 31)], hexc("#8AE234"), 3.4)
        p.line([(25, 31), (35, 31)], hexc("#8AE234"), 3.4)
    elif name == "monitor":
        p.app_square("#1E3A5F", "#0B1626")
        for i, h in enumerate((8, 14, 11)):
            p.rrect(11 + i * 8, 38 - h, 16 + i * 8, 38, 1, fill=hexc("#5C7CFA", 170))
        pts = [(9, 30), (16, 22), (23, 27), (30, 14), (39, 19)]
        p.line(pts, hexc("#34E2E2"), 2.6)
        for x, y in pts[1:-1]:
            p.circle(x, y, 2.2, fill=hexc("#34E2E2"))
    elif name == "editor":
        p.app_square("#60A5FA", "#2563EB")
        p.poly([(14, 9), (29, 9), (35, 15), (35, 40), (14, 40)], hexc("#FFFFFF"))
        p.poly([(29, 9), (29, 15), (35, 15)], hexc("#BFDBFE"))
        for y in (20, 25, 30, 35):
            p.line([(18, y), (31 if y % 10 else 27, y)], hexc("#3B82F6"), 1.8)
    elif name == "calc":
        p.app_square("#FB923C", "#EA580C")
        p.rrect(12, 9, 36, 17, 2, fill=hexc("#FFFFFF", 235))
        for r in range(3):
            for c in range(3):
                p.rrect(12 + c * 9, 21 + r * 7.5, 18 + c * 9, 26 + r * 7.5, 1.3, fill=hexc("#FFFFFF", 225))
    elif name == "snake":
        p.app_square("#4ADE80", "#16A34A")
        p.line([(12, 34), (12, 14), (24, 14), (24, 26), (36, 26), (36, 34)], hexc("#14532D"), 5)
        p.circle(36, 34, 3.4, fill=hexc("#14532D"))
        p.circle(33, 13, 4.2, fill=hexc("#EF4444"))
        p.line([(33, 9), (35, 6)], hexc("#166534"), 1.6)
    elif name == "info":
        p.gradient_circle(24, 24, 21, "#60A5FA", "#2563EB")
        p.circle(24, 15, 3.2, fill=WHITE)
        p.rrect(21.3, 21, 26.7, 36, 2, fill=WHITE)
    elif name == "logo":
        # a clean, modern mark instead of a literal "M": an orbit ring with a
        # small satellite dot, on the accent gradient.
        p.app_square("#60A5FA", "#2563EB")
        p.circle(24, 24, 10.5, outline=WHITE, width=3.4)
        p.circle(32, 16, 3.6, fill=WHITE)
    elif name == "reboot":
        p.gradient_circle(24, 24, 21, "#FBBF24", "#D97706")
        p.arc(24, 25, 11, 300, 230, WHITE, 3.6)
        a = math.radians(300)
        ex, ey = 24 + 11 * math.cos(a), 25 + 11 * math.sin(a)
        p.poly([(ex + 5, ey - 1), (ex - 3, ey - 5), (ex - 1, ey + 4)], WHITE)
    elif name == "power":
        p.gradient_circle(24, 24, 21, "#F87171", "#DC2626")
        p.arc(24, 26, 11, -50, 230, WHITE, 3.6)
        p.line([(24, 11), (24, 24)], WHITE, 3.6)
    elif name == "files":
        p.app_square("#3B82F6", "#1D4ED8")
        folder(p, 9, 13, 39, 37)
    elif name == "settings":
        p.app_square("#64748B", "#334155")
        for i in range(8):
            a = math.radians(i * 45)
            cx, cy = 24 + 13 * math.cos(a), 24 + 13 * math.sin(a)
            p.circle(cx, cy, 4, fill=hexc("#E5E7EB"))
        p.circle(24, 24, 12.5, fill=hexc("#E5E7EB"))
        p.circle(24, 24, 5.5, fill=hexc("#475569"))
    elif name == "browser":
        p.app_square("#E0F2FE", "#BAE6FD")
        p.circle(24, 24, 14, fill=hexc("#3B82F6"))
        blue = hexc("#DBEAFE")
        p.d.ellipse(p.box(18, 10, 30, 38), outline=blue, width=max(1, int(p.s(1.8))))
        p.line([(24, 10), (24, 38)], blue, 1.8)
        p.line([(10.5, 24), (37.5, 24)], blue, 1.8)
        p.line([(13, 17), (35, 17)], blue, 1.6)
        p.line([(13, 31), (35, 31)], blue, 1.6)
    elif name == "folder":
        folder(p)
    elif name == "file":
        page(p, False)
    elif name == "file_text":
        page(p, True)
    elif name == "app":
        p.app_square("#A78BFA", "#7C3AED")
        p.poly([(24, 12), (36, 24), (24, 36), (12, 24)], WHITE)
    elif name == "user":
        p.gradient_circle(24, 24, 21, "#9CA3AF", "#6B7280")
        p.circle(24, 19, 7, fill=hexc("#F3F4F6"))
        p.d.pieslice(p.box(10, 28, 38, 56), 180, 360, fill=hexc("#F3F4F6"))
        ring = Image.new("L", p.img.size, 0)
        ImageDraw.Draw(ring).ellipse(p.box(3, 3, 45, 45), fill=255)
        alpha = Image.composite(p.img.getchannel("A"), Image.new("L", p.img.size, 0), ring)
        p.img.putalpha(alpha)
    elif name == "network":
        for r in (8, 15, 22):
            p.arc(24, 38, r, 225, 315, WHITE, 3.6)
        p.circle(24, 38, 2.8, fill=WHITE)
    return p.done()


def double_arrow(p):
    p.line([(5, 12), (19, 12)], (0, 0, 0, 255), 2.2)
    p.poly([(2, 12), (7, 7), (7, 17)], (0, 0, 0, 255))
    p.poly([(22, 12), (17, 7), (17, 17)], (0, 0, 0, 255))


def draw_cursor(name):
    size = 24
    img = Image.new("RGBA", (size * SS, size * SS), (0, 0, 0, 0))
    p = Pen(size)
    p.k = size * SS / 24.0                        # cursors are designed in 24-unit space
    p.img, p.d = img, ImageDraw.Draw(img)
    black = (0, 0, 0, 255)
    if name == "arrow":
        shape = [(1, 1), (1, 18), (5.5, 14), (8.6, 21), (11.2, 19.9), (8.2, 13.2), (14, 13.2)]
        p.d.polygon(p.pts(shape), fill=black, outline=WHITE, width=int(p.s(1.4)))
    elif name == "text":
        for pts in ([(12, 3), (12, 21)], [(8.5, 3), (15.5, 3)], [(8.5, 21), (15.5, 21)]):
            p.line(pts, WHITE, 3.6)
        for pts in ([(12, 3), (12, 21)], [(8.5, 3), (15.5, 3)], [(8.5, 21), (15.5, 21)]):
            p.line(pts, black, 1.6)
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
    # faint soft shadow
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
    preview_y = {48: 8, 40: 64, 32: 116, 16: 152}
    with open(out_path, "w", encoding="ascii", newline="\n") as f:
        f.write("/* Generated by scripts/gen_icons.py. Do not edit. */\n#include <monis/gfx.h>\n\n")
        for i, name in enumerate(ICONS):
            for size in SIZES:
                img = draw_icon(name, size)
                write_array(f, f"icon_{name}_{size}", argb(img))
                preview.alpha_composite(img, (8 + i * 52 + (48 - size) // 2, preview_y.get(size, 8)))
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
