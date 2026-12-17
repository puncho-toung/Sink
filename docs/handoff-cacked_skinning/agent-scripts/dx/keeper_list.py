"""keeper_list.py FILE: prints the pipelines of a generated/pipelines2_<api>.txt with their shaders' names."""
import sys
sh, il, bl, pipes = [], [], [], []
for l in open(sys.argv[1]).read().split("\n")[1:]:
    f = l.split("\t")
    if f[0] == "s": sh.append(f[1])
    elif f[0] == "i": il.append(f[1])
    elif f[0] == "l": bl.append(f[1])
    elif f[0] in ("g", "c"): pipes.append(f)
print(len(sh), "shaders", len(il), "input layouts", len(bl), "binding layouts", len(pipes), "pipelines")
for n, f in enumerate(pipes):
    if f[0] == "c":
        print(n, "c unused", f[1], "cs", sh[int(f[2]) - 1], "layouts", f[4:4 + int(f[3])])
    else:
        names = [sh[int(x) - 1] if int(x) else "-" for x in f[3:8]]
        nl = int(f[8])
        print(n, "g unused", f[1], "il", f[2], "vs", names[0], "ps", names[4], "layouts", f[9:9 + nl], "state", len(f[9 + nl]) // 2, "bytes")
for n, k in enumerate(bl):
    print("layout", n + 1, k[:160])
