"""maplookup.py EXE.map RVA [RVA...]: the function of the linker map that holds each RVA ( hex ), from the Rva+Base column."""
import re, sys
path = sys.argv[1]
base = None
syms = []
for line in open(path, errors="replace"):
    m = re.search(r"Preferred load address is ([0-9a-fA-F]+)", line)
    if m:
        base = int(m.group(1), 16)
    m = re.match(r"\s*[0-9a-fA-F]{4}:[0-9a-fA-F]{8}\s+(\S+)\s+([0-9a-fA-F]{16})\s+(f\s+)?(i\s+)?(\S+)", line)
    if m:
        syms.append((int(m.group(2), 16), m.group(1), m.group(5)))
syms.sort()
import bisect
keys = [s[0] for s in syms]
for a in sys.argv[2:]:
    va = base + int(a, 16)
    i = bisect.bisect_right(keys, va) - 1
    s = syms[i]
    print("%s -> %s + 0x%x ( %s )" % (a, s[1], va - s[0], s[2]))
