"""mkdiff.py : writes phase7\\dx\\all.diff, my tree against the read-only reference, and phase7\\dx\\changed-files.txt.
One `git -c safe.directory=* diff --no-index` a changed file ( reference first ), the paths in the headers rewritten to
a/neo/<file> and b/neo/<file>, so that the patch applies in a tree's root with `git apply -p1` ( or `patch -p1` ).
Build products under neo\\bin are left out ( every build rewrites ShaderMake.exe and its map ).
Then the patch is checked: the reference's copies of the changed files are put into a scratch folder ( no repository ), the patch is
applied there with `git apply`, and the result is compared byte for byte with my tree's files."""
import filecmp, os, shutil, subprocess, sys, tempfile
REF = r"D:\NecroGame\claudespace\rbdoom-u7-ref\neo"
TREE = r"D:\NecroGame\claudespace\rbdoom-u7-dx\neo"
HERE = os.path.dirname(os.path.abspath(__file__))
SKIP_DIRS = {".git"}
SKIP_TOP = {"bin"}


def files(root):
    out = set()
    for d, dn, fn in os.walk(root):
        dn[:] = [x for x in dn if x not in SKIP_DIRS]
        for f in fn:
            out.add(os.path.relpath(os.path.join(d, f), root))
    return out


a, b = files(REF), files(TREE)
changed = sorted(f for f in a & b if f.split(os.sep)[0] not in SKIP_TOP and not filecmp.cmp(os.path.join(REF, f), os.path.join(TREE, f), shallow=False))
added = sorted(f for f in b - a if f.split(os.sep)[0] not in SKIP_TOP)
removed = sorted(f for f in a - b if ".git" not in f)
out = os.path.join(HERE, "all.diff")
with open(out, "wb") as o:
    for f in changed + added:
        x = os.path.join(REF, f) if f in a else "NUL"
        r = subprocess.run(["git", "-c", "safe.directory=*", "-c", "core.autocrlf=false", "-c", "core.quotepath=false", "diff", "--no-index", "--no-color", "--binary",
                            "--", x, os.path.join(TREE, f)], capture_output=True)
        text = r.stdout
        rel = f.replace("\\", "/").encode()
        lines = text.split(b"\n")
        fixed = []
        for i, line in enumerate(lines):
            if line.startswith(b"diff --git "):
                line = b"diff --git a/neo/" + rel + b" b/neo/" + rel
            elif line.startswith(b"--- ") and i < 6:
                line = b"--- " + (b"a/neo/" + rel if f in a else b"/dev/null")
            elif line.startswith(b"+++ ") and i < 6:
                line = b"+++ b/neo/" + rel
            fixed.append(line)
        o.write(b"\n".join(fixed))
with open(os.path.join(HERE, "changed-files.txt"), "w") as o:
    for f in changed: o.write("changed neo\\%s\n" % f)
    for f in added: o.write("added   neo\\%s\n" % f)
    for f in removed: o.write("removed neo\\%s\n" % f)
print("%d changed, %d added, %d removed ( not counting .git files of submodules ); %d bytes -> %s" % (len(changed), len(added), len(removed), os.path.getsize(out), out))

# the check
tmp = os.path.join(HERE, "difftest")
shutil.rmtree(tmp, ignore_errors=True)
os.makedirs(tmp)
try:
    for f in changed:
        d = os.path.join(tmp, "neo", os.path.dirname(f))
        os.makedirs(d, exist_ok=True)
        shutil.copy2(os.path.join(REF, f), os.path.join(tmp, "neo", f))
    r = subprocess.run(["git", "-c", "safe.directory=*", "-c", "core.autocrlf=false", "apply", "--whitespace=nowarn", "-p1", out], cwd=tmp, capture_output=True, text=True)
    print("git apply:", "ok" if r.returncode == 0 else "FAILED " + r.stderr[:600])
    bad = [f for f in changed + added if not os.path.exists(os.path.join(tmp, "neo", f)) or not filecmp.cmp(os.path.join(tmp, "neo", f), os.path.join(TREE, f), shallow=False)]
    print("after the patch %d of %d files equal my tree's byte for byte%s" % (len(changed + added) - len(bad), len(changed + added), "" if not bad else ": NOT " + str(bad[:5])))
finally:
    shutil.rmtree(tmp, ignore_errors=True)
