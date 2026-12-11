"""The HDMI start-up screen's art: the ULTRABOOST logo and the mascot's run (six frames, cut from
the run sheet in downloads/), as RGB332 dots (red 3 bits at the top, green 3, blue 2: the card's
frame buffer, as the emulator's HDMI view and the TMDS encoder read it) -> ../src/splash_art.c.

The frame buffer's rows are each shown twice (640 x 240 on a 640 x 480 picture), so the art is
made at its look on the screen and then halved in height. KEY marks a see-through dot.
Usage: python -I make_splash.py
"""
import os
from PIL import Image, ImageDraw, ImageFilter, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
SHEET = os.path.join(ROOT, "downloads", "generate_me_an_old_school_8bit_character_sort_of_like_sonic (3).jpg")
KEY = 0xE3                               # magenta: none of the art's own dots


def rgb332(r, g, b):
    return (r & 0xE0) | (g & 0xE0) >> 3 | (b & 0xC0) >> 6


def to332(img, keep_alpha=True):
    """RGBA (screen look) -> rows halved, RGB332 bytes, KEY where see-through."""
    img = img.resize((img.width, img.height // 2), Image.LANCZOS)
    out = bytearray()
    for y in range(img.height):
        for x in range(img.width):
            r, g, b, a = img.getpixel((x, y))
            if a < 128:
                out.append(KEY)
                continue
            v = rgb332(r, g, b)
            out.append(0xE7 if v == KEY else v)
    return img.width, img.height, out


# ---- the run: six frames on black, cut with a flood fill from each cell's edge (the outlines,
#      black too, are inside it and stay)
sheet = Image.open(SHEET).convert("RGB")
frames = []
cell_w = 1024 / 6
for i in range(6):
    x0 = int(i * cell_w)
    cell = sheet.crop((x0 + 2, 240, int(x0 + cell_w) - 2, 372))   # below the "RUN n" label
    w, h = cell.size
    dark = [[sum(cell.getpixel((x, y))) < 90 for x in range(w)] for y in range(h)]
    bg = [[False] * w for _ in range(h)]
    stack = [(x, 0) for x in range(w)] + [(x, h - 1) for x in range(w)] + [(0, y) for y in range(h)] + [(w - 1, y) for y in range(h)]
    while stack:
        x, y = stack.pop()
        if 0 <= x < w and 0 <= y < h and dark[y][x] and not bg[y][x]:
            bg[y][x] = True
            stack += [(x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)]
    rgba = Image.new("RGBA", (w, h))
    for y in range(h):
        for x in range(w):
            r, g, b = cell.getpixel((x, y))
            rgba.putpixel((x, y), (r, g, b, 0 if bg[y][x] else 255))
    if i < 2:                            # RUN 1 and 2 face left on the sheet: all face right
        rgba = rgba.transpose(Image.FLIP_LEFT_RIGHT)
    frames.append(rgba)
# each frame trimmed, then all on one canvas: feet on one line, the front (right) edges lined up
# (so the run does not jump from frame to frame)
crops = [f.crop(f.getbbox()) for f in frames]
cw, chh = max(c.width for c in crops), max(c.height for c in crops)
canvas = []
for c in crops:
    im = Image.new("RGBA", (cw, chh))
    im.paste(c, (cw - c.width, chh - c.height))
    canvas.append(im)
SCALE = 1.25
frames = [f.resize((int(cw * SCALE), int(chh * SCALE)), Image.NEAREST) for f in canvas]
run = [to332(f) for f in frames]

# ---- the logo: a heavy slanted word, yellow to orange, a dark outline and a drop shadow, and a
#      line under it
fontpath = None
for name in ("impact.ttf", "ariblk.ttf", "arialbd.ttf"):
    p = os.path.join(os.environ.get("WINDIR", "C:/Windows"), "Fonts", name)
    if os.path.exists(p):
        fontpath = p
        break
font = ImageFont.truetype(fontpath, 96)
sub = ImageFont.truetype(fontpath, 26)
text = "ULTRABOOST"
tw, th = font.getbbox(text)[2], font.getbbox(text)[3]
W, H = 600, 170
mask = Image.new("L", (W, H))
d = ImageDraw.Draw(mask)
d.text(((W - tw) // 2, 6), text, font=font, fill=255)
mask = mask.transform(mask.size, Image.AFFINE, (1, 0.22, -20, 0, 1, 0), Image.BICUBIC)   # slanted forwards
grad = Image.new("RGBA", (W, H))
for y in range(H):
    t = min(1.0, y / 110)
    c = (255, int(240 - 120 * t), int(40 - 40 * t), 255)        # yellow to orange
    ImageDraw.Draw(grad).line([(0, y), (W, y)], fill=c)
outline = mask.filter(ImageFilter.MaxFilter(7))
shadow = Image.new("RGBA", (W, H), (0, 0, 0, 0))
shadow.paste((10, 10, 40, 255), (6, 6), outline)
logo = Image.new("RGBA", (W, H), (0, 0, 0, 0))
logo.alpha_composite(shadow)
logo.paste((20, 16, 60, 255), (0, 0), outline)
logo.paste(grad, (0, 0), mask)
# the shine: a white line across the letters' tops
shine = mask.copy().crop((0, 0, W, H))
ImageDraw.Draw(logo)
d2 = ImageDraw.Draw(logo)
sw = sub.getbbox("V9990  ·  COPROCESSOR  ·  HDMI")[2]
d2.text(((W - sw) // 2 + 10, 128), "V9990  \u00b7  COPROCESSOR  \u00b7  HDMI", font=sub, fill=(120, 200, 255, 255))
logo = logo.crop(logo.getbbox())
lw, lh, lbytes = to332(logo)


def c_array(name, data):
    rows = []
    for i in range(0, len(data), 24):
        rows.append("    " + ",".join("0x%02X" % v for v in data[i:i + 24]) + ",")
    return "const uint8_t %s[%d] = {\n%s\n};" % (name, len(data), "\n".join(rows))


fw, fh = run[0][0], run[0][1]
out = ["// splash_art.c - GENERATED by splash/make_splash.py: do not edit (the HDMI start-up screen)",
       '#include "splash.h"', "",
       "const uint8_t splash_key = 0x%02X;" % KEY,
       "const int splash_logo_w = %d, splash_logo_h = %d;" % (lw, lh),
       "const int splash_run_w = %d, splash_run_h = %d, splash_run_n = %d;" % (fw, fh, len(run)),
       c_array("splash_logo", lbytes), "",
       c_array("splash_run", b"".join(r[2] for r in run)), ""]
open(os.path.join(HERE, "..", "src", "splash_art.c"), "w", newline="\n").write("\n".join(out))
# a look at it (the screen's aspect: rows doubled again)
prev = Image.new("RGB", (640, 480), (8, 10, 40))
prev.alpha_composite = None
lg = logo.resize((lw, lh * 2 // 2 * 2))
pv = Image.new("RGBA", (640, 480), (8, 10, 40, 255))
pv.alpha_composite(logo, ((640 - logo.width) // 2, 170))
for k, f in enumerate(frames):
    pv.alpha_composite(f, (10 + k * 105, 360))
pv.convert("RGB").save(os.path.join(ROOT, "scratch", "gen", "splash_preview.png"))
print("logo %dx%d, run %d frames of %dx%d (rows halved): %d bytes" % (lw, lh, len(run), fw, fh, len(lbytes) + len(run) * fw * fh))
