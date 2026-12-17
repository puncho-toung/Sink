"""pace_read.py LOG: reads r_dxPaceReport 2 lines per '== state NAME' segment of a console log.
Per segment: presents, how they were paced, the game tics a present ( the difference of gameFrame between two lines ),
tics and frames a second by the line's own microsecond stamps, the refreshes DXGI counted, waits over 1.5 refreshes."""
import re, sys, collections
pat = re.compile(r"pace: frame (\d+) asked (\d) lock (\d) interval (\d+) hr (0x[0-9a-f]+) signals (-?\d+) waited ([\d.]+) ms did (\d) notShown (-?\d+) refresh (\d+) shown (\d+) at (\d+) last (\d+) gameFrame (-?\d+) us (\d+) fse (\d)(?: n (-?\d+))?")
for fn in sys.argv[1:]:
    seg = "start"; rows = collections.OrderedDict(); other = collections.OrderedDict()
    for l in open(fn, errors="replace"):
        if l.startswith("== state "):
            seg = l.split("== state ", 1)[1].strip(); continue
        m = pat.match(l)
        if m:
            rows.setdefault(seg, []).append(m.groups())
        elif l.startswith("pace:") and "in the last second" not in l:
            other.setdefault(seg, []).append(l.strip())
    print(fn)
    for seg, rs in rows.items():
        if len(rs) < 3: continue
        f = [(int(r[0]), int(r[1]), int(r[2]), int(r[3]), r[4], float(r[6]), int(r[7]), int(r[8]), int(r[9]), int(r[10]), int(r[11]), int(r[12]), int(r[13]), int(r[14]), int(r[15])) for r in rs]
        dt = (f[-1][13] - f[0][13]) * 1e-6
        tics = f[-1][12] - f[0][12]
        n = len(f) - 1
        per = collections.Counter(b[12] - a[12] for a, b in zip(f, f[1:]))
        did = collections.Counter(r[6] for r in f)
        lock = collections.Counter(r[2] for r in f)
        iv = collections.Counter(r[3] for r in f)
        hr = collections.Counter(r[4] for r in f)
        ns = collections.Counter(r[7] for r in f)
        dref = collections.Counter(b[10] - a[10] for a, b in zip(f, f[1:]))
        fse = collections.Counter(r[14] for r in f)
        print("  %-12s %5d presents %7.3f s  %6.2f frames/s  %6.2f tics/s  tics a frame %s" % (seg, n, dt, n / dt if dt else 0, tics / dt if dt else 0, dict(sorted(per.items()))))
        print("  %-12s did %s lock %s interval %s hr %s notShown %s refreshes between shown presents %s fse %s" % ("", dict(did), dict(lock), dict(iv), dict(hr), dict(sorted(ns.items())), dict(sorted(dref.items())), dict(fse)))
        for o in other.get(seg, []): print("  %-12s %s" % ("", o))
