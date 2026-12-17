"""mkcfg.py NAME < text: writes testrig/save-dx/base/NAME.cfg. A line `hold N` becomes N frames of waiting in steps
of 10, each step setting com_activeApp 1 and com_pause 0 again: other agents' games take the foreground when they
start, and a game without it runs its 15 Hz loop unpaced. Every other line is copied."""
import sys
out = []
for l in sys.stdin.read().splitlines():
    w = l.split()
    if len(w) == 2 and w[0] == "hold":
        n = int(w[1])
        while n > 0:
            out += ["com_activeApp 1", "com_pause 0", "wait %d" % min(10, n)]
            n -= 10
    else:
        out.append(l)
p = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig\save-dx\base\%s.cfg" % sys.argv[1]
open(p, "w", newline="\n").write("\n".join(out) + "\n")
print(p, len("\n".join(out)), "bytes")
