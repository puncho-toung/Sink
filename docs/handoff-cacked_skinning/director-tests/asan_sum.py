"""asan_sum.py REPORT.txt [...]: AddressSanitizer reports grouped by kind and place.
One known false alarm of the tool is counted apart, by three facts and not by folder (phase7\\judge\\answer.md, N-7): a
stack-use-after-scope that is a READ of size 3, in __asan_memcpy, called from a source line inside a statement that holds
nvrhi::BindingLayoutItem:: (the helper's local `result` is marked out of scope before its last three bytes are copied out)."""
import collections, os, re, sys
src_cache = {}
def statement(path, line):
    if path not in src_cache:
        try: src_cache[path] = open(path, errors="replace").read().splitlines()
        except OSError: src_cache[path] = []
    L = src_cache[path]
    if not (1 <= line <= len(L)): return ""
    a = line - 1
    while a > 0 and not re.search(r"[;{}]\s*(//.*)?$", L[a - 1]): a -= 1
    b = line - 1
    while b < len(L) - 1 and ";" not in L[b]: b += 1
    return "\n".join(L[a:b + 1])
total = known = 0
other = collections.Counter()
for f in sys.argv[1:]:
    text = open(f, errors="replace").read()
    for rep in re.split(r"(?m)^=+\n(?===\d+==ERROR)", text):
        m = re.search(r"ERROR: AddressSanitizer: (\S+)", rep)
        if not m: continue
        total += 1
        kind = m.group(1)
        acc = re.search(r"(READ|WRITE) of size (\d+)", rep)
        frames = re.findall(r"#(\d+) 0x[0-9a-f]+ in (\S+)(?: (\S+?):(\d+))?", rep)
        f0 = frames[0][1] if frames else ""
        f1 = next((x for x in frames if x[0] == "1"), None)
        place = ("%s %s:%s" % (f1[1], os.path.basename(f1[2]), f1[3])) if f1 and f1[2] else (f1[1] if f1 else "?")
        if (kind == "stack-use-after-scope" and acc and acc.group(1) == "READ" and acc.group(2) == "3" and "asan_memcpy" in f0
                and f1 and f1[2] and "nvrhi::BindingLayoutItem::" in statement(f1[2], int(f1[3]))):
            known += 1
            continue
        other["%s, %s, in %s" % (kind, (acc.group(0) if acc else "?"), place)] += 1
print("%d reports; %d are the known false alarm (binding list items); %d others:" % (total, known, total - known))
for k, n in other.most_common(): print("  %5d  %s" % (n, k))
