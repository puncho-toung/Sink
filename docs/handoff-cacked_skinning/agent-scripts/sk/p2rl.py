"""p2rl.py EXE LABEL: a model with fewer joints put in place of one on screen ( Q7 ), then `reloadModels`.

The game shows sk_rl ( four joints, its anim "bend" ) as the test model; at the console line "== swap now" this script puts
sk_rl3.md5mesh.swap ( three joints ) in the place of models/sk/sk_rl.md5mesh, the game runs on, reloads the changed model
files and dumps the test model; at "== swap back" the four-joint file goes back, and the game reloads and dumps again. The
original file is put back at the end whatever happens. The markers carry LABEL, so that an older console log cannot set
the swap off ( rigrun.py removes the log when the game starts ). Log: phase7/logs/run-sk-LABEL.log; dumps in save-sk/base/sk/."""
import os, shutil, subprocess, sys, threading, time

P7 = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SAVE = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig\save-sk\base"
MESH = os.path.join(SAVE, "models", "sk", "sk_rl.md5mesh")
SWAP = os.path.join(SAVE, "models", "sk", "sk_rl3.md5mesh.swap")
LOG = os.path.join(SAVE, "qconsole.log")
EXE, LABEL = os.path.abspath(sys.argv[1]), sys.argv[2]

# every wait follows com_pause 0: a game window without focus pauses ( R1 )
cfg = ("""// sk part 2, Q7: a model with fewer joints in the place of one on screen ( p2rl.py swaps the file )
wait 30
god
notarget
g_testModelAnimate 3
testModel sk_rl
testAnim bend
com_pause 0
wait 10
nextFrame
nextFrame
nextFrame
com_pause 0
wait 10
skinDump sk/p2rl_before.txt
echo == swap now %(label)s
com_pause 0
wait 1000
com_pause 0
wait 1000
reloadModels
com_pause 0
wait 30
nextFrame
com_pause 0
wait 30
skinDump sk/p2rl_three.txt
testAnim bend
com_pause 0
wait 30
skinDump sk/p2rl_three_b.txt
echo == swap back %(label)s
com_pause 0
wait 1000
com_pause 0
wait 1000
reloadModels
com_pause 0
wait 30
nextFrame
com_pause 0
wait 30
skinDump sk/p2rl_after.txt
echo == done
quit
""" % {"label": LABEL})
open(os.path.join(SAVE, "sk_p2rl.cfg"), "w", newline="\n").write(cfg)

original = open(MESH, "rb").read()
three = open(SWAP, "rb").read()
events = []


def watch(stop):
    swapped = back = False
    while not stop.is_set():
        try:
            txt = open(LOG, encoding="latin1").read()
        except OSError:
            txt = ""
        if not swapped and ("== swap now " + LABEL) in txt:
            open(MESH, "wb").write(three); swapped = True; events.append("swapped in the three-joint file at %.1f" % time.time())
        if swapped and not back and ("== swap back " + LABEL) in txt:
            open(MESH, "wb").write(original); back = True; events.append("put the four-joint file back at %.1f" % time.time())
        time.sleep(0.05)


stop = threading.Event()
t = threading.Thread(target=watch, args=(stop,), daemon=True)
try:
    t.start()
    r = subprocess.run([sys.executable, os.path.join(P7, "tools", "rigrun.py"), "sk", LABEL, "p2a", "sk_p2rl.cfg", "--timeout", "300", "--exe", EXE],
                       capture_output=True, text=True)
    print(r.stdout.strip())
finally:
    stop.set()
    t.join(2)
    open(MESH, "wb").write(original)
for e in events:
    print(e)
