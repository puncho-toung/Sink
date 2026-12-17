"""mapsym.py MAPFILE RVA...: the function of a linker .map that holds each fault offset ( as the Windows event log gives it )."""
import re, sys, bisect
syms = []
for l in open(sys.argv[1], errors="replace"):
    m = re.match(r"\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{16})\s+(f\s+)?(i\s+)?(\S+)?", l)
    if m: syms.append((int(m[2], 16), m[1], m[5] or ""))
syms.sort()
addrs = [s[0] for s in syms]
base = 0x140000000
for a in sys.argv[2:]:
    v = int(a, 16) + base
    i = bisect.bisect_right(addrs, v) - 1
    print("%s  %s + 0x%x  ( %s )" % (a, syms[i][1][:150], v - syms[i][0], syms[i][2]))
