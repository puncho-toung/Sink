"""memwatch.py LABEL MAP CFG --exe PATH [rigrun arguments]
One rig run (tools\\rigrun.py, same arguments) with the game's memory read from outside once a second, by Windows'
own counters (typeperf): the card's memory the process holds ("GPU Process Memory: Dedicated Usage"), the system memory
the graphics device holds for it ("Shared Usage") and the process's committed memory ("Private Bytes").
Any exe can be measured this way, the frozen one and Vulkan too, which have no dxMemInfo.
Each sample is tagged with the last "== " line of the game's console log at that moment; at the end one line a tag:
the sample taken just before the tag first appeared (a cfg echoes its tag after the wait in which the game settled).
Nothing is changed on the machine; only this run's own processes are started."""
import os, subprocess, sys, threading, time

HERE = os.path.dirname(os.path.abspath(__file__))
PY = sys.executable
LOG = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig\save-dx\base\qconsole.log"

a = sys.argv[1:]
if len(a) < 5 or "--exe" not in a:
    sys.exit(__doc__)
label = a[0]
exe = os.path.abspath(a[a.index("--exe") + 1])
image = os.path.basename(exe)
name = os.path.splitext(image)[0]


def pid_of(image, parent):
    # the game is the child of this run's rigrun.py: another agent may run an exe of the same name ( the frozen one )
    out = subprocess.run(["wmic", "process", "where", "ParentProcessId=%d" % parent, "get", "Name,ProcessId", "/format:csv"],
                         capture_output=True, text=True).stdout
    for line in out.splitlines():
        parts = [p.strip() for p in line.split(",")]
        if len(parts) == 3 and parts[1].lower() == image.lower() and parts[2].isdigit():
            return int(parts[2])
    return 0


def last_tag():
    try:
        with open(LOG, "rb") as f:
            f.seek(0, 2)
            size = f.tell()
            f.seek(max(0, size - 65536))
            tail = f.read().decode("latin-1", "replace")
    except OSError:
        return ""
    tag = ""
    for line in tail.splitlines():
        if line.startswith("== "):
            tag = line.strip()
    return tag


run = subprocess.Popen([PY, os.path.join(HERE, "..", "tools", "rigrun.py"), "dx"] + a)
pid = 0
while run.poll() is None and pid == 0:
    pid = pid_of(image, run.pid)
    if pid == 0:
        time.sleep(0.5)
samples = []
if pid:
    time.sleep(1.0)        # the GPU counters' instance appears with the device
    counters = ["\\GPU Process Memory(pid_%d*)\\Dedicated Usage" % pid, "\\GPU Process Memory(pid_%d*)\\Shared Usage" % pid,
                "\\Process(%s)\\Private Bytes" % name]
    live = {"tp": None}

    def read():
        # the GPU counters' instance exists only once the process has a device ( later on Vulkan ): typeperf ends at once
        # without it, and is started again until it stays
        while run.poll() is None:
            tp = subprocess.Popen(["typeperf"] + counters + ["-si", "1"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            live["tp"] = tp
            cols = None
            for line in tp.stdout:
                parts = [p.strip('"') for p in line.strip().split('","')]
                if len(parts) < 2:
                    continue
                if parts[0].startswith("(PDH"):
                    # the wildcard may match several instances ( a Vulkan game has one for each adapter it opened ): the
                    # columns are summed by counter
                    cols = [0 if "Dedicated Usage" in c else 1 if "Shared Usage" in c else 2 if "Private Bytes" in c else -1 for c in parts[1:]]
                    continue
                if cols is None or len(parts) - 1 != len(cols):
                    continue
                vals = [0.0, 0.0, 0.0]
                ok = True
                for c, v in zip(cols, parts[1:]):
                    try:
                        if c >= 0: vals[c] += float(v)
                    except ValueError:
                        ok = False          # a blank field: the instance was not there for this sample
                if ok:
                    samples.append((time.time(), last_tag(), vals))
            tp.wait()
            time.sleep(0.5)
    t = threading.Thread(target=read, daemon=True)
    t.start()
    run.wait()
    if live["tp"] is not None:
        live["tp"].kill()
    t.join(3)
else:
    run.wait()

out = os.path.join(HERE, "memwatch-%s.txt" % label)
with open(out, "w") as f:
    f.write("# %s  pid %d  %d samples; MB = 1048576 bytes: card (dedicated), system memory held by the device (shared), process committed\n" % (image, pid, len(samples)))
    t0 = samples[0][0] if samples else 0
    for (t, tag, v) in samples:
        f.write("%7.1f  %9.1f %9.1f %9.1f  %s\n" % (t - t0, v[0] / 1048576, v[1] / 1048576, v[2] / 1048576, tag))
print("memwatch", label, ":", len(samples), "samples ->", out)
# one line a tag: the state a tag names was reached before the tag was printed (the cfg echoes it after its wait), so the
# sample just before the tag first appears is the one that belongs to it
seen = []
for i, (t, tag, v) in enumerate(samples):
    if tag and tag not in seen:
        seen.append(tag)
        j = max(0, i - 1)
        b = samples[j][2]
        print("  before %-40s card %8.1f MB  device's system memory %8.1f MB  committed %8.1f MB" % ('"' + tag + '"', b[0] / 1048576, b[1] / 1048576, b[2] / 1048576))
