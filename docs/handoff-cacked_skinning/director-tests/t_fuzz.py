"""t_fuzz.py EXE: the 1,423 damaged collision files of the skinning line (testrig\\fuzznames.txt, files in base-main\\base\\maps\\fuzz)
through cmVerifyBinary of EXE, 150 a game start. The logic is testrig\\fuzzrun.py's, unchanged; only the launcher and exe differ."""
import os, re, subprocess, sys
PY = sys.executable
P7 = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RIG = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig"
SAVE = os.path.join(RIG, "save-main", "base")
exe = os.path.abspath(sys.argv[1])
# phase 7's own list: testrig\\fuzznames.txt names t16.cm twice, because the text case t16 of testrig\\fuzz.py overwrote its
# binary case of that name (the file cut at 16 bytes). Here that case is cut16.cm, written again from keep\\npa_bin.cm.
names = open(os.path.join(P7, "main", "fuzznames.txt")).read().split()
crash = []; ok = []; bad = []; left = names[:]; rounds = 0
while left and rounds < 25:
    rounds += 1
    batch = left[:150]
    with open(os.path.join(SAVE, "main_fzr.cfg"), "w", newline="\n") as f:
        for n in batch:
            f.write("echo case_%s\ncmVerifyBinary maps/fuzz/%s maps/fuzz/%s\n" % (n.replace(".", "_dot_"), n, ("goodtxt.cm" if n[0] == "t" and n[1] in "cs0123456789" and n != "tail.cm" else "good.cm") if n.endswith(".cm") else "goodold.bcm"))
        f.write("echo case_end\nquit\n")
    env = dict(os.environ)
    if "COE_PREFIX" in env: env["COE_LOG_FILE"] = env["COE_PREFIX"] + "%02d.txt" % rounds   # an AddressSanitizer exe: one report file a game start
    r = subprocess.run([PY, os.path.join(P7, "tools", "rigrun.py"), "main", "fuzzr", "-", "main_fzr.cfg", "--timeout", env.get("FUZZ_TIMEOUT", "90"), "--exe", exe], capture_output=True, text=True, env=env)
    txt = open(os.path.join(P7, "logs", "run-main-fuzzr.log"), encoding="latin1").read()
    seen = re.split(r"(?m)^case_(\w+) *\r?$", txt)
    d = dict(zip(seen[1::2], seen[2::2])); order = [x.replace("_dot_", ".") for x in seen[1::2]]; d = {k.replace("_dot_", "."): v for k, v in d.items()}
    done = "end" in d
    for n in order:
        if n == "end": continue
        if n == order[-1] and not done: crash.append((n, d[n].strip().splitlines()[-1:], r.stdout.strip()[-120:])); continue
        (bad if ("failed to load" in d[n] or "not load" in d[n] or "refus" in d[n].lower()) else ok).append((n, d[n].strip().replace("\r", "").split("\n")[-1][:150]))
    before = len(left)
    left = [n for n in left if n not in order]
    if len(left) == before: print("no progress in round", rounds, r.stdout.strip()[-200:]); break
print("files", len(names), "rounds", rounds, "refused", len(bad), "loaded", len(ok), "crashed", len(crash), "left", len(left))
for c in crash: print("CRASH", c)
for c in ok[:4]: print("loaded", c)
