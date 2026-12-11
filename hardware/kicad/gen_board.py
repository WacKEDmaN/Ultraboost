# gen_board.py - the Ultraboost card for KiCad 10: libraries, schematic, PCB, routing.
#
# Run with KiCad's own Python (it has pcbnew and numpy):
#   "C:\Program Files\KiCad\10.0\bin\python.exe" gen_board.py
# Writes ultraboost/ (the KiCad project). Every pin assignment comes from NETS below, which
# follows firmware/src/pins.h and hardware/HARDWARE.md. Re-running rebuilds everything.
import json, math, os, re, sys, uuid, heapq, time
import pcbnew

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "ultraboost")
KI = "C:/Program Files/KiCad/10.0/share/kicad"
FPLIB = KI + "/footprints/"
SYMLIB = KI + "/symbols/"
os.makedirs(OUT, exist_ok=True)
mm = pcbnew.FromMM
def uid(): return str(uuid.uuid4())

# ---------------------------------------------------------------- the module (Waveshare Core2350B2)
# Read off Waveshare's size drawing (Core2350B0-details-size.jpg): 25.4 mm square, two rings of
# 2.54 mm holes, seen from the top (components up). (c, r): column, row, 0-9 from the top left.
MOD = {}
def put(c, r, name): MOD[(c, r)] = name
for c, n in enumerate(["GND", "GP0", "VBUS", "3V3_EN", "RUN", "USB_DP", "USB_DM", "BOOTSEL", "GP47", "GND"]): put(c, 0, n)
for c, n in enumerate(["GND", "GP17", "GP19", "GP21", "GP23", "GP25", "GP27", "GP29", "GP30", "GND"]): put(c, 9, n)
for r, n in zip(range(1, 9), ["GP2", "GP4", "GP6", "GP8", "GP10", "GP12", "GP14", "GP15"]): put(0, r, n)
for r, n in zip(range(1, 9), ["GP45", "GP44", "GP42", "GP40", "GP38", "GP36", "GP34", "GP32"]): put(9, r, n)
for c, n in zip(range(1, 9), ["GP1", "3V3", "GND", "ADC_VREF", "SWCLK", "GND", "SWDIO", "GP46"]): put(c, 1, n)
for c, n in zip(range(1, 9), ["GP16", "GP18", "GP20", "GP22", "GP24", "GP26", "GP28", "GP31"]): put(c, 8, n)
for r, n in zip(range(2, 8), ["GP3", "GP5", "GP7", "GP9", "GP11", "GP13"]): put(1, r, n)
for r, n in zip(range(2, 8), ["GP43", "GP41", "GP39", "GP37", "GP35", "GP33"]): put(8, r, n)
assert len(MOD) == 64
assert sorted(int(n[2:]) for n in MOD.values() if n.startswith("GP")) == list(range(48))
# pad numbers: the outer ring clockwise from the top left corner, then the inner ring
order = [(c, 0) for c in range(10)] + [(9, r) for r in range(1, 9)] + [(c, 9) for c in range(9, -1, -1)] + \
        [(0, r) for r in range(8, 0, -1)] + [(c, 1) for c in range(1, 9)] + [(8, r) for r in range(2, 8)] + \
        [(c, 8) for c in range(8, 0, -1)] + [(1, r) for r in range(7, 1, -1)]
assert len(order) == 64 and len(set(order)) == 64
MODPAD = {i + 1: (cr, MOD[cr]) for i, cr in enumerate(order)}          # pad number -> ((c, r), name)
MODPIN = {}                                                              # name -> [pad numbers]
for p, (cr, n) in MODPAD.items(): MODPIN.setdefault(n, []).append(p)

def write_module_footprint(path):
    L = ['(footprint "Core2350B2"', '\t(version 20260206)', '\t(generator "gen_board.py")', '\t(layer "F.Cu")',
         '\t(descr "Waveshare Core2350B2 (RP2350B, 16 MB flash, 8 MB PSRAM): 64 pins, 2.54 mm, two rings, 25.4 mm square, seen from the top")',
         '\t(tags "RP2350B Waveshare Core2350B")',
         '\t(property "Reference" "REF**" (at 0 -14.2 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1) (thickness 0.15))))' % uid(),
         '\t(property "Value" "Core2350B2" (at 0 14.2 0) (layer "F.Fab") (uuid "%s") (effects (font (size 1 1) (thickness 0.15))))' % uid(),
         '\t(attr through_hole)']
    def line(x1, y1, x2, y2, layer, w):
        L.append('\t(fp_line (start %.3f %.3f) (end %.3f %.3f) (stroke (width %.2f) (type solid)) (layer "%s") (uuid "%s"))' % (x1, y1, x2, y2, w, layer, uid()))
    h = 12.7
    for (a, b, c, d) in ((-h, -h, h, -h), (h, -h, h, h), (h, h, -h, h), (-h, h, -h, -h)):
        line(a, b, c, d, "F.Fab", 0.1)
        line(a * 1.04, b * 1.04, c * 1.04, d * 1.04, "F.CrtYd", 0.05)
    # the socket: four 2x8 female headers (2.54 mm) round the module's pins, as a pinwheel (each
    # takes 2 rows of 8 on one side), exactly the 64 holes. Their outlines on the silkscreen.
    q = 2.54
    for (x0_, y0_, x1_, y1_) in ((-5 * q, -5 * q, 3 * q, -3 * q), (3 * q, -5 * q, 5 * q, 3 * q),
                                 (-3 * q, 3 * q, 5 * q, 5 * q), (-5 * q, -3 * q, -3 * q, 5 * q)):
        e = 0.12
        for (a, b, c, d) in ((x0_ - e, y0_ - e, x1_ + e, y0_ - e), (x1_ + e, y0_ - e, x1_ + e, y1_ + e),
                             (x1_ + e, y1_ + e, x0_ - e, y1_ + e), (x0_ - e, y1_ + e, x0_ - e, y0_ - e)):
            line(a, b, c, d, "F.SilkS", 0.12)
    line(-h - 0.7, -h + 1.0, -h + 1.0, -h - 0.7, "F.SilkS", 0.12)         # pin 1 corner, outside the outline
    for p, ((c, r), n) in MODPAD.items():
        x, y = (c - 4.5) * 2.54, (r - 4.5) * 2.54
        shape = "rect" if p == 1 else "circle"
        L.append('\t(pad "%d" thru_hole %s (at %.3f %.3f) (size 1.6 1.6) (drill 1) (layers "*.Cu" "*.Mask") (pinfunction "%s") (pintype "%s") (uuid "%s"))'
                 % (p, shape, x, y, n, "bidirectional" if n.startswith("GP") else "passive", uid()))
    L.append(')')
    open(path, "w").write("\n".join(L) + "\n")

def write_dvi_footprint(path):
    """Adafruit DVI Breakout (4984), plugged in face up on its own header pins: from Adafruit's
    board file (github.com/adafruit/Adafruit-DVI-Breakout-Board-PCB). Origin = header pin 1;
    the header runs down (+y), the HDMI socket faces -x (the breakout's far edge 16.51 mm away)."""
    L = ['(footprint "Adafruit_DVI_4984"', '\t(version 20260206)', '\t(generator "gen_board.py")', '\t(layer "F.Cu")',
         '\t(descr "Adafruit DVI Breakout 4984 (30.48 x 19.05 mm) on its 11-pin + 3-pin 2.54 mm headers, HDMI facing -x")',
         '\t(tags "DVI HDMI Adafruit 4984")',
         '\t(property "Reference" "REF**" (at -8 -4 0) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1) (thickness 0.15))))' % uid(),
         '\t(property "Value" "Adafruit DVI 4984" (at -8 13 90) (layer "F.Fab") (uuid "%s") (effects (font (size 1 1) (thickness 0.15))))' % uid(),
         '\t(attr through_hole)']
    def line(x1, y1, x2, y2, layer, w):
        L.append('\t(fp_line (start %.3f %.3f) (end %.3f %.3f) (stroke (width %.2f) (type solid)) (layer "%s") (uuid "%s"))' % (x1, y1, x2, y2, w, layer, uid()))
    x0, x1, y0, y1 = -16.51, 2.54, -2.54, 27.94                          # the breakout's outline
    for (a, b, c, d) in ((x0, y0, x1, y0), (x1, y0, x1, y1), (x1, y1, x0, y1), (x0, y1, x0, y0)):
        line(a, b, c, d, "F.Fab", 0.1); line(a, b, c, d, "F.CrtYd", 0.05)
    for (a, b, c, d) in ((x0 + 0.6, y0 - 0.12, x1 + 0.12, y0 - 0.12), (x1 + 0.12, y0 - 0.12, x1 + 0.12, y1 - 0.4)):   # (its bottom is the board's edge)
        line(a, b, c, d, "F.SilkS", 0.12)
    line(1.6, -1.6, 2.4, -2.4, "F.SilkS", 0.12)                           # pin 1
    L.append('\t(fp_text user "HDMI edge    Adafruit DVI 4984" (at -9 15.2 90) (layer "F.SilkS") (uuid "%s") (effects (font (size 1 1) (thickness 0.15))))' % uid())
    for i, n in enumerate(DVI_PINS):
        x, y = (0, i * 2.54) if i < 11 else (-5.08 - (i - 11) * 2.54, 0)
        shape = "rect" if i in (0, 11) else "circle"
        L.append('\t(pad "%d" thru_hole %s (at %.3f %.3f) (size 1.7 1.7) (drill 1) (layers "*.Cu" "*.Mask") (pinfunction "%s") (pintype "passive") (uuid "%s"))'
                 % (i + 1, shape, x, y, n, uid()))
    for (x, y) in ((-13.97, 0), (-13.97, 25.4)):                           # its M2.5 holes
        L.append('\t(pad "" np_thru_hole circle (at %.3f %.3f) (size 2.7 2.7) (drill 2.7) (layers "*.Cu" "*.Mask") (uuid "%s"))' % (x, y, uid()))
    L.append(')')
    open(path, "w").write("\n".join(L) + "\n")

# ---------------------------------------------------------------- the circuit
# Every connection, net name -> [(ref, pin)]. CPC pins are the 50-way expansion port's
# (header pin n = CPC pin n). Module pins by name (GPn, VBUS...).
CPC = {3: "A15", 4: "A14", 5: "A13", 6: "A12", 7: "A11", 8: "A10", 9: "A9", 10: "A8", 11: "A7", 12: "A6", 13: "A5",
       14: "A4", 15: "A3", 16: "A2", 17: "A1", 18: "A0", 19: "D7", 20: "D6", 21: "D5", 22: "D4", 23: "D3", 24: "D2",
       25: "D1", 26: "D0", 31: "~{IORQ}", 32: "~{RD}", 33: "~{WR}", 35: "~{INT}", 41: "~{RESET}", 42: "~{ROMEN}", 43: "ROMDIS"}
GPIO = {"A3": 0, "A4": 1, "A5": 2, "A6": 3, "A7": 4, "A8": 5, "A9": 6, "A10": 7, "A11": 8, "A12": 9, "A13": 10,
        "~{ROMEN}": 11, "ROMDIS": 20, "D0": 21, "D1": 22, "D2": 23, "D3": 24, "D4": 25, "D5": 26, "D6": 27, "D7": 28,
        "A0": 29, "A1": 30, "A2": 31, "A14": 32, "A15": 33, "~{IORQ}": 34, "~{RD}": 35, "~{WR}": 36, "~{RESET}": 37, "~{INT}": 38}
NETS = {}
def conn(net, *pins): NETS.setdefault(net, []).extend(pins)
for p, n in CPC.items(): conn(n, ("J1", str(p)), ("U1", "GP%d" % GPIO[n]))
conn("GND", ("J1", "2"), ("J1", "49"))
conn("+5V_CPC", ("J1", "27"), ("D1", "2"))                     # the CPC's +5 V -> the Schottky's anode
conn("VBUS", ("D1", "1"), ("U1", "VBUS"), ("C1", "1"), ("C2", "1"), ("R1", "1"))
conn("GND", ("C1", "2"), ("C2", "2"))
# DVI: the Adafruit DVI Breakout (product 4984) plugs into J2. It has the 220 ohm series
# resistors and the HDMI socket. GPIO -> its 11-pin header (Pico DVI order, as Adafruit wires it):
# header 1 TXC-, 2 TXC+, 3 GND, 4 TX0-, 5 TX0+, 6 GND, 7 TX1-, 8 TX1+, 9 GND, 10 TX2-, 11 TX2+;
# its 3-pin header: 12 = 5V (HDMI pin 18), 13 = SDA, 14 = SCL (both left open).
# The lanes follow the order the module's pins come out in (round its bottom left corner), so
# the eight traces never cross: GP12/13 clock, 14/15 D0, 16/17 D1, 18/19 D2 (firmware dvi.c,
# pins.h PIN_DVI_*). Breakout header pin numbers.
HSTX = [(12, "CK-", 1), (13, "CK+", 2), (14, "D0-", 4), (15, "D0+", 5), (16, "D1-", 7), (17, "D1+", 8), (18, "D2-", 10), (19, "D2+", 11)]
for gp, lane, hp in HSTX:
    conn("TMDS_" + lane, ("U1", "GP%d" % gp), ("J2", str(hp)))
conn("GND", ("J2", "3"), ("J2", "6"), ("J2", "9"))
conn("HDMI_5V", ("R1", "2"), ("J2", "12"))     # 1 kohm: a short draws 5 mA at most
# no LED here: the module has its own (red, on GPIO39 through 470 ohm), which the firmware drives
conn("RUN", ("U1", "RUN"), ("SW1", "1"))
conn("BOOTSEL", ("U1", "BOOTSEL"), ("SW2", "1"))
conn("GND", ("SW1", "2"), ("SW2", "2"))
conn("SWCLK", ("U1", "SWCLK"), ("J3", "1"))
conn("GND", ("J3", "2"))
conn("SWDIO", ("U1", "SWDIO"), ("J3", "3"))
# the spare pins (3.3 V only) on two headers at the right-hand edge, powered from the module's 3V3
# J4 I2C (I2C0): 1 GND, 2 3V3, 3 SCL GP45, 4 SDA GP44 - 4.7 kohm pull-ups R2 (SDA), R3 (SCL)
# J5 SPI (SPI1): 1 GND, 2 3V3, 3 SCK GP42, 4 MOSI GP43, 5 MISO GP40, 6 CS GP41, 7 GP46
I2C_PINS = ["GND", "3V3", "SCL", "SDA"]
SPI_PINS = ["GND", "3V3", "SCK", "MOSI", "MISO", "CS", "GP46"]
conn("GND", ("J4", "1"), ("J5", "1"))
conn("3V3", ("U1", "3V3"), ("J4", "2"), ("J5", "2"), ("R2", "1"), ("R3", "1"))
conn("I2C_SCL", ("U1", "GP45"), ("J4", "3"), ("R3", "2"))
conn("I2C_SDA", ("U1", "GP44"), ("J4", "4"), ("R2", "2"))
conn("SPI_SCK", ("U1", "GP42"), ("J5", "3"))
conn("SPI_MOSI", ("U1", "GP43"), ("J5", "4"))
conn("SPI_MISO", ("U1", "GP40"), ("J5", "5"))
conn("SPI_CS", ("U1", "GP41"), ("J5", "6"))
conn("GP46", ("U1", "GP46"), ("J5", "7"))
for n in ("GND",): conn(n, *[("U1", n)])

# parts: ref -> (library symbol, value, footprint, x, y, rotation) on the board (mm from its top left)
W, H = 90.0, 59.92
CORNER_R = 3.0                            # the top corners' radius
G = 0.254
UX, UY = 52.196, 25.678                   # the module's centre: its pads on the 0.254 mm routing grid
J1X, J1Y = 75.48, 53.34                   # CPC pin 50 (the footprint's first pad: see TRIMMED);
                                          # the 25 columns centred on the card: pin 1 at x 14.52
HDRX, I2CY, SPIY = 85.5, 11.5, 23.5        # the I2C / SPI headers' pin 1, at the right-hand edge
DVIX, DVIY = 16.51, 20.56                 # the DVI breakout's header pin 1: the breakout at the left
                                          # edge (HDMI socket out of it), its bottom (y 48.5) 4 mm above
                                          # the CPC header's pins
PARTS = {
    "U1": ("ultraboost:Core2350B2", "Core2350B2", "ultraboost:Core2350B2", UX, UY, 0),
    "J1": ("Connector_Generic:Conn_02x25_Odd_Even", "CPC / MX4", "ultraboost:PinHeader_2x25_P2.54mm_Horizontal", J1X, J1Y, 270),
    "J2": ("ultraboost:Adafruit_DVI_4984", "Adafruit DVI 4984", "ultraboost:Adafruit_DVI_4984", DVIX, DVIY, 0),
    "J3": ("Connector_Generic:Conn_01x03", "SWD", "Connector_PinHeader_2.54mm:PinHeader_1x03_P2.54mm_Vertical", 22.86, 7.62, 270),
    "D1": ("Device:D_Schottky", "1N5817", "Diode_THT:D_DO-41_SOD81_P10.16mm_Horizontal", 52.0, 47.5, 0),
    "C1": ("Device:C_Polarized", "10u", "Capacitor_THT:CP_Radial_D5.0mm_P2.00mm", 34.0, 7.8, 0),
    "C2": ("Device:C", "100n", "Capacitor_THT:C_Disc_D3.8mm_W2.6mm_P2.50mm", 40.0, 7.8, 0),
    "R1": ("Device:R", "1k", "Resistor_THT:R_Axial_DIN0207_L6.3mm_D2.5mm_P7.62mm_Horizontal", 26.0, 15.0, 0),
    "SW1": ("Switch:SW_Push", "RUN", "Button_Switch_THT:SW_PUSH_6mm", 63.0, 3.5, 0),
    "SW2": ("Switch:SW_Push", "BOOTSEL", "Button_Switch_THT:SW_PUSH_6mm", 74.0, 3.5, 0),
    "J4": ("Connector_Generic:Conn_01x04", "I2C", "Connector_PinHeader_2.54mm:PinHeader_1x04_P2.54mm_Vertical", HDRX, I2CY, 0),
    "J5": ("Connector_Generic:Conn_01x07", "SPI", "Connector_PinHeader_2.54mm:PinHeader_1x07_P2.54mm_Vertical", HDRX, SPIY, 0),
    "R2": ("Device:R", "4k7", "Resistor_THT:R_Axial_DIN0207_L6.3mm_D2.5mm_P7.62mm_Horizontal", 67.5, 12.5, 0),
    "R3": ("Device:R", "4k7", "Resistor_THT:R_Axial_DIN0207_L6.3mm_D2.5mm_P7.62mm_Horizontal", 67.5, 19.5, 0),
}

# J1 and J2 overhang the board edge: copies of KiCad's footprints without the silkscreen that
# would lie past it (in the footprint's own coordinates: J1 rotated 270, so its x runs off the
# bottom edge at x = 6.58; J2 rotated 90, so its y runs off the left edge at y = -2.9).
TRIMMED = [("Connector_PinHeader_2.54mm", "PinHeader_2x25_P2.54mm_Horizontal",
            lambda x, y: x > 6.25 or (y < -0.5 and x < 3.9))]     # past the edge; the pin 1 mark
def write_trimmed():
    for lib, name, off in TRIMMED:
        t = open(FPLIB + lib + ".pretty/" + name + ".kicad_mod", encoding="utf-8").read()
        out = []; i = 0
        while True:
            j = t.find("\n\t(fp_", i)            # a top level graphic item
            if j < 0: out.append(t[i:]); break
            blk = sexp_block(t, j + 2)
            pts = [(float(u), float(v)) for u, v in re.findall(r'\((?:start|end|center|mid|xy) (-?[\d.]+) (-?[\d.]+)\)', blk)]
            out.append(t[i:j])
            if not ('"F.SilkS"' in blk and any(off(x, y) for x, y in pts)): out.append(t[j:j + 2] + blk)
            i = j + 2 + len(blk)
        txt = "".join(out)
        if name.startswith("PinHeader_2x25"):
            def renum(m):
                n = 51 - int(m.group(1))
                return '(pad "%d" thru_hole %s' % (n, "rect" if n == 1 else "circle")
            txt = re.sub(r'\(pad "(\d+)" thru_hole (?:rect|circle)', renum, txt)
        open(os.path.join(OUT, "ultraboost.pretty", name + ".kicad_mod"), "w", encoding="utf-8").write(txt)

# The module plugs into four 2x8 female headers soldered into its 64 holes (U1's footprint):
# parts for the BOM, not on the board
SOCKETS = {"J%d" % (6 + i): ("Connector_Generic:Conn_02x08_Odd_Even", "2x8 female header (module socket)",
                             "Connector_PinSocket_2.54mm:PinSocket_2x08_P2.54mm_Vertical", 40 + 30 * i, 205)
           for i in range(4)}

# ---------------------------------------------------------------- symbol library + schematic
def sexp_block(text, start):
    depth = 0
    for i in range(start, len(text)):
        if text[i] == '(': depth += 1
        elif text[i] == ')':
            depth -= 1
            if depth == 0: return text[start:i + 1]
    raise ValueError("unbalanced")

def lib_symbol(libid):
    lib, name = libid.split(":")
    if lib == "ultraboost":
        return dvi_symbol() if name == "Adafruit_DVI_4984" else module_symbol()
    s = open(SYMLIB + lib + ".kicad_sym", encoding="utf-8").read()
    i = s.find('\n\t(symbol "%s"\n' % name)
    blk = sexp_block(s, i + 2)
    return blk.replace('(symbol "%s"' % name, '(symbol "%s"' % libid, 1)

def module_symbol():
    # GP0-GP23 left, GP24-GP47 right, power and control on top, GND below
    pins = []
    def pin(name, typ, x, y, ang):
        for num in MODPIN[name]:
            pins.append('\t\t\t(pin %s line (at %.2f %.2f %d) (length 2.54) (name "%s" (effects (font (size 1.27 1.27)))) (number "%d" (effects (font (size 1.27 1.27)))))'
                        % (typ, x, y, ang, name, num))
            if name != "GND": break
    top = ["VBUS", "3V3", "3V3_EN", "ADC_VREF", "RUN", "BOOTSEL", "SWCLK", "SWDIO", "USB_DP", "USB_DM"]
    for i in range(24):
        pin("GP%d" % i, "bidirectional", -17.78, 29.21 - i * 2.54, 0)
        pin("GP%d" % (i + 24), "bidirectional", 17.78, 29.21 - i * 2.54, 180)
    for i, n in enumerate(top): pin(n, "passive", -11.43 + i * 2.54, 34.29, 270)
    gnd = MODPIN["GND"]
    for i, num in enumerate(gnd):
        pins.append('\t\t\t(pin passive line (at %.2f %.2f 90) (length 2.54) (name "GND" (effects (font (size 1.27 1.27)))) (number "%d" (effects (font (size 1.27 1.27)))))'
                    % (-6.35 + i * 2.54, -34.29, num))
    return ('(symbol "ultraboost:Core2350B2"\n\t\t(exclude_from_sim no) (in_bom yes) (on_board yes)\n'
            '\t\t(property "Reference" "U" (at -15.24 33.02 0) (effects (font (size 1.27 1.27))))\n'
            '\t\t(property "Value" "Core2350B2" (at 0 0 0) (effects (font (size 1.27 1.27))))\n'
            '\t\t(property "Footprint" "ultraboost:Core2350B2" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))\n'
            '\t\t(property "Datasheet" "https://www.waveshare.com/core2350b.htm" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))\n'
            '\t\t(property "Description" "Waveshare Core2350B2: RP2350B, 16 MB flash, 8 MB PSRAM" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))\n'
            '\t\t(symbol "Core2350B2_0_1" (rectangle (start -15.24 31.75) (end 15.24 -31.75) (stroke (width 0.254) (type default)) (fill (type background))))\n'
            '\t\t(symbol "Core2350B2_1_1"\n' + "\n".join(pins) + '\n\t\t)\n\t)')

DVI_PINS = ["TXC-", "TXC+", "GND", "TX0-", "TX0+", "GND", "TX1-", "TX1+", "GND", "TX2-", "TX2+", "5V", "SDA", "SCL"]

def dvi_symbol():
    pins = []
    for i, n in enumerate(DVI_PINS):
        y = 16.51 - i * 2.54
        pins.append('\t\t\t(pin %s line (at -7.62 %.2f 0) (length 2.54) (name "%s" (effects (font (size 1.27 1.27)))) (number "%d" (effects (font (size 1.27 1.27)))))'
                    % ("passive", y, n, i + 1))
    return ('(symbol "ultraboost:Adafruit_DVI_4984"\n\t\t(exclude_from_sim no) (in_bom yes) (on_board yes)\n'
            '\t\t(property "Reference" "J" (at 0 19.05 0) (effects (font (size 1.27 1.27))))\n'
            '\t\t(property "Value" "Adafruit DVI 4984" (at 0 -20.32 0) (effects (font (size 1.27 1.27))))\n'
            '\t\t(property "Footprint" "ultraboost:Adafruit_DVI_4984" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))\n'
            '\t\t(property "Datasheet" "https://www.adafruit.com/product/4984" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))\n'
            '\t\t(property "Description" "Adafruit DVI Breakout (HDMI socket, 220 ohm series resistors on board)" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))\n'
            '\t\t(symbol "Adafruit_DVI_4984_0_1" (rectangle (start -5.08 17.78) (end 5.08 -19.05) (stroke (width 0.254) (type default)) (fill (type background))))\n'
            '\t\t(symbol "Adafruit_DVI_4984_1_1"\n' + "\n".join(pins) + '\n\t\t)\n\t)')

def symbol_pins(block):
    """pin number -> (x, y, angle) in symbol coordinates (y up), the first unit with pins"""
    out = {}
    for m in re.finditer(r'\(pin \w+ \w+\s*\(at ([-\d.]+) ([-\d.]+) (\d+)\)', block):
        body = sexp_block(block, m.start())
        num = re.search(r'\(number "([^"]+)"', body).group(1)
        out.setdefault(num, (float(m.group(1)), float(m.group(2)), int(m.group(3))))
    return out

def write_symbol_lib(path):
    open(path, "w", encoding="utf-8").write('(kicad_symbol_lib\n\t(version 20241209)\n\t(generator "gen_board.py")\n\t'
                                            + module_symbol() + '\n\t' + dvi_symbol() + '\n)\n')

SCH_POS = {  # schematic placement (mm, A3 sheet)
    "U1": (150, 130, 0), "J1": (300, 120, 0), "J2": (70, 95, 0), "J3": (190, 40, 0), "D1": (250, 215, 0),
    "C1": (215, 235, 0), "C2": (230, 235, 0), "R1": (75, 160, 90), "SW1": (205, 70, 0), "SW2": (205, 85, 0),
    "J4": (330, 40, 0), "J5": (330, 65, 0), "R2": (285, 30, 90), "R3": (310, 30, 90),

}

def snap(v): return round(v / 1.27) * 1.27

def write_schematic(path, sym_uuids):
    root = uid()
    libs = {}
    for ref, (libid, *_r) in PARTS.items(): libs.setdefault(libid, lib_symbol(libid))
    for ref, (libid, *_r) in SOCKETS.items(): libs.setdefault(libid, lib_symbol(libid))
    libs["power:PWR_FLAG"] = lib_symbol("power:PWR_FLAG")
    S = ['(kicad_sch', '\t(version 20250114)', '\t(generator "eeschema")', '\t(generator_version "10.0")',
         '\t(uuid "%s")' % root, '\t(paper "A3")',
         '\t(title_block (title "Ultraboost: RP2350B CPC expansion card (MX4)") (rev "1") (comment 1 "Generated by hardware/kicad/gen_board.py - pins as firmware/src/pins.h"))',
         '\t(lib_symbols']
    for b in libs.values(): S.append('\t\t' + b)
    S.append('\t)')
    pin_net = {}
    for net, pins in NETS.items():
        for ref, p in pins:
            if ref == "U1":
                for num in MODPIN[p]: pin_net[(ref, str(num))] = net
            else: pin_net[(ref, p)] = net
    def place(ref, libid, value, fp, x, y, rot, su, on_board=True):
        pins = symbol_pins(libs[libid])
        S.append('\t(symbol (lib_id "%s") (at %.2f %.2f %d) (unit 1) (exclude_from_sim no) (in_bom yes) (on_board %s) (dnp no) (uuid "%s")' % (libid, x, y, rot, "yes" if on_board else "no", su))
        S.append('\t\t(property "Reference" "%s" (at %.2f %.2f 0) (effects (font (size 1.27 1.27))))' % (ref, x + 2.54, y - 2.54))
        S.append('\t\t(property "Value" "%s" (at %.2f %.2f 0) (effects (font (size 1.27 1.27))))' % (value, x + 2.54, y + 2.54))
        S.append('\t\t(property "Footprint" "%s" (at %.2f %.2f 0) (effects (font (size 1.27 1.27)) (hide yes)))' % (fp, x, y))
        S.append('\t\t(property "Datasheet" "" (at %.2f %.2f 0) (effects (font (size 1.27 1.27)) (hide yes)))' % (x, y))
        for num in pins: S.append('\t\t(pin "%s" (uuid "%s"))' % (num, uid()))
        S.append('\t\t(instances (project "ultraboost" (path "/%s" (reference "%s") (unit 1))))\n\t)' % (root, ref))
        a = math.radians(rot)
        for num, (px, py, pa) in pins.items():
            rx, ry = px * math.cos(a) - py * math.sin(a), px * math.sin(a) + py * math.cos(a)
            X, Y = x + rx, y - ry                           # the pin's end, on the sheet (y down)
            out = (pa + 180 + rot) % 360                    # away from the body (y up degrees)
            dx, dy = round(math.cos(math.radians(out))), round(math.sin(math.radians(out)))
            net = pin_net.get((ref, num))
            if net is None:
                S.append('\t(no_connect (at %.2f %.2f) (uuid "%s"))' % (X, Y, uid()))
                continue
            X2, Y2 = X + dx * 2.54, Y - dy * 2.54
            S.append('\t(wire (pts (xy %.2f %.2f) (xy %.2f %.2f)) (stroke (width 0) (type default)) (uuid "%s"))' % (X, Y, X2, Y2, uid()))
            just = "left bottom" if out in (0, 90) else "right bottom"
            S.append('\t(label "%s" (at %.2f %.2f %d) (effects (font (size 1.27 1.27)) (justify %s)) (uuid "%s"))' % (net, X2, Y2, out, just, uid()))
    for ref, (libid, value, fp, *_r) in PARTS.items():
        x, y, rot = SCH_POS[ref]
        place(ref, libid, value, fp, snap(x), snap(y), rot, sym_uuids[ref])
    for ref, (libid, value, fp, x, y) in SOCKETS.items():      # the module's socket: BOM only
        place(ref, libid, value, fp, snap(x), snap(y), 0, uid(), on_board=False)
    # PWR_FLAGs: the HDMI's +5 V pin is a power input; VBUS and GND are fed through passives
    for i, net in enumerate(("HDMI_5V", "VBUS", "GND", "+5V_CPC")):
        x, y = snap(330 + i * 15), snap(260)
        S.append('\t(symbol (lib_id "power:PWR_FLAG") (at %.2f %.2f 0) (unit 1) (exclude_from_sim no) (in_bom yes) (on_board yes) (dnp no) (uuid "%s")' % (x, y, uid()))
        S.append('\t\t(property "Reference" "#FLG0%d" (at %.2f %.2f 0) (effects (font (size 1.27 1.27)) (hide yes)))' % (i + 1, x, y - 3))
        S.append('\t\t(property "Value" "PWR_FLAG" (at %.2f %.2f 0) (effects (font (size 1.27 1.27))))' % (x, y - 4))
        S.append('\t\t(property "Footprint" "" (at %.2f %.2f 0) (effects (font (size 1.27 1.27)) (hide yes)))' % (x, y))
        S.append('\t\t(property "Datasheet" "" (at %.2f %.2f 0) (effects (font (size 1.27 1.27)) (hide yes)))' % (x, y))
        S.append('\t\t(pin "1" (uuid "%s"))' % uid())
        S.append('\t\t(instances (project "ultraboost" (path "/%s" (reference "#FLG0%d") (unit 1))))\n\t)' % (root, i + 1))
        S.append('\t(wire (pts (xy %.2f %.2f) (xy %.2f %.2f)) (stroke (width 0) (type default)) (uuid "%s"))' % (x, y, x, y + 2.54, uid()))
        S.append('\t(label "%s" (at %.2f %.2f 270) (effects (font (size 1.27 1.27)) (justify right bottom)) (uuid "%s"))' % (net, x, y + 2.54, uid()))
    S.append('\t(text "Header pin n = CPC expansion port pin n. Pin 1 is at the RIGHT end of J1 (seen from the component side,\\nheader at the bottom). Check it against your MX4 slot before soldering J1." (exclude_from_sim no) (at 255 30 0) (effects (font (size 1.8 1.8)) (justify left bottom)) (uuid "%s"))' % uid())
    S.append('\t(sheet_instances (path "/" (page "1")))\n\t(embedded_fonts no)\n)')
    open(path, "w", encoding="utf-8").write("\n".join(S) + "\n")
    return root

# ---------------------------------------------------------------- the PCB
X0, Y0 = 100.0, 100.0                     # the board's top left corner in KiCad's page
TRACK_W, CLEAR, VIA_D, VIA_DRILL, EDGE_CLEAR = 0.2, 0.2, 0.6, 0.3, 0.5
# power: the CPC's +5 V (the whole card's current) and the 3V3 to the I2C/SPI headers wider.
# VBUS and GND are planes (In2, In1) and pours.
# (class, width Freerouting routes at, full width afterwards, nets): 3V3 is routed at 0.4 so it
# passes easily between the module's pins, then made 0.5 wherever that keeps clear (centre_power)
POWER_CLASSES = [("Power5V", 0.8, 0.8, ["+5V_CPC"]), ("Power3V3", 0.4, 0.5, ["3V3"])]
TMDS_NETS = ["TMDS_" + l for l in ("CK-", "CK+", "D0-", "D0+", "D1-", "D1+", "D2-", "D2+")]

def P(x, y): return pcbnew.VECTOR2I(mm(X0 + x), mm(Y0 + y))

NC_NAMES = {}
def read_nc_names(sch):
    """the netlist KiCad makes from the schematic: the names of the single unconnected pins"""
    import subprocess
    net = os.path.join(OUT, "ultraboost.net")
    subprocess.run([KI.replace("share/kicad", "bin/kicad-cli.exe"), "sch", "export", "netlist", "--format", "kicadsexpr",
                    "-o", net, sch], check=True, capture_output=True)
    src = open(net).read(); os.remove(net)
    for blk in re.split(r'\n\t\t\(net\n', src)[1:]:
        name = re.search(r'\(name "([^"]*)"\)', blk).group(1)
        if name.startswith("unconnected-"):
            for ref, pin in re.findall(r'\(ref "([^"]+)"\)\s*\(pin "([^"]+)"\)', blk): NC_NAMES[(ref, pin)] = name

def build_board(sym_uuids):
    b = pcbnew.BOARD()
    b.SetCopperLayerCount(4)
    ds = b.GetDesignSettings()
    nc = ds.m_NetSettings.GetDefaultNetclass()
    nc.SetClearance(mm(CLEAR)); nc.SetTrackWidth(mm(TRACK_W)); nc.SetViaDiameter(mm(VIA_D)); nc.SetViaDrill(mm(VIA_DRILL))
    ds.m_CopperEdgeClearance = mm(EDGE_CLEAR)
    ns = ds.m_NetSettings
    for cname, wid, nets_ in [(c, w, n_) for (c, w, _f, n_) in POWER_CLASSES] + [("HDMI", TMDS_W, TMDS_NETS)]:
        pc = pcbnew.NETCLASS(cname); pc.SetTrackWidth(mm(wid)); pc.SetClearance(mm(CLEAR))
        pc.SetViaDiameter(mm(VIA_D)); pc.SetViaDrill(mm(VIA_DRILL))
        ns.SetNetclass(cname, pc)
        for n_ in nets_: ns.SetNetclassPatternAssignment("/" + n_, cname)
    b.SynchronizeNetsAndNetClasses(True)
    ds.m_SilkClearance = mm(0.15)            # silkscreen items must not even touch
    nets = {}
    for n in NETS:
        ni = pcbnew.NETINFO_ITEM(b, "/" + n); b.Add(ni); nets[n] = ni     # "/": as the schematic names them
    fps = {}
    for ref, (libid, value, fpid, x, y, rot) in PARTS.items():
        lib, name = fpid.split(":")
        path = os.path.join(OUT, "ultraboost.pretty") if lib == "ultraboost" else FPLIB + lib + ".pretty"
        fp = pcbnew.FootprintLoad(path, name)
        fp.SetFPID(pcbnew.LIB_ID(lib, name))
        fp.SetReference(ref); fp.SetValue(value)
        fp.SetOrientationDegrees(rot)
        fp.SetPosition(P(x, y))
        if ref == "D1":                               # its 'K' label: the logo is above (the band is drawn)
            g = fp.GraphicalItems()
            for i in range(g.size()):
                it = g[i].Cast()
                if it.GetClass() == "PCB_TEXT" and it.GetText() == "K": it.SetText("")
        b.Add(fp)
        fp.SetPath(pcbnew.KIID_PATH("/" + sym_uuids[ref]))
        fps[ref] = fp
    # nets onto pads; the pins the schematic marks unconnected get its "unconnected-(...)" names
    for (ref, num), name in NC_NAMES.items():
        ni = pcbnew.NETINFO_ITEM(b, name); b.Add(ni)
        for pad in fps[ref].Pads():
            if pad.GetNumber() == num: pad.SetNet(ni)
    for net, pins in NETS.items():
        for ref, p in pins:
            want = [str(n) for n in MODPIN[p]] if ref == "U1" else [p]
            for pad in fps[ref].Pads():
                if pad.GetNumber() in want: pad.SetNet(nets[net])
    # the outline
    R, k = CORNER_R, CORNER_R * (1 - 0.5 ** 0.5)          # the top corners rounded, radius R
    for (a, c) in (((R, 0), (W - R, 0)), ((W, R), (W, H)), ((W, H), (0, H)), ((0, H), (0, R))):
        s = pcbnew.PCB_SHAPE(b); s.SetShape(pcbnew.SHAPE_T_SEGMENT); s.SetLayer(pcbnew.Edge_Cuts)
        s.SetStart(P(*a)); s.SetEnd(P(*c)); s.SetWidth(mm(0.1)); b.Add(s)
    for (a, m, c) in (((0, R), (k, k), (R, 0)), ((W - R, 0), (W - k, k), (W, R))):
        s = pcbnew.PCB_SHAPE(b); s.SetShape(pcbnew.SHAPE_T_ARC); s.SetLayer(pcbnew.Edge_Cuts)
        s.SetArcGeometry(P(*a), P(*m), P(*c)); s.SetWidth(mm(0.1)); b.Add(s)
    for (x, y) in ((5, 5), (W - 3.5, 46.0)):                      # M3 holes (a bracket or standoffs)
        fp = pcbnew.FootprintLoad(FPLIB + "MountingHole.pretty", "MountingHole_3.2mm_M3")
        fp.SetReference("H%d" % (1 if x < 10 else 2)); fp.SetValue("M3"); fp.SetBoardOnly(True); fp.Reference().SetVisible(False)
        b.Add(fp); fp.SetPosition(P(x, y))
    for r in ("J4", "J5"): fps[r].Reference().SetVisible(False)        # titled "I2C" / "SPI" instead
    fps["J1"].Reference().SetPosition(P(J1X + 3.4, J1Y + 2.54)); fps["J1"].Reference().SetTextAngleDegrees(0)
    for r in ("R2", "R3"): fps[r].Reference().SetPosition(P(PARTS[r][3] + 9.8, PARTS[r][4]))
    fps["D1"].Reference().SetPosition(P(PARTS["D1"][3] - 2.6, PARTS["D1"][4]))
    return b, nets, fps

def add_text(b, s, x, y, size=1.0, layer=pcbnew.F_SilkS, rot=0):
    t = pcbnew.PCB_TEXT(b); t.SetText(s); t.SetPosition(P(x, y)); t.SetLayer(layer)
    t.SetTextSize(pcbnew.VECTOR2I(mm(size), mm(size))); t.SetTextThickness(mm(size * 0.15))
    if rot: t.SetTextAngleDegrees(rot)
    b.Add(t)
    return t

# The big name: logo_ultraboost.txt, the dots of "Ultraboost" in the Amstrad CPC 464's own font
# (rendered once from cpc464.ttf), drawn as one filled silkscreen shape: no font needed here,
# so KiCad never looks one up
LOGO_FILE = os.path.join(HERE, "logo_ultraboost.txt")
LOGO_X, LOGO_TOP, LOGO_DOT = 53.0, 41.15, 0.62     # centre x, top, one dot (mm)

def add_logo(b):
    rows = [l.strip() for l in open(LOGO_FILE) if not l.startswith("#") and l.strip()]
    w = max(len(r) for r in rows)
    x0 = LOGO_X - w * LOGO_DOT / 2
    ps = pcbnew.SHAPE_POLY_SET()
    for j, r in enumerate(rows):
        i = 0
        while i < len(r):
            if r[i] != "#": i += 1; continue
            k = i
            while k < len(r) and r[k] == "#": k += 1
            xa, xb = x0 + i * LOGO_DOT, x0 + k * LOGO_DOT     # a run of dots: one rectangle
            ya, yb = LOGO_TOP + j * LOGO_DOT, LOGO_TOP + (j + 1) * LOGO_DOT
            ps.NewOutline()
            for (x, y) in ((xa, ya), (xb, ya), (xb, yb), (xa, yb)): ps.Append(mm(X0 + x), mm(Y0 + y))
            i = k
    ps.Simplify()                       # the runs joined into letters
    ps.Fracture()                       # holes (the o's) as slits: a fillable outline
    for i in range(ps.OutlineCount()):  # a filled shape a letter (one shape holds one outline)
        one = pcbnew.SHAPE_POLY_SET(); one.AddOutline(ps.COutline(i))
        sh = pcbnew.PCB_SHAPE(b); sh.SetShape(pcbnew.SHAPE_T_POLY); sh.SetLayer(pcbnew.F_SilkS)
        sh.SetPolyShape(one); sh.SetFilled(True); sh.SetWidth(0)
        b.Add(sh)

# component values on the silkscreen: (x, y, angle) on the board, size 0.8 mm
VALUE_AT = {"C1": (35.0, 11.2, 0), "C2": (41.25, 11.2, 0), "D1": (57.08, 49.8, 0),
            "R1": (29.81, 17.3, 0), "SW1": (66.25, 10.2, 0), "SW2": (77.25, 10.2, 0),
            "R2": (71.31, 14.75, 0), "R3": (71.31, 21.75, 0),
            "U1": (UX, UY + 4.5, 0)}

def silk_values(fps):
    for ref, (x, y, a) in VALUE_AT.items():
        v = fps[ref].Value()
        v.SetLayer(pcbnew.F_SilkS); v.SetVisible(True)
        v.SetTextSize(pcbnew.VECTOR2I(mm(0.8), mm(0.8))); v.SetTextThickness(mm(0.12))
        v.SetPosition(P(x, y)); v.SetTextAngleDegrees(a)

def add_zone(b, net, layer, prio=0):
    z = pcbnew.ZONE(b); z.SetLayer(layer); z.SetNet(net); z.SetAssignedPriority(prio)
    o = z.Outline(); o.NewOutline()
    for (x, y) in ((0.3, 0.3), (W - 0.3, 0.3), (W - 0.3, H - 0.3), (0.3, H - 0.3)): o.Append(mm(X0 + x), mm(Y0 + y))
    z.SetLocalClearance(mm(CLEAR)); z.SetMinThickness(mm(0.2))
    z.SetPadConnection(pcbnew.ZONE_CONNECTION_THERMAL); z.SetThermalReliefGap(mm(0.3)); z.SetThermalReliefSpokeWidth(mm(0.4))
    b.Add(z); return z

def add_track(b, net, x1, y1, x2, y2, layer, w=TRACK_W):
    t = pcbnew.PCB_TRACK(b); t.SetStart(P(x1, y1)); t.SetEnd(P(x2, y2)); t.SetWidth(mm(w)); t.SetLayer(layer); t.SetNet(net); b.Add(t)

def add_via(b, net, x, y):
    v = pcbnew.PCB_VIA(b); v.SetPosition(P(x, y)); v.SetWidth(mm(VIA_D)); v.SetDrill(mm(VIA_DRILL)); v.SetNet(net)
    v.SetViaType(pcbnew.VIATYPE_THROUGH); b.Add(v)

def netof(pad): return pad.GetNetname().lstrip("/")

def plane_vias(b, nets, fps):
    """the SMD pads on a plane net: a via beside each (the planes are In1 GND, In2 VBUS), on the
    side (up, down, left, right) farthest from any other copper"""
    out = []
    allpads = [pad for fp in fps.values() for pad in fp.Pads()]
    for ref, fp in fps.items():
        for pad in fp.Pads():
            n = netof(pad)
            if n not in ("GND", "VBUS") or pad.GetAttribute() != pcbnew.PAD_ATTRIB_SMD: continue
            q = pad.GetPosition(); qx, qy = q.x / 1e6 - X0, q.y / 1e6 - Y0
            bb = pad.GetBoundingBox(); hx, hy = bb.GetWidth() / 2e6, bb.GetHeight() / 2e6
            best = None
            for (dx, dy) in ((0, -1), (0, 1), (-1, 0), (1, 0)):
                reach = (hx if dx else hy) + VIA_D / 2 + 0.25
                x, y = round((qx + dx * reach) / G) * G, round((qy + dy * reach) / G) * G
                d = min(x, y, W - x, H - y) - VIA_D / 2 - EDGE_CLEAR
                pt = pcbnew.VECTOR2I(mm(X0 + x), mm(Y0 + y))
                for o in allpads:
                    if o is pad: continue
                    poly = o.GetEffectivePolygon(pcbnew.F_Cu if o.IsOnLayer(pcbnew.F_Cu) else pcbnew.B_Cu, pcbnew.ERROR_INSIDE)
                    dd = (0 if poly.Contains(pt) else poly.SquaredDistance(pt) ** 0.5 / 1e6) - VIA_D / 2
                    if netof(o) == n: dd += 0.3
                    d = min(d, dd)
                for (_, vx, vy) in out: d = min(d, math.hypot(vx - x, vy - y) - VIA_D)
                if best is None or d > best[0]: best = (d, x, y)
            _, x, y = best
            add_via(b, nets[n], x, y)
            add_track(b, nets[n], qx, qy, x, y, pcbnew.F_Cu, 0.4)
            out.append((n, x, y))
    return out

# ---------------------------------------------------------------- the router
# A maze router on a 0.254 mm grid, F.Cu and B.Cu, with negotiated congestion (PathFinder):
# every net is routed by A*; cells other nets use cost more each round until no two nets touch.
# A track cell keeps its 8 neighbours for its own net (0.254 / 0.359 mm < 0.4 = width +
# clearance); a via takes a 3 x 3 block on both layers.
class Router:
    def __init__(self, b, fps, plane_vias):
        self.b = b
        self.nx, self.ny = int(W / G) + 1, int(H / G) + 1
        self.N = self.nx * self.ny
        self.netid = {n: i for i, n in enumerate(sorted(NETS))}
        self.netname = {i: n for n, i in self.netid.items()}
        FREE, BLOCK = -1, -2
        self.static = [[FREE] * self.N for _ in range(2)]
        self.viaok = [True] * self.N
        self.term = {}                                   # (ref, pad index) -> set of states
        self.pads = []
        for ref, fp in fps.items():
            for k, pad in enumerate(fp.Pads()):
                self.pads.append((ref, k, pad))
        for fp in self.b.GetFootprints():
            if fp.GetReference().startswith("H"):
                for pad in fp.Pads(): self.pads.append((fp.GetReference(), 0, pad))
        for (ref, k, pad) in self.pads:
            nid = self.netid.get(netof(pad), None) if pad.GetNetname() else None
            layers = [l for l, cu in ((0, pcbnew.F_Cu), (1, pcbnew.B_Cu)) if pad.IsOnLayer(cu)]
            if pad.GetAttribute() == pcbnew.PAD_ATTRIB_NPTH: layers = [0, 1]
            poly = pad.GetEffectivePolygon(pcbnew.F_Cu if 0 in layers else pcbnew.B_Cu, pcbnew.ERROR_INSIDE)
            bb = pad.GetBoundingBox()
            x0, y0 = (bb.GetLeft() / 1e6 - X0) - 1.2, (bb.GetTop() / 1e6 - Y0) - 1.2
            x1, y1 = (bb.GetRight() / 1e6 - X0) + 1.2, (bb.GetBottom() / 1e6 - Y0) + 1.2
            hole = pad.GetAttribute() in (pcbnew.PAD_ATTRIB_PTH, pcbnew.PAD_ATTRIB_NPTH)
            cells = set()
            for j in range(max(0, int(y0 / G)), min(self.ny, int(y1 / G) + 2)):
                for i in range(max(0, int(x0 / G)), min(self.nx, int(x1 / G) + 2)):
                    pt = pcbnew.VECTOR2I(mm(X0 + i * G), mm(Y0 + j * G))
                    inside = poly.Contains(pt)
                    d = 0.0 if inside else poly.SquaredDistance(pt) ** 0.5 / 1e6
                    c = j * self.nx + i
                    if d < 0.3 + 0.3 + 0.05: self.viaok[c] = False            # via ring 0.3 + clearance
                    lim = (0.25 if pad.GetAttribute() == pcbnew.PAD_ATTRIB_NPTH else CLEAR) + TRACK_W / 2 + 0.05
                    if d < lim:
                        for l in layers:
                            s = self.static[l][c]
                            if nid is None or pad.GetAttribute() == pcbnew.PAD_ATTRIB_NPTH: self.static[l][c] = BLOCK
                            elif s == FREE: self.static[l][c] = nid
                            elif s != nid: self.static[l][c] = BLOCK
                    if inside and nid is not None:
                        for l in layers: cells.add(l * self.N + c)
            if nid is not None:
                if not cells:                                  # a small pad: the nearest cell
                    q = pad.GetPosition(); i, j = round((q.x / 1e6 - X0) / G), round((q.y / 1e6 - Y0) / G)
                    for l in layers: cells.add(l * self.N + j * self.nx + i)
                self.term[(ref, k)] = (nid, cells)
        # the board edge
        for j in range(self.ny):
            for i in range(self.nx):
                x, y = i * G, j * G
                d = min(x, y, W - x, H - y)
                c = j * self.nx + i
                if d < EDGE_CLEAR + TRACK_W / 2: self.static[0][c] = self.static[1][c] = BLOCK
                if d < EDGE_CLEAR + VIA_D / 2: self.viaok[c] = False
        # the plane vias already placed (SMD pads on GND / VBUS)
        for (n, x, y) in plane_vias:
            nid = self.netid[n]
            ci, cj = round(x / G), round(y / G)
            for dj in range(-3, 4):
                for di in range(-3, 4):
                    i, j = ci + di, cj + dj
                    if not (0 <= i < self.nx and 0 <= j < self.ny): continue
                    c = j * self.nx + i
                    d = math.hypot(di, dj) * G
                    if d < 0.3 + CLEAR + TRACK_W / 2:
                        for l in (0, 1):
                            if self.static[l][c] not in (nid,): self.static[l][c] = BLOCK if self.static[l][c] != -1 or True else nid
                    if d < 0.8: self.viaok[c] = False
        self.netpins = {}
        for (ref, k), (nid, cells) in self.term.items(): self.netpins.setdefault(nid, []).append(cells)
        self.hist = [[0.0] * self.N for _ in range(2)]
        self.occ = [[0] * self.N for _ in range(2)]
        self.report = False
        self.route = {}                                   # nid -> (cells(list of states), vias(list of idx))

    def mark(self, nid, sign):
        cells, vias = self.route[nid][:2]
        nx = self.nx
        own = set()
        for s in cells:
            l, c = divmod(s, self.N)
            own.add((l, c))
        for c in vias:
            i, j = c % nx, c // nx
            for dj in (-1, 0, 1):
                for di in (-1, 0, 1):
                    if 0 <= i + di < nx and 0 <= j + dj < self.ny:
                        for l in (0, 1): own.add((l, c + dj * nx + di))
        infl = {}
        for (l, c) in own:
            i, j = c % nx, c // nx
            for dj in (-1, 0, 1):
                for di in (-1, 0, 1):
                    if 0 <= i + di < nx and 0 <= j + dj < self.ny:
                        infl[(l, c + dj * nx + di)] = 1
        for (l, c) in infl: self.occ[l][c] += sign
        return own

    def astar(self, nid, sources, targets, pres):
        nx, ny, N = self.nx, self.ny, self.N
        st, occ, hist, viaok = self.static, self.occ, self.hist, self.viaok
        tgt_xy = [(s % N % nx, s % N // nx) for s in targets]
        tx = sum(x for x, _ in tgt_xy) / len(tgt_xy); ty = sum(y for _, y in tgt_xy) / len(tgt_xy)
        tmin = min(tgt_xy, key=lambda p: abs(p[0] - tx) + abs(p[1] - ty))
        def h(c):
            x, y = c % nx, c // nx
            best = 1e9
            for (a, bq) in tgt_xy[:64]:
                dx, dy = abs(x - a), abs(y - bq)
                v = max(dx, dy) + 0.414 * min(dx, dy)
                if v < best: best = v
            return best
        dist = {}; prev = {}
        heap = []
        for s in sources:
            dist[s] = 0.0; heapq.heappush(heap, (h(s % N), 0.0, s))
        dirs = [(1, 0, 1.0), (-1, 0, 1.0), (0, 1, 1.0), (0, -1, 1.0), (1, 1, 1.414), (1, -1, 1.414), (-1, 1, 1.414), (-1, -1, 1.414)]
        expanded = 0
        while heap:
            f, g, s = heapq.heappop(heap)
            if g > dist.get(s, 1e18): continue
            if s in targets:
                path = [s]
                while path[-1] in prev: path.append(prev[path[-1]])
                return path[::-1]
            expanded += 1
            if expanded > 400000: return None
            l, c = divmod(s, N)
            x, y = c % nx, c // nx
            stl = st[l]
            for dx, dy, w in dirs:
                X, Y = x + dx, y + dy
                if not (0 <= X < nx and 0 <= Y < ny): continue
                c2 = Y * nx + X
                v = stl[c2]
                if v != -1 and v != nid: continue
                if dx and dy:
                    v1 = stl[y * nx + X]; v2 = stl[Y * nx + x]
                    if (v1 != -1 and v1 != nid) or (v2 != -1 and v2 != nid): continue
                pref = 1.0 + (0.35 if (l == 0 and dy and not dx) or (l == 1 and dx and not dy) else 0.0)
                cost = g + w * pref * (1.0 + hist[l][c2]) + pres * occ[l][c2]
                s2 = l * N + c2
                if cost < dist.get(s2, 1e18):
                    dist[s2] = cost; prev[s2] = s
                    heapq.heappush(heap, (cost + h(c2), cost, s2))
            # a via
            if viaok[c]:
                l2 = 1 - l
                ok = True
                for dj in (-1, 0, 1):
                    for di in (-1, 0, 1):
                        X, Y = x + di, y + dj
                        if not (0 <= X < nx and 0 <= Y < ny): ok = False; break
                        for ll in (0, 1):
                            v = st[ll][Y * nx + X]
                            if v != -1 and v != nid: ok = False
                    if not ok: break
                if ok:
                    s2 = l2 * N + c
                    pen = sum(occ[ll][c] for ll in (0, 1))
                    cost = g + 9.0 + pres * pen * 2 + 2.0 * (hist[0][c] + hist[1][c])
                    if cost < dist.get(s2, 1e18):
                        dist[s2] = cost; prev[s2] = s
                        heapq.heappush(heap, (cost + h(c), cost, s2))
        return None

    def route_net(self, nid, pres):
        pins = self.netpins[nid]
        # the pin nearest the others first
        tree = set(pins[0]); left = [set(p) for p in pins[1:]]
        cells = set(); vias = set(); paths = []
        while left:
            targets = set().union(*left)
            path = self.astar(nid, tree, targets, pres)
            if path is None: return False
            for a, bq in zip(path, path[1:]):
                if a % self.N == bq % self.N and a != bq: vias.add(a % self.N)
            cells.update(path); tree.update(path); paths.append(path)
            end = path[-1]
            for p in left:
                if end in p: tree.update(p); left.remove(p); break
        self.route[nid] = (sorted(cells), sorted(vias), paths)
        return True

    def conflicts(self):
        bad = {}
        for nid in self.route:
            own = self.mark(nid, -1)
            n = 0
            for (l, c) in own:
                if self.occ[l][c] > 0:
                    n += 1; self.hist[l][c] += 1.0
            self.mark(nid, +1)
            if n: bad[nid] = n
            if n and self.report:
                spots = sorted({(round((c % self.nx) * G, 1), round((c // self.nx) * G, 1), l) for (l, c) in own if self.occ[l][c] > 0})
                print("  %s: %s" % (self.netname[nid], spots[:6]))
        return bad

    def run(self, iters=60):
        nets = sorted(self.netpins, key=lambda n: self.span(n))
        pres = 0.6
        for it in range(iters):
            t0 = time.time()
            failed = []
            for nid in nets:
                if nid in self.route: self.mark(nid, -1); del self.route[nid]
                if len(self.netpins[nid]) < 2: continue
                if self.netname[nid] in ("GND", "VBUS"): continue   # the planes
                if not self.route_net(nid, pres): failed.append(self.netname[nid])
                else: self.mark(nid, +1)
            bad = self.conflicts()
            print("pass %d: %d nets in conflict, %d failed (%.1f s) %s" % (it, len(bad), len(failed), time.time() - t0,
                  ",".join(sorted(self.netname[n] for n in bad))[:150]), flush=True)
            if not bad and not failed: return True
            if it == iters - 2: self.report = True
            pres = min(pres * 1.4, 200.0)
            # the troubled nets go first next time
            nets.sort(key=lambda n: (-bad.get(n, 0), self.span(n)))
        return False

    def span(self, nid):
        xs = []; ys = []
        for cells in self.netpins[nid]:
            s = next(iter(cells)) % self.N; xs.append(s % self.nx); ys.append(s // self.nx)
        return (max(xs) - min(xs)) + (max(ys) - min(ys))

    def emit(self, nets):
        layer = (pcbnew.F_Cu, pcbnew.B_Cu)
        N, nx = self.N, self.nx
        for nid, (cells, vias, paths) in self.route.items():
            net = nets[self.netname[nid]]
            segs = set()
            for path in paths:
                for a, c in zip(path, path[1:]):
                    la, ca = divmod(a, N); lc, cc = divmod(c, N)
                    if la != lc: continue                          # a via
                    x1, y1, x2, y2 = ca % nx, ca // nx, cc % nx, cc // nx
                    if (x2, y2) < (x1, y1): x1, y1, x2, y2 = x2, y2, x1, y1
                    segs.add((la, x1, y1, x2, y2))
            for (l, x1, y1, x2, y2) in merge_segments(segs):
                add_track(self.b, net, x1 * G, y1 * G, x2 * G, y2 * G, layer[l])
            for c in vias:
                add_via(self.b, net, (c % nx) * G, (c // nx) * G)

def merge_segments(segs):
    by_dir = {}
    for (l, x1, y1, x2, y2) in segs:
        d = (x2 - x1, y2 - y1)
        by_dir.setdefault((l, d), set()).add((x1, y1))
    out = []
    for (l, (dx, dy)), starts in by_dir.items():
        for (x, y) in starts:
            if (x - dx, y - dy) in starts: continue          # not the start of a run
            n = 0
            while (x + (n + 1) * dx, y + (n + 1) * dy) in starts: n += 1
            out.append((l, x, y, x + (n + 1) * dx, y + (n + 1) * dy))
    return out

# ---------------------------------------------------------------- the HDMI traces
# Routed here, not by Freerouting, as four coupled differential pairs (clock, D0, D1, D2): each
# pair side by side TMDS_S apart (centre to centre) over the GND plane (In1) on F.Cu, fanning out
# only for the last few mm at the breakout's header and at the module's pins. Lengths:
#   - within a pair, matched by a small bump in the shorter half (skew matters most);
#   - between pairs, matched by serpentines of the whole pair.
# A row of GND stitching vias runs between neighbouring pairs; the F.Cu GND pour fills between.
# Every corner is an arc: a pair's two halves turn on the same centre (radius TMDS_RC -/+ half
# the spacing). Locked, so Freerouting routes round them.
TMDS_W = 0.2                              # track width
TMDS_S = 0.42                             # a pair's centre-to-centre spacing: a 0.22 mm gap
TMDS_RC = 1.0                             # the radius a pair turns on (its centre line)
TMDS_FAN_R = 0.5                          # corners where a pair fans out to its pins
PAIR_BUMP_W, PAIR_BUMP_R, PAIR_BUMP_HMAX = 2.0, 0.6, 4.5       # serpentines of a whole pair
SKEW_BUMP_W, SKEW_BUMP_R, SKEW_BUMP_HMAX = 0.6, 0.25, 1.8      # a bump in one half of a pair
TMDS_EXTRA = 4.0                          # every pair gets at least this much serpentine

def upad(name):                           # a module pad's place (board mm)
    (c, r), _ = MODPAD[MODPIN[name][0]]
    return (UX + (c - 4.5) * 2.54, UY + (r - 4.5) * 2.54)

def hpin(n): return (DVIX, DVIY + (n - 1) * 2.54)  # the breakout's header pin n

def pair_specs():
    """Each pair: its two nets (a = the header's upper pin, b = lower), the centre line from the
    header end to the module end, the two halves' tails from the centre line's end to their pads,
    where its serpentines go (centre-line segment, the x range) and where a skew bump may go."""
    g = {n: upad("GP%d" % n) for n in range(12, 20)}
    x0 = g[12][0]; c1 = g[13][0]; c2 = g[18][0]
    r6, r7, r8, r9 = g[12][1], g[14][1], g[15][1], g[17][1]
    s2 = TMDS_S / 2
    hx = hpin(1)[0]
    xs = hx + 0.89 + (1.27 - s2)            # where a pair's halves meet after the header
    lane = lambda n: hpin(n)[1] + 1.27      # a pair's centre line at the header: between its pins
    xsplit = x0 - 2.866                     # where the left-side pairs fan out to the pads
    jog = 0.425
    P = []
    # clock: GP12 (outer, row 6) and GP13 (inner, row 7: out between rows 6 and 7)
    ym = (r6 + (r6 + r7) / 2) / 2
    P.append(dict(nets=("TMDS_CK-", "TMDS_CK+"), pins=(1, 2),
        centre=[(xs, lane(1)), (x0 - 5.27, lane(1)), (x0 - 5.27, ym), (xsplit, ym)],
        tails=([(xsplit + jog, r6), g[12]],
               [(xsplit + jog, (r6 + r7) / 2), (x0 + 1.27, (r6 + r7) / 2), g[13]]),
        bumps=(0, xs + 1.0, x0 - 7.2), skew=(1, lane(1) + 2.2, ym - 2.2)))
    # D0: GP14, GP15 (outer, rows 7 and 8)
    ym = (r7 + r8) / 2
    P.append(dict(nets=("TMDS_D0-", "TMDS_D0+"), pins=(4, 5),
        centre=[(xs, lane(4)), (x0 - 6.77, lane(4)), (x0 - 6.77, ym), (xsplit, ym)],
        tails=([(xsplit + (r8 - r7) / 2 - s2, r7), g[14]], [(xsplit + (r8 - r7) / 2 - s2, r8), g[15]]),
        bumps=(0, xs + 1.0, x0 - 8.7), skew=(2, x0 - 5.5, xsplit - 0.4)))
    # D1: GP16 (inner, row 8: down between columns 0 and 1), GP17 (outer, row 9)
    cx = (x0 + 1.27 + c1) / 2
    yt = r9 + 4.49
    xu = x0 - 2.77
    P.append(dict(nets=("TMDS_D1-", "TMDS_D1+"), pins=(7, 8),
        centre=[(xs, lane(7)), (xu, lane(7)), (xu, yt), (cx, yt), (cx, r9 + 2.19)],
        tails=([(x0 + 1.27, r9 + 2.19 - jog), (x0 + 1.27, (r8 + r9) / 2), g[16]],
               [(c1, r9 + 2.19 - jog), g[17]]),
        bumps=(0, xs + 1.0, x0 - 8.2), skew=(2, xu + 1.3, cx - 1.3)))
    # D2: GP18 (inner, row 8: down between columns 1 and 2), GP19 (outer, row 9)
    cx = (c1 + 1.27 + c2) / 2
    P.append(dict(nets=("TMDS_D2-", "TMDS_D2+"), pins=(10, 11),
        centre=[(xs, lane(10)), (cx, lane(10)), (cx, r9 + 2.19)],
        tails=([(c1 + 1.27, r9 + 2.19 - jog), (c1 + 1.27, (r8 + r9) / 2), g[18]],
               [(c2, r9 + 2.19 - jog), g[19]]),
        bumps=(0, xs + 1.0, x0 - 4.5), skew=(1, r9 + 3.4, lane(10) - 1.2)))
    return P

def plen(pts): return sum(math.hypot(b[0] - a[0], b[1] - a[1]) for a, b in zip(pts, pts[1:]))

def unit(dx, dy):
    L = math.hypot(dx, dy); return (dx / L, dy / L)

def offset_line(pts, off):
    """the polyline moved sideways by off (left of the direction of travel, y down: (-dy, dx))"""
    n = []
    for a, b in zip(pts, pts[1:]):
        ux, uy = unit(b[0] - a[0], b[1] - a[1]); n.append((-uy, ux))
    out = [(pts[0][0] + n[0][0] * off, pts[0][1] + n[0][1] * off)]
    for i in range(1, len(pts) - 1):
        n1, n2 = n[i - 1], n[i]
        k = 1 + n1[0] * n2[0] + n1[1] * n2[1]
        out.append((pts[i][0] + off * (n1[0] + n2[0]) / k, pts[i][1] + off * (n1[1] + n2[1]) / k))
    out.append((pts[-1][0] + n[-1][0] * off, pts[-1][1] + n[-1][1] * off))
    return out

def insert_bumps(pts, radii, seg, side, h, k, w, r, s0, s1):
    """k bumps of height h (side: the unit normal they stand out to) on segment seg, starting at
    coordinate s0 along the segment's axis (s1 the end of the room); radii parallel to pts"""
    a, b = pts[seg], pts[seg + 1]
    L = math.hypot(b[0] - a[0], b[1] - a[1]); ux, uy = (b[0] - a[0]) / L, (b[1] - a[1]) / L
    horiz = abs(ux) > 0.5
    sgn = 1 if (ux + uy) > 0 else -1
    lo = (s0 - (a[0] if horiz else a[1])) * sgn
    hi = (s1 - (a[0] if horiz else a[1])) * sgn
    lo, hi = max(0.0, min(lo, hi)), min(L, max(lo, hi))
    if k * 2 * w - w > hi - lo + 1e-9: raise RuntimeError("no room for %d bumps on a %.1f mm stretch" % (k, hi - lo))
    nx, ny = side
    P2, R2 = list(pts[:seg + 1]), list(radii[:seg + 1])
    for j in range(k):
        s = lo + j * 2 * w
        p0 = (a[0] + ux * s, a[1] + uy * s)
        p1 = (p0[0] + nx * h, p0[1] + ny * h)
        p2 = (p1[0] + ux * w, p1[1] + uy * w)
        p3 = (p2[0] - nx * h, p2[1] - ny * h)
        P2 += [p0, p1, p2, p3]; R2 += [r, r, r, r]
    return P2 + list(pts[seg + 1:]), R2 + list(radii[seg + 1:])

def rounded_r(pts, radii):
    """lines and arcs: corner i an arc of radius radii[i] (less where its sides are too short:
    two corners share a side in proportion to what they want)"""
    n = len(pts)
    th, tw = [0.0] * n, [0.0] * n
    d = []
    for a, b in zip(pts, pts[1:]): d.append(unit(b[0] - a[0], b[1] - a[1]) if math.hypot(b[0] - a[0], b[1] - a[1]) > 1e-9 else (0.0, 0.0))
    for i in range(1, n - 1):
        c = max(-1.0, min(1.0, d[i - 1][0] * d[i][0] + d[i - 1][1] * d[i][1]))
        th[i] = math.acos(c)
        tw[i] = radii[i] * math.tan(th[i] / 2) if th[i] > 1e-6 else 0.0
    for i in range(n - 1):                      # a side shared by two corners: scale them down
        L = math.hypot(pts[i + 1][0] - pts[i][0], pts[i + 1][1] - pts[i][1])
        need = tw[i] + tw[i + 1]
        if need > L * 0.999 and need > 0:
            f = L * 0.999 / need; tw[i] *= f; tw[i + 1] *= f
    out, cur = [], pts[0]
    for i in range(1, n - 1):
        if tw[i] < 1e-6: continue
        d1, d2 = d[i - 1], d[i]; p = pts[i]; t = tw[i]; r = t / math.tan(th[i] / 2)
        A = (p[0] - d1[0] * t, p[1] - d1[1] * t); B = (p[0] + d2[0] * t, p[1] + d2[1] * t)
        cr = d1[0] * d2[1] - d1[1] * d2[0]
        nrm = (-d1[1], d1[0]) if cr > 0 else (d1[1], -d1[0])
        C = (A[0] + nrm[0] * r, A[1] + nrm[1] * r)
        bl = math.hypot(p[0] - C[0], p[1] - C[1])
        M = (C[0] + (p[0] - C[0]) / bl * r, C[1] + (p[1] - C[1]) / bl * r)
        out.append(("L", cur, A)); out.append(("A", A, M, B, r * th[i])); cur = B
    out.append(("L", cur, pts[-1]))
    return out

def rlen(parts):
    return sum(math.hypot(q[2][0] - q[1][0], q[2][1] - q[1][1]) if q[0] == "L" else q[4] for q in parts)

def build_pair(sp, E, k, skew_h, skew_k):
    """the pair's two halves as (points, radii), E (with k bumps) of serpentine on the centre
    line, a skew bump of skew_h (skew_k bumps) in the shorter half (None: not yet known)"""
    s2 = TMDS_S / 2
    C = list(sp["centre"]); RC = [0.0] + [TMDS_RC] * (len(C) - 2) + [0.0]
    seg, b0, b1 = sp["bumps"]
    if E > 1e-9:
        C, RC = insert_bumps(C, RC, seg, (0, -1), E / (2 * k), k, PAIR_BUMP_W, PAIR_BUMP_R, b0, b1)
    halves = []
    for side, off in ((0, -s2), (1, s2)):
        M = offset_line(C, off)
        R = [0.0]
        for i in range(1, len(C) - 1):        # a half on the inside of a turn: the smaller radius
            d1 = unit(C[i][0] - C[i - 1][0], C[i][1] - C[i - 1][1]); d2 = unit(C[i + 1][0] - C[i][0], C[i + 1][1] - C[i][1])
            ins = (d2[0] - d1[0], d2[1] - d1[1])
            o = (M[i][0] - C[i][0], M[i][1] - C[i][1])
            R.append(RC[i] - s2 if o[0] * ins[0] + o[1] * ins[1] > 0 else RC[i] + s2)
        R.append(TMDS_FAN_R)
        n = sp["pins"][side]
        hp = hpin(n)
        fan = [hp, (hp[0] + 0.89, hp[1])]        # out of the header pin, then 45 degrees to the pair
        pts = fan + M + sp["tails"][side]
        radii = [0.0, TMDS_FAN_R] + [TMDS_FAN_R] + R[1:-1] + [TMDS_FAN_R] + [TMDS_FAN_R] * (len(sp["tails"][side]) - 1) + [0.0]
        radii = radii[:len(pts) - 1] + [0.0]
        halves.append([pts, radii, len(fan)])   # the centre line's segment i is the half's segment len(fan) + i
    return halves

def pair_lengths(h): return [rlen(rounded_r(p, r)) for p, r, _ in h]

def skew_side(h, short, ci):
    """the unit normal pointing away from the other half, at centre-line segment ci"""
    p, _r, f = h[short]; q, _s, g = h[1 - short]
    a0, a1 = p[f + ci], p[f + ci + 1]; b0, b1 = q[g + ci], q[g + ci + 1]
    u = unit(a1[0] - a0[0], a1[1] - a0[1]); n = (-u[1], u[0])     # square to the segment
    am = ((a0[0] + a1[0]) / 2, (a0[1] + a1[1]) / 2); bm = ((b0[0] + b1[0]) / 2, (b0[1] + b1[1]) / 2)
    return n if n[0] * (am[0] - bm[0]) + n[1] * (am[1] - bm[1]) > 0 else (-n[0], -n[1])

def tune_pair(sp, E, k):
    """the pair with E of serpentine, its halves made equal: (halves, length)"""
    h = build_pair(sp, E, k, None, None)
    La, Lb = pair_lengths(h)
    if abs(La - Lb) < 1e-5: return h, max(La, Lb)
    short = 0 if La < Lb else 1
    seg, s0, s1 = sp["skew"]
    # the skew segment in the half: the centre line's segment, shifted by the serpentine's points
    ci = seg if seg <= sp["bumps"][0] or E < 1e-9 else seg + 4 * k
    side = skew_side(h, short, ci)
    want = abs(La - Lb)
    kk = max(1, math.ceil(want / (2 * SKEW_BUMP_HMAX) - 1e-9))
    hs = want / (2 * kk)
    for _ in range(30):
        p, r, f = h[short]
        p2, r2 = insert_bumps(p, r, f + ci, side, hs, kk, SKEW_BUMP_W, SKEW_BUMP_R, s0, s1)
        L2 = rlen(rounded_r(p2, r2)); L1 = (La, Lb)[1 - short]
        if abs(L2 - L1) < 1e-5: break
        hs += (L1 - L2) / (2 * kk)
    h[short] = [p2, r2, h[short][2]]
    return h, L1

TMDS_LENGTHS = {}
TMDS_STITCH = []                          # (x, y) of the GND stitching vias
def route_tmds(b, nets):
    specs = pair_specs()
    base = [tune_pair(sp, 0.0, 1)[1] for sp in specs]
    target = max(base) + TMDS_EXTRA
    for sp, L0 in zip(specs, base):
        E = target - L0
        k = max(1, math.ceil(E / (2 * PAIR_BUMP_HMAX) - 1e-9))
        for _ in range(30):
            h, L = tune_pair(sp, E, k)
            if abs(L - target) < 1e-5: break
            E += target - L
        for (pts, radii, _f), net in zip(h, sp["nets"]):
            parts = rounded_r(pts, radii)
            TMDS_LENGTHS[net] = rlen(parts)
            for q in parts:
                if q[0] == "L":
                    if math.hypot(q[2][0] - q[1][0], q[2][1] - q[1][1]) < 1e-6: continue
                    t = pcbnew.PCB_TRACK(b); t.SetStart(P_(q[1])); t.SetEnd(P_(q[2]))
                else:
                    t = pcbnew.PCB_ARC(b); t.SetStart(P_(q[1])); t.SetMid(P_(q[2])); t.SetEnd(P_(q[3]))
                t.SetWidth(mm(TMDS_W)); t.SetLayer(pcbnew.F_Cu); t.SetNet(nets[net]); t.SetLocked(True); b.Add(t)
    # GND stitching vias between neighbouring pairs, and below the last (2.5 mm apart)
    lanes = [sp["centre"][0][1] for sp in specs]
    ends = [sp["bumps"][2] for sp in specs]
    for i, y in enumerate(lanes):
        if i == 0: continue
        yv = lanes[i - 1] + 1.07
        x = 19.5
        while x <= min(ends[i - 1], ends[i]) + 0.5:
            TMDS_STITCH.append((x, yv)); x += 2.5
    x = 19.5
    while x <= ends[-1] + 0.5:
        TMDS_STITCH.append((x, lanes[-1] + 1.07)); x += 2.5
    for (x, y) in TMDS_STITCH:
        v = pcbnew.PCB_VIA(b); v.SetPosition(P(x, y)); v.SetWidth(mm(VIA_D)); v.SetDrill(mm(VIA_DRILL))
        v.SetNet(nets["GND"]); v.SetViaType(pcbnew.VIATYPE_THROUGH); v.SetLocked(True); b.Add(v)
    print("HDMI pairs: " + ", ".join("%s %.3f" % (n[5:], L) for n, L in sorted(TMDS_LENGTHS.items())) + " mm; %d stitching vias" % len(TMDS_STITCH), flush=True)

def P_(pt): return P(pt[0], pt[1])

# ---------------------------------------------------------------- every trace rounded
# Freerouting's corners, each made an arc tangent to both sides (radius 1.0, 0.6 or 0.3 mm: the
# biggest that keeps CLEAR from every other net's copper on that layer and EDGE_CLEAR from the
# board edge; a corner none fits stays as it is). Only a corner where exactly two tracks of a
# net meet, not on a pad or a via. Each side gives at most half its length.
ROUND_RADII = (1.0, 0.6, 0.3, 0.2, 0.12)

def centre_power(b):
    """A power track Freerouting narrowed to pass between pads: moved to the middle of that gap
    and made as wide as its net class (or as wide as the gap allows), when it then keeps CLEAR
    from everything: the tracks either side follow its ends"""
    nm = 1e6
    want = {}
    for cname, _route, full_w, nets_ in POWER_CLASSES:
        for n_ in nets_: want["/" + n_] = full_w
    pads = []
    for fp in b.GetFootprints():
        for p in fp.Pads():
            sz = max(p.GetSize(pcbnew.F_Cu).x, p.GetSize(pcbnew.F_Cu).y) / nm
            pads.append((p.GetNetCode(), p.GetPosition(), sz / 2, p))
    def poly_of(item, layer):
        ps = pcbnew.SHAPE_POLY_SET(); item.TransformShapeToPolygon(ps, layer, 0, 5000, pcbnew.ERROR_INSIDE); return ps
    def ok_clear(items):
        """each of the items keeps CLEAR from every other net's copper on its layer"""
        for it in items:
            l = it.GetLayer(); net = it.GetNetCode(); aps = poly_of(it, l)
            pts = []
            for o in range(aps.OutlineCount()):
                ch = aps.COutline(o); pts += [ch.CPoint(i) for i in range(ch.PointCount())]
            for other in list(b.GetTracks()):
                if other.GetNetCode() == net: continue
                if other.GetClass() != "PCB_VIA" and other.GetLayer() != l: continue
                bb = other.GetBoundingBox()
                if bb.GetRight() < min(q.x for q in pts) - 1e6 or bb.GetLeft() > max(q.x for q in pts) + 1e6: continue
                if bb.GetBottom() < min(q.y for q in pts) - 1e6 or bb.GetTop() > max(q.y for q in pts) + 1e6: continue
                ops = poly_of(other, l)
                if min(ops.SquaredDistance(q) for q in pts) ** 0.5 < CLEAR * nm - 1000: return False
            for (pn, pc, pr, pad) in pads:
                if pn == net or not pad.IsOnLayer(l): continue
                if min(math.hypot(q.x - pc.x, q.y - pc.y) for q in pts) / nm > pr + CLEAR + 0.5: continue
                ops = poly_of(pad, l)
                if min(ops.SquaredDistance(q) for q in pts) ** 0.5 < CLEAR * nm - 1000: return False
        return True
    fixed = 0
    for t in list(b.GetTracks()):
        if t.GetClass() != "PCB_TRACK" or t.IsLocked() or t.GetNetname() not in want: continue
        full = want[t.GetNetname()]
        if t.GetWidth() >= mm(full) - 1000: continue
        w_in = t.GetWidth()
        t.SetWidth(mm(full))                    # full width where it is, if that keeps clear
        if ok_clear([t]): fixed += 1; continue
        t.SetWidth(w_in)
        s0, e0 = t.GetStart(), t.GetEnd()
        L = math.hypot(e0.x - s0.x, e0.y - s0.y)
        if L < 1000: continue
        ux, uy = (e0.x - s0.x) / L, (e0.y - s0.y) / L; nx, ny = -uy, ux
        top = bot = None                        # the gap: the nearest pad edges either side
        for (pn, pc, pr, pad) in pads:
            if pn == t.GetNetCode() or not pad.IsOnLayer(t.GetLayer()): continue
            along = ((pc.x - s0.x) * ux + (pc.y - s0.y) * uy) / nm
            if along < -pr or along > L / nm + pr: continue
            d = ((pc.x - s0.x) * nx + (pc.y - s0.y) * ny) / nm
            if d > 0 and (top is None or d - pr < top): top = d - pr
            if d < 0 and (bot is None or d + pr > bot): bot = d + pr
        if top is None or bot is None or top - bot > 3.0: continue
        shift = (top + bot) / 2
        width = min(full, top - bot - 2 * CLEAR - 0.02)
        if width <= t.GetWidth() / nm + 0.01: continue
        # move it and the tracks sharing its ends
        nb = []
        for o in b.GetTracks():
            if o is t or o.GetClass() != "PCB_TRACK" or o.GetNetCode() != t.GetNetCode() or o.GetLayer() != t.GetLayer(): continue
            for end, setter in ((o.GetStart(), o.SetStart), (o.GetEnd(), o.SetEnd)):
                if end == s0 or end == e0: nb.append((o, setter, end))
        dx, dy = int(round(nx * shift * nm)), int(round(ny * shift * nm))
        s1 = pcbnew.VECTOR2I(s0.x + dx, s0.y + dy); e1 = pcbnew.VECTOR2I(e0.x + dx, e0.y + dy)
        w0 = t.GetWidth()
        t.SetStart(s1); t.SetEnd(e1); t.SetWidth(mm(width))
        for (o, setter, end) in nb: setter(s1 if end == s0 else e1)
        if ok_clear([t] + [o for (o, _s, _e) in nb]):
            fixed += 1
        else:                                   # it does not fit: as it was
            t.SetStart(s0); t.SetEnd(e0); t.SetWidth(w0)
            for (o, setter, end) in nb: setter(end)
    narrow = sum(1 for t in b.GetTracks() if t.GetClass() == "PCB_TRACK" and t.GetNetname() in want and t.GetWidth() < mm(want[t.GetNetname()]) - 1000)
    print("power tracks made full width: %d (%d still narrower: no room)" % (fixed, narrow), flush=True)

def merge_stubs(b, longest=0.1):
    """Freerouting leaves pieces of track a few hundredths of a mm long between two bends. Each
    such piece (both its ends shared with exactly one other track, no pad or via there) goes:
    the two tracks either side meet at its middle instead, one corner that can be rounded"""
    nm = 1e6
    vias = {(t.GetNetCode(), t.GetPosition().x, t.GetPosition().y) for t in b.GetTracks() if t.GetClass() == "PCB_VIA"}
    pads = {}
    for fp in b.GetFootprints():
        for p in fp.Pads():
            for l in (pcbnew.F_Cu, pcbnew.B_Cu):
                if p.IsOnLayer(l):
                    ps = pcbnew.SHAPE_POLY_SET(); p.TransformShapeToPolygon(ps, l, 0, 5000, pcbnew.ERROR_INSIDE)
                    pads.setdefault((p.GetNetCode(), l), []).append(ps)
    merged = 0
    while True:
        segs = [t for t in b.GetTracks() if t.GetClass() == "PCB_TRACK" and not t.IsLocked()]
        ends = {}
        for t in segs:
            for e in (t.GetStart(), t.GetEnd()):
                ends.setdefault((t.GetNetCode(), t.GetLayer(), e.x, e.y), []).append(t)
        def free_joint(t, e):
            k = (t.GetNetCode(), t.GetLayer(), e.x, e.y)
            return (len(ends.get(k, [])) == 2 and (t.GetNetCode(), e.x, e.y) not in vias
                    and not any(ps.SquaredDistance(e) == 0 for ps in pads.get((t.GetNetCode(), t.GetLayer()), [])))
        done = False
        for t in segs:
            s, e = t.GetStart(), t.GetEnd()
            if math.hypot(e.x - s.x, e.y - s.y) / nm >= longest: continue
            if not (free_joint(t, s) and free_joint(t, e)): continue
            o1 = [u for u in ends[(t.GetNetCode(), t.GetLayer(), s.x, s.y)] if u is not t][0]
            o2 = [u for u in ends[(t.GetNetCode(), t.GetLayer(), e.x, e.y)] if u is not t][0]
            if o1 is o2: continue
            m = pcbnew.VECTOR2I((s.x + e.x) // 2, (s.y + e.y) // 2)
            (o1.SetStart if o1.GetStart() == s else o1.SetEnd)(m)
            (o2.SetStart if o2.GetStart() == e else o2.SetEnd)(m)
            b.Remove(t)
            merged += 1; done = True
            break                               # the joints changed: look again
        if not done: break
    print("merged %d stubs under %.2f mm" % (merged, longest), flush=True)

def round_all(b):
    merge_stubs(b)
    nm = 1e6
    def poly_of(item, layer):
        ps = pcbnew.SHAPE_POLY_SET()
        item.TransformShapeToPolygon(ps, layer, 0, 5000, pcbnew.ERROR_INSIDE)
        return ps
    def bbox(ps):
        xs, ys = [], []
        for o in range(ps.OutlineCount()):
            ch = ps.COutline(o)
            for i in range(ch.PointCount()):
                q = ch.CPoint(i); xs.append(q.x); ys.append(q.y)
        return (min(xs), min(ys), max(xs), max(ys)) if xs else (0, 0, 0, 0)
    def pts_of(ps):
        out = []
        for o in range(ps.OutlineCount()):
            ch = ps.COutline(o)
            out += [ch.CPoint(i) for i in range(ch.PointCount())]
        return out
    layers = (pcbnew.F_Cu, pcbnew.B_Cu)
    obst = {l: [] for l in layers}                  # (net code, polygon, bbox)
    via_at = set(); pads_of = {}
    for t in b.GetTracks():
        if t.GetClass() == "PCB_VIA":
            via_at.add((t.GetNetCode(), t.GetPosition().x, t.GetPosition().y))
            for l in layers:
                ps = poly_of(t, l); obst[l].append((t.GetNetCode(), ps, bbox(ps)))
            continue
        if t.GetLayer() in obst:
            ps = poly_of(t, t.GetLayer()); obst[t.GetLayer()].append((t.GetNetCode(), ps, bbox(ps)))
    for fp in b.GetFootprints():
        for pad in fp.Pads():
            for l in layers:
                if not pad.IsOnLayer(l): continue
                ps = poly_of(pad, l)
                obst[l].append((pad.GetNetCode(), ps, bbox(ps)))
                pads_of.setdefault((pad.GetNetCode(), l), []).append(ps)
    def clear_of(net, layer, arc_ps, box):
        m = int((CLEAR + 0.05) * nm)
        bx0, by0, bx1, by1 = box[0] - m, box[1] - m, box[2] + m, box[3] + m
        pts = pts_of(arc_ps)
        for (n2, ps2, bb2) in obst[layer]:
            if n2 == net or bb2[2] < bx0 or bb2[0] > bx1 or bb2[3] < by0 or bb2[1] > by1: continue
            if min(ps2.SquaredDistance(q) for q in pts) ** 0.5 < CLEAR * nm - 1000: return False
            if min(arc_ps.SquaredDistance(q) for q in pts_of(ps2)) ** 0.5 < CLEAR * nm - 1000: return False
        for q in pts:                                # the board edge (straight sides; corners rounded)
            x, y = q.x / nm - X0, q.y / nm - Y0
            if min(x, y, W - x, H - y) < EDGE_CLEAR: return False
        return True
    # the joints
    ends = {}
    segs = [t for t in b.GetTracks() if t.GetClass() == "PCB_TRACK" and not t.IsLocked() and t.GetLayer() in obst]
    for t in segs:
        for e in (t.GetStart(), t.GetEnd()):
            ends.setdefault((t.GetNetCode(), t.GetLayer(), e.x, e.y), []).append(t)
    done = skipped = 0
    for (net, layer, x, y), ts in ends.items():
        if len(ts) != 2 or ts[0] is ts[1] or (net, x, y) in via_at: continue
        V = pcbnew.VECTOR2I(x, y)
        if any(ps.SquaredDistance(V) == 0 for ps in pads_of.get((net, layer), [])): continue
        s1, s2 = ts
        p0 = s1.GetEnd() if s1.GetStart() == V else s1.GetStart()
        p1 = s2.GetEnd() if s2.GetStart() == V else s2.GetStart()
        l1 = math.hypot(x - p0.x, y - p0.y) / nm; l2 = math.hypot(p1.x - x, p1.y - y) / nm
        if l1 < 0.05 or l2 < 0.05: continue
        d1 = ((x - p0.x) / nm / l1, (y - p0.y) / nm / l1); d2 = ((p1.x - x) / nm / l2, (p1.y - y) / nm / l2)
        th = math.acos(max(-1.0, min(1.0, d1[0] * d2[0] + d1[1] * d2[1])))
        if th < 0.02 or th > math.radians(170): continue
        tn = math.tan(th / 2)
        w = min(s1.GetWidth(), s2.GetWidth())
        # a side whose far end is another corner gives this corner half of it; one that ends at a
        # pad, a via or a junction is this corner's alone
        def share(pt):
            k = (net, layer, pt.x, pt.y)
            corner = len(ends.get(k, [])) == 2 and (net, pt.x, pt.y) not in via_at and                 not any(ps.SquaredDistance(pt) == 0 for ps in pads_of.get((net, layer), []))
            return 0.5 if corner else 0.98
        tmax = min(l1 * share(p0), l2 * share(p1))
        ok = False
        for R in ROUND_RADII:
            r = min(R, tmax / tn)
            if r < 0.05: break
            t_ = r * tn
            A = pcbnew.VECTOR2I(int(round(x - d1[0] * t_ * nm)), int(round(y - d1[1] * t_ * nm)))
            B = pcbnew.VECTOR2I(int(round(x + d2[0] * t_ * nm)), int(round(y + d2[1] * t_ * nm)))
            cr = d1[0] * d2[1] - d1[1] * d2[0]
            nx_, ny_ = (-d1[1], d1[0]) if cr > 0 else (d1[1], -d1[0])
            cx, cy = A.x / nm + nx_ * r, A.y / nm + ny_ * r
            bl = math.hypot(x / nm - cx, y / nm - cy)
            M = pcbnew.VECTOR2I(int(round((cx + (x / nm - cx) / bl * r) * nm)), int(round((cy + (y / nm - cy) / bl * r) * nm)))
            arc = pcbnew.PCB_ARC(b); arc.SetStart(A); arc.SetMid(M); arc.SetEnd(B)
            arc.SetWidth(w); arc.SetLayer(layer); arc.SetNet(s1.GetNet())
            aps = poly_of(arc, layer)
            if clear_of(net, layer, aps, bbox(aps)):
                (s1.SetEnd if s1.GetEnd() == V else s1.SetStart)(A)
                (s2.SetStart if s2.GetStart() == V else s2.SetEnd)(B)
                b.Add(arc)
                obst[layer].append((net, aps, bbox(aps)))
                ok = True
                break
        done += ok; skipped += not ok
    print("rounded %d corners (%d left square: no room)" % (done, skipped), flush=True)
    gone = 0                                     # a side a rounding used up whole: nothing left of it
    for t in list(b.GetTracks()):
        if t.GetClass() == "PCB_TRACK" and t.GetStart() == t.GetEnd(): b.Remove(t); gone += 1
    if gone: print("removed %d zero-length tracks" % gone, flush=True)

# ---------------------------------------------------------------- teardrops
# Where a track meets a pad or a via: a curved fillet of copper from the track's width out to
# 0.9 of the pad's, over half the pad's size (at most 1 mm) past its edge, as KiCad's own
# teardrops (a zone of the track's net: the fill keeps it clear of other nets). Marked as
# teardrops in the saved file (mark_teardrops).
def add_teardrops(b):
    nm = 1e6
    att = {}                                   # (net, layer) -> [(centre, size, polygon or None)]
    for fp in b.GetFootprints():
        for p in fp.Pads():
            sz = min(p.GetSize(pcbnew.F_Cu).x, p.GetSize(pcbnew.F_Cu).y) / nm
            for l in (pcbnew.F_Cu, pcbnew.B_Cu):
                if p.IsOnLayer(l):
                    ps = pcbnew.SHAPE_POLY_SET(); p.TransformShapeToPolygon(ps, l, 0, 5000, pcbnew.ERROR_INSIDE)
                    att.setdefault((p.GetNetCode(), l), []).append((p.GetPosition(), sz, ps))
    for v in b.GetTracks():
        if v.GetClass() == "PCB_VIA":
            for l in (pcbnew.F_Cu, pcbnew.B_Cu):
                att.setdefault((v.GetNetCode(), l), []).append((v.GetPosition(), v.GetWidth(pcbnew.F_Cu) / nm, None))
    n = 0; seen = set()
    for t in list(b.GetTracks()):
        if t.GetClass() != "PCB_TRACK" or t.GetLayer() not in (pcbnew.F_Cu, pcbnew.B_Cu): continue
        for e, o in ((t.GetStart(), t.GetEnd()), (t.GetEnd(), t.GetStart())):
            for (c, D, ps) in att.get((t.GetNetCode(), t.GetLayer()), []):
                inside = ps.SquaredDistance(e) == 0 if ps is not None else math.hypot(e.x - c.x, e.y - c.y) / nm <= D / 2
                if not inside: continue
                dist = math.hypot(o.x - c.x, o.y - c.y) / nm
                if dist < D / 2 + 0.2: continue          # the track hardly leaves the pad
                key = (c.x, c.y, t.GetLayer(), round((o.x - c.x) / dist / nm, 3), round((o.y - c.y) / dist / nm, 3))
                if key in seen: continue
                seen.add(key)
                ux, uy = (o.x - c.x) / nm / dist, (o.y - c.y) / nm / dist
                vx, vy = -uy, ux
                w = t.GetWidth() / nm
                tip = min(D / 2 + min(0.5 * D, 1.0), dist - 0.05)
                Wp = 0.9 * D
                if Wp <= w: continue
                d0 = math.sqrt(max(0.0, (D / 2) ** 2 - (Wp / 2) ** 2))
                def curve(sign):                      # the base on the pad to the tip, curved in
                    pts = []
                    ax, ay = d0, sign * Wp / 2; bx, by = tip, sign * w / 2
                    kx, ky = d0 + 0.65 * (tip - d0), sign * w / 2
                    for i in range(9):
                        f = i / 8
                        pts.append(((1 - f) ** 2 * ax + 2 * (1 - f) * f * kx + f * f * bx, (1 - f) ** 2 * ay + 2 * (1 - f) * f * ky + f * f * by))
                    return pts
                local = [(0.0, 0.0)] + curve(1) + curve(-1)[::-1]
                z = pcbnew.ZONE(b); z.SetLayer(t.GetLayer()); z.SetNet(t.GetNet()); z.SetZoneName("teardrop")
                z.SetAssignedPriority(30000 + n); z.SetLocalClearance(mm(CLEAR)); z.SetMinThickness(mm(0.0254))
                z.SetPadConnection(pcbnew.ZONE_CONNECTION_FULL)
                ol = z.Outline(); ol.NewOutline()
                for (lx, ly) in local:
                    ol.Append(int(round(c.x + (ux * lx + vx * ly) * nm)), int(round(c.y + (uy * lx + vy * ly) * nm)))
                b.Add(z); n += 1
    print("teardrops: %d" % n, flush=True)

def mark_teardrops(path):
    """the zones named "teardrop": KiCad's teardrop attribute (as its own teardrops are saved)"""
    s = open(path, encoding="utf-8").read()
    out, i, n = [], 0, 0
    while True:
        j = s.find("\n\t(zone\n", i)
        if j < 0: out.append(s[i:]); break
        blk = sexp_block(s, j + 2)
        nxt = j + 2 + len(blk)                  # (the block as read: where the next one starts)
        out.append(s[i:j + 2])
        if '(name "teardrop")' in blk and "(teardrop" not in blk:
            blk = re.sub(r'(\n\t\t\(priority \d+\))', r'\1\n\t\t(attr\n\t\t\t(teardrop\n\t\t\t\t(type padvia)\n\t\t\t)\n\t\t)', blk, count=1)
            n += 1
        out.append(blk)
        i = nxt
    open(path, "w", encoding="utf-8").write("".join(out))
    return n

# ---------------------------------------------------------------- Freerouting
# Freerouting 2.5.0 from its Windows .msi (its own Java runtime inside), unpacked with
# "msiexec /a ... TARGETDIR=hardware\kicad\tools\freerouting-gui" (no system install).
# Not the "freerouting-cli" native build: its router thread crashes on this board and hangs.
FREEROUTING = os.path.join(HERE, "tools", "freerouting-gui", "freerouting", "freerouting.exe")

def freeroute(b):
    import subprocess
    dsn = os.path.join(OUT, "ultraboost.dsn"); ses = os.path.join(OUT, "ultraboost.ses")
    if os.path.exists(ses): os.remove(ses)
    # Freerouting necks tracks down to 0.15 mm by some pins, and they get widened back to 0.2 mm
    # below: route with 0.25 mm clearance so two widened tracks side by side still clear 0.2 mm
    nc = b.GetDesignSettings().m_NetSettings.GetDefaultNetclass()
    nc.SetClearance(mm(CLEAR + 0.05))
    strips = []                         # no tracks within EDGE_CLEAR + 0.1 of the edge (a keep-out)
    e = EDGE_CLEAR + 0.1
    keep = [(0, 0, W, e), (0, H - e, W, H), (0, 0, e, H), (W - e, 0, W, H),
            (0, 0, CORNER_R, CORNER_R), (W - CORNER_R, 0, W, CORNER_R)]
    # no track between two of the DVI breakout's pins: round them (there is room). The gaps of
    # its 11-pin column and of its 3-pin row
    r = 0.85
    for n in range(1, 11):
        y0_ = hpin(n)[1] + r; y1_ = hpin(n + 1)[1] - r
        keep.append((DVIX - r - 0.05, y0_, DVIX + r + 0.05, y1_))
    row = [(DVIX - 5.08 - k * 2.54, DVIY) for k in range(3)]
    for (xa_, ya_), (xb_, yb_) in zip(row, row[1:]):
        keep.append((xb_ + r, ya_ - r - 0.05, xa_ - r, ya_ + r + 0.05))
    for (xa, ya, xb, yb) in keep:
        z = pcbnew.ZONE(b); z.SetIsRuleArea(True)
        ls = pcbnew.LSET(); ls.AddLayer(pcbnew.F_Cu); ls.AddLayer(pcbnew.B_Cu); z.SetLayerSet(ls)
        z.SetDoNotAllowTracks(True); z.SetDoNotAllowVias(True); z.SetDoNotAllowZoneFills(False)
        z.SetDoNotAllowPads(False); z.SetDoNotAllowFootprints(False)
        o = z.Outline(); o.NewOutline()
        for (x, y) in ((xa, ya), (xb, ya), (xb, yb), (xa, yb)): o.Append(mm(X0 + x), mm(Y0 + y))
        b.Add(z); strips.append(z)
    # Freerouting does not see the HDMI traces' arcs in the .dsn: while it routes, each arc is
    # also there as a chain of short straight pieces along it (taken away again afterwards)
    chords = []
    for t in list(b.GetTracks()):
        if t.GetClass() != "PCB_ARC": continue
        c = t.GetCenter(); r = t.GetRadius()
        a0 = math.atan2(t.GetStart().y - c.y, t.GetStart().x - c.x)
        a1 = math.atan2(t.GetEnd().y - c.y, t.GetEnd().x - c.x)
        am = math.atan2(t.GetMid().y - c.y, t.GetMid().x - c.x)
        d = (a1 - a0 + math.pi) % (2 * math.pi) - math.pi
        if abs(((am - a0 + math.pi) % (2 * math.pi) - math.pi)) > abs(d) + 1e-9: d = d - math.copysign(2 * math.pi, d)
        n = 12
        pts = [pcbnew.VECTOR2I(int(c.x + r * math.cos(a0 + d * k / n)), int(c.y + r * math.sin(a0 + d * k / n))) for k in range(n + 1)]
        for q0, q1 in zip(pts, pts[1:]):
            s2 = pcbnew.PCB_TRACK(b); s2.SetStart(q0); s2.SetEnd(q1); s2.SetWidth(t.GetWidth())
            s2.SetLayer(t.GetLayer()); s2.SetNet(t.GetNet()); s2.SetLocked(True); b.Add(s2); chords.append(s2)
    ok = pcbnew.ExportSpecctraDSN(b, dsn)
    for s2 in chords: b.Remove(s2)
    for z in strips: b.Remove(z)
    nc.SetClearance(mm(CLEAR))
    if not ok: raise RuntimeError("DSN export failed")
    t0 = time.time()
    p = subprocess.run([FREEROUTING, "-de", dsn, "-do", ses, "-mp", "100", "--gui.enabled=false"],
                       capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=1800)
    # its log: %LOCALAPPDATA%\freerouting\logs\freerouting.log
    print("freerouting: exit %d, %.0f s" % (p.returncode, time.time() - t0), flush=True)
    if not os.path.exists(ses): raise RuntimeError("Freerouting wrote no session; see freerouting.log")
    if not pcbnew.ImportSpecctraSES(b, ses): raise RuntimeError("SES import failed")
    # Freerouting necks tracks down to 0.15 mm by some pins: back to the board's 0.2 mm
    # (DRC checks that they still clear)
    n = 0
    for t in b.GetTracks():
        if t.GetClass() == "PCB_TRACK" and t.GetWidth() < mm(TRACK_W): t.SetWidth(mm(TRACK_W)); n += 1
    print("widened %d necked-down tracks" % n, flush=True)
    centre_power(b)
    round_all(b)

# ---------------------------------------------------------------- main
def main():
    os.makedirs(os.path.join(OUT, "ultraboost.pretty"), exist_ok=True)
    write_module_footprint(os.path.join(OUT, "ultraboost.pretty", "Core2350B2.kicad_mod"))
    write_symbol_lib(os.path.join(OUT, "ultraboost.kicad_sym"))
    write_trimmed()
    write_dvi_footprint(os.path.join(OUT, "ultraboost.pretty", "Adafruit_DVI_4984.kicad_mod"))
    open(os.path.join(OUT, "fp-lib-table"), "w").write(
        '(fp_lib_table\n\t(version 7)\n\t(lib (name "ultraboost") (type "KiCad") (uri "${KIPRJMOD}/ultraboost.pretty") (options "") (descr "Ultraboost card"))\n)\n')
    open(os.path.join(OUT, "sym-lib-table"), "w").write(
        '(sym_lib_table\n\t(version 7)\n\t(lib (name "ultraboost") (type "KiCad") (uri "${KIPRJMOD}/ultraboost.kicad_sym") (options "") (descr "Ultraboost card"))\n)\n')
    pro = os.path.join(OUT, "ultraboost.kicad_pro")
    if not os.path.exists(pro):
        open(pro, "w").write(json.dumps({"meta": {"filename": "ultraboost.kicad_pro", "version": 3}}, indent=2))
    sym_uuids = {ref: uid() for ref in PARTS}
    write_schematic(os.path.join(OUT, "ultraboost.kicad_sch"), sym_uuids)
    read_nc_names(os.path.join(OUT, "ultraboost.kicad_sch"))
    open(os.path.join(OUT, "ultraboost.kicad_dru"), "w").write(
        '(version 1)\n(rule "one spoke is enough (the inner planes connect these pads too)"\n\t(constraint thermal_spoke_count (min 1)))\n')
    b, nets, fps = build_board(sym_uuids)
    pv = plane_vias(b, nets, fps)
    route_tmds(b, nets)
    # text
    add_logo(b)                                                     # in the Amstrad's own font
    add_text(b, "RP2350B card  rev 1", 74.0, 48.6, 1.0)
    add_text(b, "1", J1X - 60.96 - 1.6, J1Y + 2.54, 0.9)            # CPC pin 1, the square pad
    add_text(b, "50", J1X + 2.1, J1Y, 0.9)
    add_text(b, "CPC / MX4 expansion: header pin n = CPC pin n", 53, 51.0, 0.9)
    add_text(b, "SWD: DIO GND CLK", 20.32, 10.6, 0.8)
    add_text(b, "I2C", HDRX, I2CY - 2.2, 0.9); add_text(b, "SPI", HDRX, SPIY - 2.2, 0.9)
    for i, n in enumerate(I2C_PINS): add_text(b, n, HDRX - 3.1, I2CY + i * 2.54, 0.8)
    for i, n in enumerate(SPI_PINS): add_text(b, n, HDRX - 3.3, SPIY + i * 2.54, 0.8)
    silk_values(fps)
    # the inner layers are planes: no signals there
    b.SetLayerType(pcbnew.In1_Cu, pcbnew.LT_POWER); b.SetLayerType(pcbnew.In2_Cu, pcbnew.LT_POWER)
    add_zone(b, nets["GND"], pcbnew.In1_Cu, 1)
    add_zone(b, nets["VBUS"], pcbnew.In2_Cu, 1)
    pcbnew.ZONE_FILLER(b).Fill(b.Zones())
    if "--own-router" in sys.argv:
        r = Router(b, fps, pv)
        ok = r.run()
        r.emit(nets)
        print("routed" if ok else "NOT fully routed", flush=True)
    elif "--no-route" not in sys.argv:
        freeroute(b)
        add_teardrops(b)
    # no top-side pour under the module (it sits flat on the board; slivers between its pins
    # would only make one-pad islands)
    # (added after routing: the DSN export would make it a routing keep-out)
    k = pcbnew.ZONE(b); k.SetIsRuleArea(True); k.SetLayer(pcbnew.F_Cu)
    k.SetDoNotAllowZoneFills(True); k.SetDoNotAllowTracks(False); k.SetDoNotAllowVias(False)
    k.SetDoNotAllowPads(False); k.SetDoNotAllowFootprints(False)
    o = k.Outline(); o.NewOutline()
    for (x, y) in ((UX - 13.2, UY - 13.2), (UX + 13.2, UY - 13.2), (UX + 13.2, UY + 13.2), (UX - 13.2, UY + 13.2)):
        o.Append(mm(X0 + x), mm(Y0 + y))
    b.Add(k)
    add_zone(b, nets["GND"], pcbnew.F_Cu, 0)
    add_zone(b, nets["GND"], pcbnew.B_Cu, 0)
    pcbnew.ZONE_FILLER(b).Fill(b.Zones())
    b.Save(os.path.join(OUT, "ultraboost.kicad_pcb"))
    mark_teardrops(os.path.join(OUT, "ultraboost.kicad_pcb"))
    # the project file keeps the rule settings; set the silkscreen clearance there (reloading the
    # board for the fonts reads the old value back)
    pro = os.path.join(OUT, "ultraboost.kicad_pro")
    d = json.load(open(pro))
    d["board"]["design_settings"]["rules"]["min_silk_clearance"] = 0.15
    nsj = d.setdefault("net_settings", {})                 # the power net classes, kept in the project
    base = next((c for c in nsj.get("classes", []) if c.get("name") == "Default"), {"name": "Default"})
    nsj["classes"] = [base] + [dict(base, name=cname, track_width=full_w, priority=i) for i, (cname, _r, full_w, _n) in enumerate(POWER_CLASSES)]         + [dict(base, name="HDMI", track_width=TMDS_W, priority=len(POWER_CLASSES))]
    nsj["netclass_patterns"] = [{"netclass": cname, "pattern": "/" + n_} for cname, _r, _w, nets_ in POWER_CLASSES for n_ in nets_]         + [{"netclass": "HDMI", "pattern": "/" + n_} for n_ in TMDS_NETS]
    json.dump(d, open(pro, "w"), indent=2)
    print("saved")

if __name__ == "__main__":
    main()
