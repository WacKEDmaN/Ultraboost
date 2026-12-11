"""What the card's HDMI test screens should look like (firmware/src/console.c gfxtest, dvi.c
test_picture): the same sums, each V9990 picture with its borders as the card scales it."""
import os
from PIL import Image, ImageDraw, ImageFont
HERE = os.path.dirname(os.path.abspath(__file__))
x5 = lambda v: (v & 31) << 3 | (v & 31) >> 2
def c31(v): return max(0, min(31, v))
def cut(a, b): return int(a / b)                       # C's division
WIDE = {1: 512, 2: 256, 3: 512, 4: 512, 5: 1024, 6: 256}
def dots(k):
    w = WIDE[k]; im = Image.new("RGB", (w, 212)); px = im.load()
    for y in range(212):
        if k == 4:
            raw = [(x * 32 // w) << 3 | ((((y * 64 // 212 - 32) if (x & 3) < 2 else (31 - y * 32 // 212)) >> ((x & 1) * 3)) & 7) for x in range(w)]
            for x in range(0, w, 4):
                d = raw[x:x + 4]
                lo = (d[0] & 7) | (d[1] & 7) << 3; hi = (d[2] & 7) | (d[3] & 7) << 3
                lo = (lo ^ 32) - 32; hi = (hi ^ 32) - 32
                for i, m in enumerate(d):
                    Y = m >> 3
                    px[x + i, y] = (x5(c31(Y + hi)), x5(c31(Y + lo)), x5(c31((5 * Y - 2 * hi - lo) >> 2)))
            continue
        for x in range(w):
            r, g, b = x * 32 // w, y * 32 // 212, 31 - (x * 16 // w + y * 16 // 212)
            if k in (3, 5): v = x5(x * 16 // w * 2); px[x, y] = (v, v, v)
            elif k == 6: px[x, y] = ((r >> 2) * 255 // 7, (g >> 2) * 255 // 7, (b >> 3) * 255 // 3)
            else: px[x, y] = (x5(r), x5(g), x5(b))
    return im
def v9990(k):                                          # 14 lines and 28 (of 568) dots of black border
    im = Image.new("RGB", (640, 480)); d = dots(k)
    side = round(640 * 56 / 1136)
    im.paste(d.resize((640 - 2 * side, 424), Image.NEAREST if WIDE[k] <= 512 else Image.BOX), (side, 28))
    return im
def dvitest(kind):
    if kind == 2: return Image.new("RGB", (640, 480), (4 * 255 // 7, 4 * 255 // 7, 2 * 255 // 3))
    bar = [0xFF, 0xFC, 0x1F, 0x1C, 0xE3, 0xE0, 0x03, 0x00]; im = Image.new("RGB", (640, 240)); px = im.load()
    for y in range(240):
        for x in range(640):
            v = bar[x // 80] if y < 120 else (((x // 80) * 0x24 | (x // 160)) & 255) if y < 180 else (255 if x & 1 else 0)
            px[x, y] = ((v >> 5) * 255 // 7, (v >> 2 & 7) * 255 // 7, (v & 3) * 255 // 3)
    return im.resize((640, 480), Image.NEAREST)
ITEMS = [("gfxtest 1", "512 wide, 32768 colours: soft blocks, no lines", v9990(1)), ("gfxtest 2", "256 wide, 32768 colours: looks the same as 1", v9990(2)),
         ("gfxtest 3", "512 wide, 16 greys of the palette: even, no colour tint", v9990(3)), ("gfxtest 4", "512 wide, YJK (video colours)", v9990(4)),
         ("gfxtest 5", "1024 wide, the same 16 greys", v9990(5)), ("gfxtest 6", "256 colours: the same blend in coarse steps", v9990(6)),
         ("dvitest 1", "bars, steps, then 1-dot black and white stripes", dvitest(1)), ("dvitest 2", "one flat colour: a slightly blue grey, all over", dvitest(2))]
try: big, small = ImageFont.truetype("arialbd.ttf", 26), ImageFont.truetype("arial.ttf", 19)
except OSError: big = small = ImageFont.load_default()
W, H = 640, 480; sheet = Image.new("RGB", (2 * W + 60, 4 * (H + 90) + 20), (245, 245, 245)); d = ImageDraw.Draw(sheet)
for i, (n, t, im) in enumerate(ITEMS):
    x, y = 20 + (i % 2) * (W + 20), 10 + (i // 2) * (H + 90)
    d.text((x, y), n, (0, 0, 0), big); d.text((x, y + 34), t, (70, 70, 70), small)
    sheet.paste(im, (x, y + 64)); d.rectangle([x - 1, y + 63, x + W, y + 64 + H], outline=(120, 120, 120))

sheet.save(os.path.join(HERE, "test_screens.png"))
