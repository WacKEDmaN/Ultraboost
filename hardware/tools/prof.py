"""Name the card's profile: the P lines "wprof" / "bprof" print (PC and count), by function or line.

Usage: python -I prof.py profile.txt [ultraboost.elf] [func|line] [how many]
  (the elf by default: firmware/build/ultraboost.elf; the addr2line of the Pico SDK's toolchain)
Run the card's console as: ubcon.ps1 -Timeout 200 wprof > profile.txt
"""
import collections
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
txt = sys.argv[1]
elf = sys.argv[2] if len(sys.argv) > 2 else os.path.join(HERE, "..", "..", "firmware", "build", "ultraboost.elf")
mode = sys.argv[3] if len(sys.argv) > 3 else "func"
top = int(sys.argv[4]) if len(sys.argv) > 4 else 40
tool = r"C:/Program Files/Raspberry Pi/Pico SDK v1.5.1/gcc-arm-none-eabi/bin/arm-none-eabi-addr2line.exe"

pcs = []
for line in open(txt, encoding="ascii", errors="ignore"):
    m = re.match(r"P ([0-9A-F]{8}) (\d+)", line.strip())
    if m:
        pcs.append((int(m.group(1), 16), int(m.group(2))))
if not pcs:
    raise SystemExit("no P lines in " + txt)
out = subprocess.run([tool, "-f", "-C", "-e", elf] + ["%x" % p for p, _ in pcs], capture_output=True, text=True).stdout.splitlines()
total = sum(c for _, c in pcs)
agg = collections.Counter()
for i, (_, c) in enumerate(pcs):
    fn, where = out[2 * i], out[2 * i + 1].split("/")[-1].split(" ")[0]
    agg[fn if mode == "func" else fn + " " + where] += c
print("samples", total)
for k, c in agg.most_common(top):
    print("%6.2f%% %6d %s" % (100.0 * c / total, c, k))
