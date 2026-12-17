"""pace_n.py LOG: per '== state' segment, the refreshes the pacing's grid counted ( n ) against the refreshes DXGI's
statistics give for the same pair of presents ( the difference of PresentRefreshCount, where both lines' statistics are
of their own present: notShown 0 ). Also the longest time between two presents: a segment with a long one was disturbed."""
import re, sys, collections
pat = re.compile(r"pace: frame (\d+) asked (\d) lock (\d) interval (\d+) hr (0x[0-9a-f]+) signals (-?\d+) waited ([\d.]+) ms did (\d) notShown (-?\d+) refresh (\d+) shown (\d+) at (\d+) last (\d+) gameFrame (-?\d+) us (\d+) fse (\d) n (-?\d+)")
for fn in sys.argv[1:]:
    seg = "start"; rows = collections.OrderedDict()
    for l in open(fn, errors="replace"):
        if l.startswith("== state "):
            seg = l.split("== state ", 1)[1].strip(); continue
        m = pat.match(l)
        if m: rows.setdefault(seg, []).append([int(x) if i not in (4, 6) else x for i, x in enumerate(m.groups())])
    print(fn)
    for seg, rs in rows.items():
        if len(rs) < 3: continue
        diff = collections.Counter(); ns = collections.Counter(); gap = 0; tics = collections.Counter(); pairs = 0
        for a, b in zip(rs, rs[1:]):
            gap = max(gap, b[14] - a[14])
            if b[7] == 2: ns[b[16]] += 1
            if a[7] == 2 and b[7] == 2 and a[8] == 0 and b[8] == 0 and b[0] == a[0] + 1:
                diff[b[16] - (b[11] - a[11])] += 1; pairs += 1
        print("  %-12s longest gap %7.1f ms   n counted %s   n minus DXGI's count over %d pairs: %s" % (seg, gap / 1000.0, dict(sorted(ns.items())), pairs, dict(sorted(diff.items()))))
