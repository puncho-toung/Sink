"""holdcfg.py IN OUT : IN.cfg (in testrig\\save-dx\\base) rewritten as OUT.cfg with every `wait N` done in steps of 10
frames, each step setting com_activeApp 1 and com_pause 0 again.
Why: Windows gives the foreground to every game another agent starts; the engine then sets com_pause 1 (win_wndproc.cpp,
WM_ACTIVATE) and the game stands still while the cfg's frame waits run on at 15 frames a second: a fight that does not
fight, a setviewpos that shows nothing, a ui_ cvar that never arrives. With the two cvars set again every 10 frames a run
loses at most 10 frames to each such event.
A cfg over 16 KB is cut into OUT.cfg, OUT_2.cfg, ... each ending in `exec` of the next (the engine's command buffer is
64 KB, and a long file is cut without a word)."""
import os, sys
B = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig\save-dx\base"
src, dst = sys.argv[1], sys.argv[2]
out = []
for l in open(os.path.join(B, src + ".cfg"), encoding="latin-1").read().splitlines():
    w = l.split()
    if len(w) == 2 and w[0] == "wait" and w[1].isdigit():
        n = int(w[1])
        while n > 0:
            out.append("com_activeApp 1;com_pause 0;wait %d" % min(10, n))
            n -= 10
    else:
        out.append(l)
parts, cur, size = [], [], 0
for l in out:
    if size + len(l) + 1 > 16000:
        parts.append(cur); cur, size = [], 0
    cur.append(l); size += len(l) + 1
parts.append(cur)
for i, p in enumerate(parts):
    name = dst if i == 0 else "%s_%d" % (dst, i + 1)
    if i + 1 < len(parts):
        p = p + ["exec %s_%d" % (dst, i + 2)]
    path = os.path.join(B, name + ".cfg")
    open(path, "w", encoding="latin-1", newline="\n").write("\n".join(p) + "\n")
    print(path, os.path.getsize(path), "bytes")
