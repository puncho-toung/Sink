# Phase 7, state for whoever continues (written 2026-12-17 14:00; the director keeps this current)

**State of 2026-12-17 14:30: the owner stopped all four agents and had the main tree committed and pushed as it stood.** Branch `cacked_skinning` on `origin` (puncho-toung/Sink), two commits on top of `80ccf968`: `93ba2346` (the DX12 pacing fix and the five older fixes, 14 files) and `ee5881e9` (the director's collision, AAS, stack and idLib fixes, 19 files). The worktree `rbdoom-unified` is on that branch now; its exe is `build-mx\keep\RBDoom3BFG-cacked_skinning-ee5881e9.exe` (= `phase7\bin\main-08.exe`). Nothing of agents `cm`, `sk` and `dx` is in it: their fixes are unmerged, the second opinion had ruled on none of them, and all three were stopped in the middle of a second round, so their trees may hold half-finished edits (check each against its own `answer.md` and `changed.py` before using anything). The table and the "owed" list below describe the plan as it stood before the stop.

**The owner's rule for any further testing with agents (14:10): game runs must never happen at the same time. Each session's game spikes the others' latency and the timing data is garbage. A game taking the focus is fine; no background-window machinery is wanted.** `tools\rigrun.py` now runs one game at a time for all agents together; agent `dx`'s own `dxrig.py` still has two slots and must be changed before it is used again. Measured runs also need no build running.

Start here, then `COMMON.md` (rules, trees, tools), `main\fixes-done.md` (everything changed in main with its proof), the four briefs and the agents' `answer.md` files.

The owner's order: fix the DX12 renderer bugs and the collision bugs that had been found; every newly found fault gets a second opinion from a Fable before it is acted on; exhaustive testing and bug finding so that skinning and collision can be built on; no hacky fixes, no tests bent to pass; up to two Opus and two Fable agents at max effort. On 17 December 13:54, after a session stop: "finish the work properly".

**Every message to an agent starts with the keyword `ultrathink`** (the owner's order of the morning, repeated at 14:05: "make all agents use ultrathink as well"), and every agent runs at max effort.

## Where things are

| Who | Tree | State |
|---|---|---|
| director | `rbdoom-unified` (main), exe `phase7\bin\main-08.exe` | The 8 known collision faults fixed and proven against the frozen exe; the second opinion's corrections J1 to J3 in; AAS made-from check, 16 MB stack, `idStr::Append`, reload of a rebuilt map's collision, the fuzz corpus's lost case. 33 files differ from HEAD, nothing committed. Reference digests unchanged (0xbbee187f; 0x48128b22 / 0x6917c14c) |
| `judge` (Fable) | reads only | Batch 1 done (`judge\answer.md` parts 1 and 2). Batch 2 (the collision agent's 8 fix diffs and findings) and batch 3 (the skinning agent's 6 diffs and findings) asked, not yet written |
| `cm` (Opus) | `rbdoom-u7-cm` | Round 1 done: `cm\answer.md`, `fix-1..7,9.diff` (stock trace defects and the save/load combat-model fault), tests. Round 2 running: the far-from-origin (Plücker) fix, unsettled cases, cost of fix-3, S8/S9, merge-ready delivery in `cm\merge\` |
| `sk` (Opus) | `rbdoom-u7-sk` | Round 1 done: `sk\answer.md`, `fix-1..6.diff`, tests. Round 2 running: damaged-cache corpus, open items, Vulkan, M1 to M5, merge-ready delivery in `sk\merge\` |
| `dx` (Fable) | `rbdoom-u7-dx` | Running, first round not finished: pacing second read (faults found and fixed), pipeline keeper built, Optick quit crash cause found. Left: items 3, 4, 6 of its brief, the proof section, `all.diff`; plus N-6 (shader debug data) and the focus-pause cvar |

The session of the morning ended abruptly at 12:32 with all four agents mid-work; they were resumed at 13:55 by SendMessage (ids are in that session's transcript; a later session that cannot reach them starts new agents from the briefs and the answer files).

## Not merged into main yet

- every fix of `cm`, `sk` and `dx` (each waits for the second opinion; `dx` for its own report);
- the cure for skinned binding sets (sk F9: 70,922 sets with 300 animated models), not built;
- the sound fix for collision far from the origin (cm F5), being written;
- N-6 and the focus-pause cvar (with `dx`).

## Owed at the end

1. Merge in this order: `cm` fixes and tests, `sk` fixes and tests, `dx`'s `all.diff` (three-way where two touched one file: `d3xp\gamesys\SysCmds.cpp` is in both `cm` and `sk`).
2. The full test set on the merged build with the focus pause off: Release, Debug (asserts), AddressSanitizer (`rbdoom-unified\build-asan`, see `main\t_asan.sh`, `main\asan_sum.py`), DX12 and Vulkan; `main\t_cm.py`, `t_gltf.py`, `t_judge.py`, `t_fuzz.py` (1,423 files), every agent's test cfg, the damaged-cache corpus.
3. Timing on a quiet machine (no agent, no build): the cache write of fix 2, the pacing numbers of phase 6 section 7 on the final exe (a borderless run covers the owner's screen: say so first).
4. `phase7\HANDOFF.md`, the memory file `merged-build-review.md`, the final exe into `rbdoom-unified\build-mx\keep\` (nothing there is deleted). The owner's Desktop folder is not written to unless asked.

## Rig facts learned today

- Each agent has its own tree, save folder and game-data folder (`COMMON.md`); `tools\build.py`, `rigrun.py`, `rigmap.py`, `changed.py`.
- A game window without focus pauses the game (`win_wndproc.cpp:296`): scenes that need tics must guard with `com_pause 0` until the cvar is in.
- A Debug build rewrites `base\renderprogs2` with debug-info shaders; delete `dxil_rz`, `spirv_rz`, `dev` and build Release afterwards. Never two builds of one tree at once.
- `rigrun.py` keeps one run a save folder and two games at once; a lock whose runner died is cleared.
