"""wiring_top.png and wiring_back.png: a hand-wired MX4 card, both ends of every wire: the Waveshare
Core2350B2's 64 pins and the 2 x 25 MX4 header, seen from the top (components) and from the back (where
you solder: mirrored), with a list of the wires to tick off.
Pins: firmware/src/pins.h. The module's places: Waveshare's size drawing, checked 2026-12-11.
Usage: python make_wiring_sheet.py"""
import os
from PIL import Image, ImageDraw, ImageFont
HERE = os.path.dirname(os.path.abspath(__file__))
# CPC pin -> signal, GPIO (or what it goes to; None: not connected)
P = {1: ("SOUND", None), 2: ("GND", "GND"), 27: ("+5V", "VBUS"), 49: ("GND", "GND"), 50: ("CLK", None),
     31: ("/IORQ", 34), 32: ("/RD", 35), 33: ("/WR", 36), 35: ("/INT", 38), 41: ("/RESET", 37), 42: ("/ROMEN", 11), 43: ("ROMDIS", 20)}
for i in range(16):
    P[18 - i] = ("A%d" % i, (29 + i) if i < 3 else i - 3 if i < 14 else 32 + i - 14)
for i in range(8):
    P[26 - i] = ("D%d" % i, 21 + i)
# the module from the top, the ribbon (USB) connector at the top right: (column, row) -> the name printed on it
M = {}
for r, names in enumerate(("G 0 VB 3E RU U+ U- BS 47 G", "2 1 3V G AV SC G SD 46 45", "4 3 . . . . . . 43 44", "6 5 . . . . . . 41 42",
                           "8 7 . . . . . . 39 40", "10 9 . . . . . . 37 38", "12 11 . . . . . . 35 36", "14 13 . . . . . . 33 34",
                           "15 16 18 20 22 24 26 28 31 32", "G 17 19 21 23 25 27 29 30 G")):
    for c, n in enumerate(names.split()):
        if n != ".": M[c, r] = n
BY_GPIO = {v[1]: n for n, v in P.items() if isinstance(v[1], int)}
assert len(M) == 64 and sorted(int(n) for n in M.values() if n.isdigit()) == list(range(48))
assert sorted(BY_GPIO) == list(range(12)) + list(range(20, 39))
COL = {"A": "#bfdbfe", "D": "#fde68a", "C": "#bbf7d0", "G": "#374151", "5": "#fca5a5", "2": "#ddd6fe", "H": "#e5e7eb"}


def kind(n):                                    # a CPC pin's colour
    if n not in P or P[n][1] is None: return None
    s = P[n][0]
    return "G" if s == "GND" else "5" if s == "+5V" else "2" if s in ("/ROMEN", "ROMDIS") else "C" if s[0] == "/" else s[0]


def font(z, bold=True):
    return ImageFont.truetype("arialbd.ttf" if bold else "arial.ttf", z)


def sheet(back, out):
    CW, X0 = 70, 40
    W = 25 * CW + 80
    im = Image.new("RGB", (W, 1500), "white")
    d = ImageDraw.Draw(im)

    def text(x, y, s, f, c="black", a="mm"):
        d.text((x, y), s, font=f, fill=c, anchor=a)

    text(W // 2, 32, "FROM THE BACK: the side you solder" if back else "FROM THE TOP: the components facing you", font(34), "#b91c1c" if back else "black")
    text(W // 2, 68, "everything is mirrored here, the module and the header" if back else "turn the card over and left becomes right: use the other sheet to solder", font(19, False), "#374151")
    # ---- the module
    S, mx, my = 88, 60, 150
    text(mx + 5 * S, 112, "THE PICO MODULE (Core2350B2)", font(24))
    d.rectangle((mx - 8, my - 8, mx + 10 * S + 8, my + 10 * S + 8), outline="#1e3a8a", width=5)
    for (c, r), n in M.items():
        x, y = mx + (9 - c if back else c) * S, my + r * S
        cpc = BY_GPIO.get(int(n)) if n.isdigit() else None
        k = kind(cpc) if cpc else "G" if n == "G" else "5" if n == "VB" else "H" if n.isdigit() and 12 <= int(n) <= 19 else None
        d.rectangle((x + 3, y + 3, x + S - 3, y + S - 3), fill=COL[k] if k else "#f9fafb", outline="black" if k and k != "H" else "#d1d5db", width=2)
        cx = x + S // 2
        if cpc:
            text(cx, y + 19, "GP" + n, font(17, False), "#b91c1c")
            s = P[cpc][0]
            text(cx, y + 43, s, font(21 if len(s) < 6 else 17))
            text(cx, y + 68, "CPC %d" % cpc, font(17))
        elif n == "G": text(cx, y + 43, "GND", font(20), "white")
        elif n == "VB":
            text(cx, y + 19, "VBUS", font(17, False), "#b91c1c"); text(cx, y + 43, "+5V", font(21)); text(cx, y + 68, "diode", font(17))
        elif k == "H": text(cx, y + 30, "GP" + n, font(16, False), "#6b7280"); text(cx, y + 56, "HDMI", font(17), "#6b7280")
        else: text(cx, y + 43, "GP" + n if n.isdigit() else n, font(16, False), "#9ca3af")
    def part(c0, r0, c1, r1, s, f="#e5e7eb"):     # what is printed or fitted there, to see which way round it lies
        a, b = (9 - c1, 9 - c0) if back else (c0, c1)
        d.rectangle((mx + a * S + 12, my + r0 * S + 12, mx + (b + 1) * S - 12, my + (r1 + 1) * S - 12), outline="#6b7280", fill=f, width=2)
        text(mx + (a + b + 1) * S // 2, my + (r0 + r1 + 1) * S // 2, s, font(18, False), "#374151")
    tag = " (other side)" if back else ""
    part(6, 2, 7, 2, "USB (other side)" if back else "USB ribbon"); part(2, 3, 5, 6, "the big chip" + tag)
    # ---- the list
    lx, ly = mx + 10 * S + 60, 112
    text(lx, ly, "THE WIRES: tick them off", font(24), a="lm")
    rows = sorted((n for n in P if P[n][1] is not None), key=lambda n: (kind(n) == "2", n))
    half = 18
    for i, n in enumerate(rows):
        x, y = lx + (i // half) * 420, 150 + (i % half) * 46
        k, (s, g) = kind(n), P[n]
        d.rectangle((x, y, x + 26, y + 26), outline="black", width=2)
        d.rectangle((x + 40, y - 3, x + 92, y + 29), fill=COL[k], outline="black")
        text(x + 66, y + 13, str(n), font(19), "white" if k == "G" else "black")
        text(x + 106, y + 13, s, font(20), a="lm")
        text(x + 200, y + 13, "to", font(16, False), "#6b7280", "lm")
        text(x + 230, y + 13, "any GND" if g == "GND" else "diode, VBUS" if g == "VBUS" else "GP%d" % g, font(20), "#b91c1c", "lm")
        if k == "2": text(x + 300, y + 13, "stage 2", font(16, False), "#6d28d9", "lm")
    text(lx, 150 + half * 46 + 12, "number in the box = CPC / MX4 pin", font(17, False), "#374151", "lm")
    # ---- the header
    hy = 1130
    text(W // 2, hy, "THE MX4 HEADER, 2 x 25: pin 1 at the %s" % ("RIGHT" if back else "LEFT"), font(24))
    for i in range(25):
        x = X0 + (24 - i if back else i) * CW
        for n, y, up in ((2 * i + 2, hy + 78, True), (2 * i + 1, hy + 126, False)):
            k = kind(n)
            d.rectangle((x + 2, y, x + CW - 2, y + 42), fill=COL[k] if k else "#f3f4f6", outline="black" if k else "#d1d5db", width=2 if k else 1)
            text(x + CW // 2, y + 21, str(n), font(21), "white" if k == "G" else "black" if k else "#9ca3af")
            if not k: continue
            s, g = P[n]
            a, b = (y - 39, y - 16) if up else (y + 59, y + 82)
            text(x + CW // 2, a, s, font(17 if len(s) < 6 else 14))
            text(x + CW // 2, b, g if isinstance(g, str) else "GP%d" % g, font(16, False), "#b91c1c")
    d.line((X0 - 20, hy + 226, W - X0 + 20, hy + 226), fill="black", width=4)
    text(W // 2, hy + 244, "the card's bottom edge: it plugs into the MX4 socket this way", font(17, False))
    for i, (t, b) in enumerate((("+5 V: pin 27 to the diode, the diode's striped end to VBUS.   GND: wire both, 2 and 49.   Grey: leave unconnected.   Purple: not yet; later, both together.", False),
                                ("Before the card goes in: CPC on, no card, a meter on the MX4 socket. +5 V must be at pin 27, the 14th contact from the pin 1 end. The wrong way round it meets D2.", True),
                                ("Don't go by a \"1\" printed on the MX4 board: some count from the other end.   Then run wiretest.ps1 before the card meets the CPC.", False))):
        text(X0, hy + 282 + i * 30, t, font(18, b), a="lm")
    im.save(os.path.join(HERE, out))


sheet(False, "wiring_top.png")
sheet(True, "wiring_back.png")
