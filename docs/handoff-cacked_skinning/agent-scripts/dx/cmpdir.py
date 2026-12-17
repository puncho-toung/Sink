"""cmpdir.py A B : compares two folders byte for byte, all files below them. Prints the counts and the first names of each kind;
the last line is EQUAL or DIFFERENT."""
import filecmp, os, sys
def files(root):
    out = {}
    for d, dn, fn in os.walk(root):
        for f in fn:
            p = os.path.join(d, f)
            out[os.path.relpath(p, root)] = os.path.getsize(p)
    return out
A, B = sys.argv[1], sys.argv[2]
a, b = files(A), files(B)
onlyA = sorted(set(a) - set(b)); onlyB = sorted(set(b) - set(a))
diff = sorted(f for f in set(a) & set(b) if a[f] != b[f] or not filecmp.cmp(os.path.join(A, f), os.path.join(B, f), shallow=False))
print("%s: %d files, %d bytes" % (A, len(a), sum(a.values())))
print("%s: %d files, %d bytes" % (B, len(b), sum(b.values())))
print("only in the first: %d %s" % (len(onlyA), onlyA[:5]))
print("only in the second: %d %s" % (len(onlyB), onlyB[:5]))
print("different: %d %s" % (len(diff), [(f, a[f], b[f]) for f in diff[:5]]))
print("EQUAL" if not onlyA and not onlyB and not diff else "DIFFERENT")
