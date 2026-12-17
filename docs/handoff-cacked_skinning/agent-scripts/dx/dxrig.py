"""dxrig.py LABEL MAP CFG --exe PATH [--timeout S] [--quiet] [+set name value ...]
Agent dx's launcher: what phase7/tools/rigrun.py does ( the same settings, save folder testrig/save-dx, game data
testrig/base-dx, the two game slots, the settings file put back, the log copied to phase7/logs/run-dx-LABEL.log ),
and it acts on the game's own window while the game runs. The window is found by the id of the process started here.
A cfg line `echo == act NAME [args]` makes this script do NAME when the line reaches the console log:
  min restore        minimise the window / bring it back and ask Windows for the foreground ( it may refuse )
  cover uncover      a topmost window that takes no focus over the whole game window / remove it
  blur focus         post the window the message a focus loss / gain sends ( WM_ACTIVATE ); the real focus stays
  realblur realfocus give the foreground to a small window of this script / back to the game. Done only when the game
                     is the foreground window at that moment ( nothing of the owner's is disturbed otherwise )
  move DX DY         move the window by DX, DY pixels
  state              only write the window's state
--quiet: before the game starts, wait ( up to 5 minutes ) until no compiler or linker of another agent's build runs:
a build takes every core, and a run beside it has stalls of seconds.
Each action is written to phase7/dx/LABEL.actions.txt with the window's state after it: style, extended style, rect,
client size, iconic, the foreground window. Stops only the process it started."""
import ctypes, os, shutil, subprocess, sys, time
from ctypes import wintypes

HERE = os.path.dirname(os.path.abspath(__file__))
P7 = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(P7, "tools"))
import mkbase

RIG = r"D:\NecroGame\claudespace\plans\skinning-anim-collision-2026-12-14\testrig"
WHO = "dx"
TREE = r"D:\NecroGame\claudespace\rbdoom-u7-dx"

u = ctypes.windll.user32
k = ctypes.windll.kernel32
u.CreateWindowExW.restype = wintypes.HWND
u.CreateWindowExW.argtypes = [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD, ctypes.c_int, ctypes.c_int,
                              ctypes.c_int, ctypes.c_int, wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, wintypes.LPVOID]
u.GetForegroundWindow.restype = wintypes.HWND
u.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
u.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
u.SetForegroundWindow.argtypes = [wintypes.HWND]
u.BringWindowToTop.argtypes = [wintypes.HWND]
u.DestroyWindow.argtypes = [wintypes.HWND]
u.IsWindowVisible.argtypes = [wintypes.HWND]
u.IsIconic.argtypes = [wintypes.HWND]
u.GetWindowRect.argtypes = [wintypes.HWND, ctypes.c_void_p]
u.GetClientRect.argtypes = [wintypes.HWND, ctypes.c_void_p]
u.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.c_void_p]
u.GetWindowThreadProcessId.restype = wintypes.DWORD
u.GetWindowLongW.argtypes = [wintypes.HWND, ctypes.c_int]
u.GetWindowLongW.restype = ctypes.c_long
u.SetWindowPos.argtypes = [wintypes.HWND, wintypes.HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wintypes.UINT]
u.AttachThreadInput.argtypes = [wintypes.DWORD, wintypes.DWORD, wintypes.BOOL]


def setup():
    save = os.path.join(RIG, "save-" + WHO)
    base = os.path.join(save, "base")
    if not os.path.isdir(base):
        sys.exit("save-dx is made by rigrun.py at its first run")
    return save


def alive(pid):
    out = subprocess.run(["tasklist", "/FI", "PID eq %d" % pid, "/NH", "/FO", "CSV"], capture_output=True, text=True).stdout
    return ('"%d"' % pid) in out


def take_slot():
    told = False
    while True:
        for n in (1, 2):
            d = os.path.join(P7, "GAME-slot%d" % n)
            try:
                os.mkdir(d)
            except FileExistsError:
                try:
                    pid = int(open(os.path.join(d, "pid")).read())
                    if not alive(pid): shutil.rmtree(d, ignore_errors=True)
                except (OSError, ValueError):
                    pass
                continue
            open(os.path.join(d, "pid"), "w").write(str(os.getpid()))
            return d
        if not told: print("two games are running; waiting for a slot", flush=True); told = True
        time.sleep(3)


def game_window(pid):
    found = []

    def cb(h, l):
        p = wintypes.DWORD()
        u.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and u.IsWindowVisible(h):
            r = wintypes.RECT()
            u.GetWindowRect(h, ctypes.byref(r))
            found.append(((r.right - r.left) * (r.bottom - r.top), h))
        return True
    P = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    u.EnumWindows(P(cb), 0)
    return max(found)[1] if found else None


def pump():
    m = wintypes.MSG()
    while u.PeekMessageW(ctypes.byref(m), None, 0, 0, 1):
        u.TranslateMessage(ctypes.byref(m))
        u.DispatchMessageW(ctypes.byref(m))


def state(hwnd):
    if not hwnd:
        return "no window"
    r = wintypes.RECT(); u.GetWindowRect(hwnd, ctypes.byref(r))
    c = wintypes.RECT(); u.GetClientRect(hwnd, ctypes.byref(c))
    fg = u.GetForegroundWindow()
    return "style %08x ex %08x rect %d %d %d %d client %dx%d iconic %d foreground %s ( game: %s )" % (
        u.GetWindowLongW(hwnd, -16) & 0xffffffff, u.GetWindowLongW(hwnd, -20) & 0xffffffff, r.left, r.top, r.right, r.bottom,
        c.right, c.bottom, bool(u.IsIconic(hwnd)), fg, fg == hwnd)


def to_foreground(target):
    fg = u.GetForegroundWindow()
    mine = k.GetCurrentThreadId()
    other = u.GetWindowThreadProcessId(fg, None) if fg else 0
    if other and other != mine: u.AttachThreadInput(mine, other, True)
    ok = bool(u.SetForegroundWindow(target))
    u.BringWindowToTop(target)
    if other and other != mine: u.AttachThreadInput(mine, other, False)
    return ok


a = sys.argv[1:]
if len(a) < 3 or "--exe" not in a:
    sys.exit(__doc__)
label, mapname, cfg = a[0], a[1], a[2]
rest = a[3:]
i = rest.index("--exe"); exe = os.path.abspath(rest[i + 1]); del rest[i:i + 2]
timeout = 300
if "--timeout" in rest: i = rest.index("--timeout"); timeout = int(rest[i + 1]); del rest[i:i + 2]
quiet = "--quiet" in rest
if quiet: rest.remove("--quiet")
if not os.path.exists(exe): sys.exit("no such exe: " + exe)


def building():
    out = subprocess.run(["tasklist", "/NH", "/FO", "CSV"], capture_output=True, text=True).stdout.lower()
    return any(('"%s"' % n) in out for n in ("cl.exe", "link.exe"))        # not msbuild.exe: its idle nodes stay for minutes


save = setup()
if not os.path.exists(os.path.join(save, "base", cfg)): sys.exit("no such cfg in save-dx\\base: " + cfg)
sets = {"win_allowMultipleInstances": "1", "fs_basepath": mkbase.make(WHO).replace("\\", "/"),
        "fs_savepath": save.replace("\\", "/"), "fs_resourceLoadPriority": "0", "com_allowConsole": "1",
        "developer": "1", "com_disableAutoSaves": "1", "logFile": "2", "s_volume_dB": "-100", "r_fullscreen": "0",
        "r_windowWidth": "1280", "r_windowHeight": "720", "r_swapInterval": "0",
        "r_graphicsAPI": "dx12", "com_simdMode": "1"}
cmd = [exe]
for n, v in sets.items(): cmd += ["+set", n, v]
cmd += rest
cmd += ["+devmap", mapname, "+wait", "120", "+exec", cfg] if mapname != "-" else ["+wait", "60", "+exec", cfg]
kept = {}
for f in (os.path.join(save, "base", "D3BFGConfig.cfg"), os.path.join(save, "base", "savegame", "profile.bin")):
    if os.path.exists(f): kept[f] = open(f, "rb").read()
log = os.path.join(save, "base", "qconsole.log")
acts = open(os.path.join(HERE, label + ".actions.txt"), "w")
if quiet:
    t = time.time(); calm = 0
    while calm < 3 and time.time() - t < 300:
        calm = 0 if building() else calm + 1
        time.sleep(2)
    print("waited %.0f s for a quiet machine%s" % (time.time() - t, "" if calm >= 3 else " ( a build still runs )"), flush=True)
slot = take_slot()
code = None
helper = None
cover = None
try:
    if os.path.exists(log): os.remove(log)
    t0 = time.time()
    p = subprocess.Popen(cmd, cwd=r"D:\NecroGame\claudespace\NecroGameBuild")
    pos = 0; hwnd = None; tail = ""
    while True:
        code = p.poll()
        if code is not None: break
        if time.time() - t0 > timeout:
            p.kill(); p.wait(); code = "TIMEOUT after %d s, stopped" % timeout; break
        pump(); time.sleep(0.01)
        if not os.path.exists(log): continue
        with open(log, "r", errors="replace") as f:
            f.seek(pos); new = f.read(); pos = f.tell()
        tail += new
        while "\n" in tail:
            line, tail = tail.split("\n", 1)
            if "== act " not in line or line.lstrip().startswith("]"): continue
            words = line.split("== act ", 1)[1].strip().split()
            act = words[0]
            if hwnd is None: hwnd = game_window(p.pid)
            res = ""
            fg = u.GetForegroundWindow()
            if hwnd is None: res = "no window"
            elif act == "min": u.ShowWindow(hwnd, 6)
            elif act == "restore": u.ShowWindow(hwnd, 9); res = "fg %s" % bool(u.SetForegroundWindow(hwnd))
            elif act == "cover":
                r = wintypes.RECT(); u.GetWindowRect(hwnd, ctypes.byref(r))
                cover = u.CreateWindowExW(0x00000008 | 0x08000000 | 0x00000080, "STATIC", "dx_cover", 0x80000000 | 0x10000000,
                                          r.left, r.top, r.right - r.left, r.bottom - r.top, None, None, None, None)
                res = "cover %s" % cover
            elif act == "uncover":
                if cover: u.DestroyWindow(cover); cover = None
            elif act == "blur": u.PostMessageW(hwnd, 6, 0, 0)
            elif act == "focus": u.PostMessageW(hwnd, 6, 1, 0)
            elif act == "realblur":
                if fg != hwnd: res = "skipped: the game is not the foreground window"
                else:
                    if helper is None:
                        helper = u.CreateWindowExW(0, "STATIC", "dx focus helper", 0x10CF0000, 40, 40, 320, 120, None, None, None, None)
                    res = "helper %s fg %s" % (helper, to_foreground(helper))
            elif act == "realfocus":
                if helper is None or fg != helper: res = "skipped: the helper is not the foreground window"
                else: res = "fg %s" % to_foreground(hwnd)
            elif act == "move":
                r = wintypes.RECT(); u.GetWindowRect(hwnd, ctypes.byref(r))
                u.SetWindowPos(hwnd, None, r.left + int(words[1]), r.top + int(words[2]), 0, 0, 0x0001 | 0x0004 | 0x0010)
            elif act == "state": pass
            else: res = "unknown action"
            pump(); time.sleep(0.25); pump()
            acts.write("%.2f s %s %s | before: foreground %s ( game: %s ) | after: %s\n" % (
                time.time() - t0, " ".join(words), res, fg, fg == hwnd, state(hwnd)))
            acts.flush()
    dt = time.time() - t0
finally:
    for h in (cover, helper):
        if h: u.DestroyWindow(h)
    acts.close()
    shutil.rmtree(slot, ignore_errors=True)
    for f, d in kept.items(): open(f, "wb").write(d)
out = os.path.join(P7, "logs", "run-%s-%s.log" % (WHO, label))
if os.path.exists(log):
    shutil.copy(log, out)
    print(WHO, label, "exit", code, "%.0f s" % dt, "log:", out)
else:
    print(WHO, label, "exit", code, "%.0f s" % dt, "NO console log was written")
