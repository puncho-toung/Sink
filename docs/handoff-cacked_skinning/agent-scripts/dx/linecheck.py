"""linecheck.py [REPORT] : prints, for every `file:line` a report cites, the line of my tree it points at, so that each can be
read against what the report says of it. A bare `:NNN` after a file's citation is taken as the same file. Files are found by
name under my tree's neo ( the path the report gives decides where two share a name )."""
import os, re, sys
TREE = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo"
rep = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "answer.md")
index = {}
for d, dn, fn in os.walk(TREE):
    dn[:] = [x for x in dn if x not in (".git", "build-mx")]
    for f in fn:
        index.setdefault(f.lower(), []).append(os.path.join(d, f))
cache = {}
def line_of(path, n):
    if path not in cache:
        cache[path] = open(path, "rb").read().decode("latin-1").splitlines()
    L = cache[path]
    return L[n - 1].strip()[:110] if 0 < n <= len(L) else "<<< NO SUCH LINE ( %d lines )" % len(L)
def resolve(name):
    base = name.replace("/", "\\").split("\\")[-1].lower()
    c = index.get(base, [])
    if len(c) > 1:
        tail = name.replace("/", "\\").lower()
        c2 = [p for p in c if p.lower().endswith(tail)]
        c = c2 or c
    return c
tok = re.compile(r"`([A-Za-z0-9_\\/\.\-]+\.(?:cpp|h|hlsl|cmake|txt|py|cfg))(?::(\d+))?`|`:(\d+)`")
n = bad = 0
for ln, text in enumerate(open(rep, encoding="utf-8").read().splitlines(), 1):
    last = None
    for m in tok.finditer(text):
        if m.group(1):
            last = m.group(1)
            num = m.group(2)
        else:
            num = m.group(3)
        if not num or last is None:
            continue
        c = resolve(last)
        n += 1
        if len(c) != 1:
            bad += 1
            print("%4d  %-40s :%-5s  ??? %d files of that name" % (ln, last[-40:], num, len(c)))
            continue
        t = line_of(c[0], int(num))
        if t.startswith("<<<"): bad += 1
        print("%4d  %-40s :%-5s  %s" % (ln, last[-40:], num, t))
print("%d citations, %d that could not be read" % (n, bad))
