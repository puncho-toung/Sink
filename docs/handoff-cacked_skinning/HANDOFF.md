# Handoff: branch `cacked_skinning` (2026-12-17, 15:00)

This branch is the merged engine (sound, UnifiedRenderer0.92, the skinning and collision line) with the DX12 pacing fix and one day's collision fixes committed. It was committed and pushed on the owner's word while a larger job was unfinished: three agents had found and fixed further faults in collision, skinning and the DX12 renderer in their own copies of the tree, and **none of that is merged**. Their fixes, reports and the state of their trees are in this folder so that the work can be taken up from the repository alone.

Nothing is running. All four agents were stopped by the owner at about 14:15.

## 1. What the owner asked (their words, 17 December)

- Morning: "Fix the DX12 specific bugs in the renderer and collision that have been found, and if more are found, consult with another fable subagent to see if they're worth acting upon. These are foundational building blocks of the engine that everything else has to depend upon, troubleshooting problems in this down the road is going to be a pain in the ass, so I need exhaustive testing and bugfinding to make sure the skinning and collision work. You can use up to two opus 5.5 agents at Max effort, and 2 Fable 5.2 agents at Max effort, and turn on ultrathink for them as well."
- "No hacky fixes that break from trivial changes, and no cooking the test suites to make things pass if a task is tedious."
- 13:54, after the session had ended by itself at 12:32 and cut every agent off: "Is everything fixed", then "finish the work properly".
- 14:05: "make all agents use ultrathink as well".
- 14:10: "why is each subagent launching the game over the top of each other? What are you even coordinating?" and, when the director began to build a way to run the games behind his windows: "no, let them take the focus, they just need to not be happening at the same time so timing readings can be made more accurately. Right now there's just a bunch of garbage data because each session is spiking the other's latency". He stopped the agents.
- Then: "just commit and push the build as cacked_skinning" and "Make a commit note with handoff details with the push".

The standing rule from 16 December still holds: a finding may not end in "it could be A or B".

## 2. State

- Repository `puncho-toung/Sink`, branch `cacked_skinning`, pushed. On top of `80ccf968` (which had been local only and went up with it):
  - `93ba2346` DX12 pacing fix and the five older fixes (14 files, +450 -15). What it is and how it was measured: the phase 6 handoff (on the development PC: `plans\merged-build-review-2026-12-15\phase6\HANDOFF.md`).
  - `ee5881e9` the director's collision, AAS, stack and idLib fixes (19 files, +401 -102). Section 3.
  - this commit: the handoff folder only, no source.
- On the development PC the worktree `rbdoom-unified` is on this branch and clean. The exe of `ee5881e9` is `rbdoom-unified\build-mx\keep\RBDoom3BFG-cacked_skinning-ee5881e9.exe` with its `.map` (the same bytes as `build-mx\Release\RBDoom3BFG.exe`). The owner's Desktop game folder was not touched: it still holds the pace-8 exe of 16 December.
- Left on the PC by this phase (all under `D:\NecroGame\claudespace`): `plans\merged-build-review-2026-12-15\phase7` (3.5 GB: 144 exes and maps in `bin`, logs, the agents' folders); the trees `rbdoom-u7-cm` (0.9 GB), `rbdoom-u7-sk` (2.6 GB), `rbdoom-u7-dx` (2.6 GB), `rbdoom-u7-ref` (0.1 GB, the state before the phase, read-only); in the test rig (`plans\skinning-anim-collision-2026-12-14\testrig`) four `base-<name>` folders of 0.8 GB each (their `maps` and `generated` are copies, **every other folder in them is a link into the game's data: never delete them recursively**) and four `save-<name>` folders; `rbdoom-unified\build-asan` (an AddressSanitizer build folder). D: has 4.0 TB free. Nothing of it is needed by the branch; all of it is needed to continue from where the agents stopped.

## 3. What is in the branch from today, and how it was proven

Each row was shown by a run against the exe of 16 December ("old"). The scripts are in `director-tests\`; the full table with every number is `reports\director-fixes-and-proofs.md`.

| Fault | Change | Proof |
|---|---|---|
| `TrmFromModel_r` copied a polygon's edges into `edges[16]` unchecked | polygons of more than 16 edges are refused; bounding-box fallback | a plate of 19 corners as a moveable's clip model: old dies with an access violation, new runs on |
| Two model names shared one `.bcmodel`; the stored name was not compared | the name is compared; this build writes `x.lwo.bcmodel`; `FindModel` compares as paths and has an index | old lists 6, 11, 16 copies after three rounds of `moveable_binder2`, new lists 2 |
| A collision file was judged current by an XOR checksum in which a whole-brush material change cancels | files carry the checksum joined with `identity.brushes`; the old value is still accepted, so no file goes stale | a pillar made `common/nodraw`: old keeps 7 brushes, new rebuilds to 6 |
| The same for an `.aas` | the compiler writes the map's identity in a comment; `Load` refuses a file from another map state | the new exe refuses the `.aas48` after the pillar change; the old exe still reads a new file |
| A `.gltf` with a `.bin` had two time stamps | one | the `.bin` alone replaced: old keeps the old collision, new rebuilds |
| A model without a cache was built in the tic of its first spawn | built at the def's precache in a tree of loose files; `clipmodel` is precached | old writes the cache at the spawn in play, new at the precache |
| The session that rebuilt a map's collision ran on other models than later sessions | it reloads the file it wrote | both sessions give one digest now |
| The binary writer grew five lists by 16 | sized once | the cache file is byte for byte equal |
| 1 MB stack (the CMake port had lost the stock 16 MB) | `/STACK:16777216,65536` for the game and `rbdmap` | exe headers; `idRenderProgManager::Init` alone used 748 KB, `buildGame` needs 1.3 MB |
| `idStr::Append( text, l )` read `text[ l ]` | length tested first | AddressSanitizer reported it; not run again after the fix |

Two faults in these fixes were found by the second opinion and corrected before the commit (`reports\second-opinion.md`, J1 and J2): a hang in the new index after a mismatched model file, and an older cache still accepted after the map's own file was refused. Both are shown by a run.

Reference values, unchanged on DX12 and Vulkan with the committed exe: `clipTraceTest 10000 1` 0xbbee187f; `clipSectorTest 10000 1` 0x48128b22 / 0x6917c14c; `simdTest` passes.

**Not proven on the committed state:** the Debug round (no assert, about 323,000 live sector checks) and the AddressSanitizer round (72-monster fight, ragdolls, gibs, corpses, save and load, reloads, a map change, 1,422 damaged collision files: nothing but the `idStr::Append` read and one false alarm of the tool) ran on the states of 10:15 to 10:35, before the corrections J1 to J3, the AAS change, the stack, `idStr::Append` and the reload of a rebuilt map. They must be run again.

## 4. Found and not in the branch

Every fix below is the work of an agent in its own tree, tested there by that agent. **The second opinion had ruled on none of them when it was stopped, and nobody else has read them.** Treat each as a proposal.

### 4.1 Collision (`reports\collision-agent.md`; `unmerged\collision\`)

Stock defects of the 2012 code unless said. With `fix-1` to `fix-7` and `fix-9` applied together `clipTraceTest 10000 1` moves from 0xbbee187f to 0x52f84f20; section 3 of the report says which cases move for which fix.

| | Fault | Fix |
|---|---|---|
| F2 | After a load, the combat model of an actor that was never shown is linked with no model; shots at it are traced against the world model placed at the actor. 13 of 34 after a real save and load. This is the failing `testSaveRoundTrip` (39 differences) | `fix-9` (0 differences after) |
| F3 | A model-vertex contact is reported where it would be had the moving body stayed at its start: off by the distance travelled, 175 of 1,492 box hits. Feeds impulses, decals, pushers | `fix-7` |
| F4 | `PointContents` tests only the leaf's brushes: 210 of 423 points inside a brush read empty on alphalabs4 | `fix-1` |
| F5 | Plücker lines are taken from the model's origin and lose their sign far from it: boxes pass into boxes 56 times in about 1,500 at 32,768 units and 186 times at 120,000; two consistency properties fail 3,700 to 4,400 units out on alphalabs4 | **none.** `exp-8` is an experiment that flips 9 of 1,000 long traces; a per-edge origin was being written when the agent was stopped (`CollisionModel_pluecker.h` in its tree, state unknown) |
| F6 | Four rotation culls are unsound: a box can turn into a slab | `fix-3` (culls removed; **cost not measured**) |
| F7 | `Rotation180` turns the trace model's vertices to the start angle but not its face normals | `fix-4` |
| F8 | A rotating edge pair whose lines first meet off the edges is dropped | `fix-5` |
| F9 | A vertex stopped where it is furthest from a plane is tested with a line parallel to the plane | `fix-6` |
| F10 | The cancelling root of the rotation quadratics is lost when `c == 0` | `fix-2` |
| S8 | `ConvertMesh`: a mesh face of more than 64 indices writes past a 64-point stack winding (the fork's code; by reading, not run) | none |

Cleared: the collision code is not called from two threads at once; packed sectors against the legacy walk, about 350,000 checked gathers on three maps, 0 differences. Not settled by the agent: two box rotations that still miss an edge-edge contact with every fix on, one world trace that ends inside a brush, three rotation edge contacts 0.66 to 0.72 off the edge, `ConvertBrush` ORing the contents of every side but the last, a `_default` polygon's contents changing through text.

Its test commands (`cm_propertyTest`, `clipModellessTest`, `clipMapContentsTest`) exist only in its tree, mixed with the fixes as switches that default to off: `unmerged\trees\cm-tree-as-stopped.diff`.

### 4.2 Skinning and animation (`reports\skinning-agent.md`; `unmerged\skinning\`)

| | Fault | Fix |
|---|---|---|
| F1 | An anim whose joint count differs from its model is accepted: a synced clip with fewer joints writes past stack buffers in `BlendAnim`; one joint more crashes at load (stock) | `fix-1` |
| F3 | Synced clips of one length and other frame rates are read with the first clip's frame numbers (stock) | in `fix-1` |
| F4 | `setSyncedAnimWeight` with clip number 3 overwrites the blend's cycle and frame (stock) | `fix-2` |
| F5, F6 | `frameRate 0` in an `.md5anim` divides by zero at load; an `.md5mesh` whose vertices name weights past its list is warned about and then read past (stock) | `fix-3` |
| F7 | `ConvertTimeToFrame` overflows after 24.9 hours of game time (stock) | `fix-4` |
| F2 | After switching `r_useGPUSkinning`, models whose pose stands still are drawn in bind pose or skinned twice (stock) | `fix-5` |
| F8 | A glTF whose rest pose is not its bind pose is skinned wrongly, 0.24 to 0.89 units on a 50-unit model (the fork's loader of 11 December) | `fix-6` (raises the `.bglb` cache version) |
| F9 | A skinned draw's binding set is keyed by where its joints sit in the frame's buffer: 0.03 new sets a frame in a 72-monster fight, but 300 animated models of six types made about 78 a frame while they were added and the cache held 70,922 (at least 291 MB) | **none.** Proposal: bind the whole joint buffer once a frame and pass the first joint with the draw; touches 25 shaders and both APIs |

Minor (M1 to M5 in the report): `setFrame 1` shows the base frame; `GetJoint` off by one; weights beyond four and glTF joint scale dropped without a word; `AF_CreateMesh` allocates joints unrounded while `TransformJoints` reads two at a time.

Cleared: the SSE2 joint code is bit-equal to the generic code on every non-NaN input; CPU and GPU skinning draw the same shape; save and load restore a blend in progress and ragdoll poses bit for bit; the skeletal-LOD shared write is gone. Fixes were checked on DX12 only. A second round (damaged binary caches, Vulkan, the minor items) had begun: `unmerged\trees\sk-tree-as-stopped.diff` holds whatever of it was in the tree, finished or not.

### 4.3 DX12 renderer (`reports\dx12-agent-in-progress.md`; `unmerged\trees\dx-tree-as-stopped.diff`)

The agent never delivered: its report is marked work in progress and its tree (35 changed source files) was stopped in mid-work. By its own report it had:

- **Pipelines at first draw:** a "pipeline keeper" that stands in front of the device, records every shader, layout and pipeline asked for, and makes them at the end of a level load. Objects that reached the driver in play: 432 before, 4 on a second launch.
- **The pacing fix, second read:** the game ran slow on a monitor of 3 or 4 refreshes a tic whenever frames were late (15.5 and 12.3 tics a second where 20 and 15 were due); the present now counts refreshes and the loop keeps the remainder.
- **Optick's crash on quitting:** one cause (a thread that ended during a capture leaves an entry whose pointer is written at shutdown); fixed. `GPUStorage::Stop` checks its command buffer.
- **Texture uploads never freed:** the level's upload list now lives for one load; system memory held by the device 298 MB after every load where it was 570 rising to 645 MB.
- **A null root signature in NVRHI** is no longer written through (four NVRHI files changed; said first in its report).
- Not reached, or reached and not written up: `Present`'s result and a removed device, Alt+Enter, the smaller items of its brief, the proof section, the Debug round, its `all.diff`. Asked of it at 13:55 and state unknown: shader debug data out of the Debug configuration (N-6 below), a cvar so that a window without focus need not pause.

### 4.4 Rulings of the second opinion that wait on the owner (`reports\second-opinion.md`)

- The sound bake (`.sndbake`) is judged current by the same weak checksum; the same cure fits; they are the sound work's files.
- The multiplayer content digest uses the weak value too; the strong one changes what peers compare.
- A stock map this build has never written a `.cm` for still trusts the weak value; closing that makes each extracted stock map rebuild once.
- `idRenderProgManager::Init`'s table of 566 rows as constants instead of 748 KB of stack: nothing forces it now that the stack is 16 MB.
- **Ruled "act now", not done:** N-6: a Debug build compiles the shaders with debug data into the folder the Release build uses, and a later Release build does not write them again. Until it is fixed: after a Debug build delete `base\renderprogs2\dxil_rz`, `spirv_rz` and `dev` and build Release. Never run two builds of one tree at once.

### 4.5 Still open from the phase 6 handoff

Reflex / NVAPI for full GPU clocks, the blood decal's reflection march, GTAO per power state, the NVIDIA power-mode test, the questions about the 5090 machine: untouched by this phase.

## 5. What the tests of this day are worth

- **Timing numbers taken on 17 December are not evidence.** Up to two games and several builds ran at once and spiked each other; the owner saw it before the director did. That covers the cache write (311 against 205 ms), every millisecond figure in the agents' reports, and any "worst frame" time. Counts, digests, bytes and exit codes stand.
- **A game window that loses the focus pauses the game** (`neo\sys\win32\win_wndproc.cpp:296`, `com_pause`). With several agents starting games, runs lost the focus. Tests that are console commands (the digests, the property tests, the corpus, the name, stale-file and glTF tests) do not need tics and stand. Scenes that need tics stand where their own counters show activity (the packed-sector verification counted its checks; the sanitizer fight ran 300 tics in its window) and are otherwise unproven.
- The corpus of damaged collision files named one file twice: 1,422 ran, not 1,423; the lost case (`cut16.cm`) is restored in `director-tests\fuzznames.txt` and has not run yet.

## 6. How to continue

1. **Rule first.** What a second opinion still owes is written out in `briefs\later-instructions.md` (batches 2 and 3): read the collision agent's eight diffs and the skinning agent's six as a reviewer who expects a fault, and rule act / do not act / the owner's call on each finding. The same file lists what each agent's second round was to deliver.
2. **Then merge,** collision first, then skinning, then the renderer. The fix diffs have repository paths and were made against the state before `ee5881e9`; each of the 15 passes `git apply --check` on `ee5881e9`, taken alone (from the repository root: `git apply --check docs\handoff-cacked_skinning\unmerged\collision\fix-1.diff`). Together they were applied only by the collision agent, to the earlier state. The tree diffs are a record of unfinished trees: take from them, do not apply them whole. `d3xp\gamesys\SysCmds.cpp` is in both the collision and the skinning tree.
3. **Then the whole test set on the merged build,** one game at a time: Release, Debug, AddressSanitizer (`director-tests\t_asan.sh`, `asan_sum.py`), DX12 and Vulkan; `t_cm.py`, `t_gltf.py`, `t_judge.py`, `t_fuzz.py`; the agents' test commands.
4. **Timing last, on a quiet machine:** no agent, no build, one game.

Rules for agents, learned today:
- **One game at a time for everyone, from the first minute.** `tools\rigrun.py` does that now; the DX12 agent's own launcher (`agent-scripts\dx\dxrig.py`) still has two slots. No build while a measured run is going. A game taking the focus is fine; no machinery to hide the windows is wanted.
- Each agent in its own copy of the tree with its own save and game-data folder (`tools\mkbase.py`: the engine writes into `fs_basepath`), a read-only reference copy to diff against, and the report written as the work goes, because a session can end without warning.
- Every message to an agent starts with `ultrathink`.

## 7. Corrections to what the director said during the session

- "The AddressSanitizer round is clean" and "the Debug round is clean" were true of the builds of 10:15 to 10:35, not of what is committed.
- The first version of the stale-collision proof used a material name that does not exist in this game's data (`textures/common/nonsolid`); the pillar stayed solid. The second opinion caught it; the proof in section 3 is the corrected one.
- The fix for the model-name index hung after a mismatched model file. The second opinion caught it by simulation; no test of the director's had reached that path.
- Two games at once was the director's own rig setting, kept even after the focus pause was known. The agents were not at fault.
- The first AddressSanitizer build failed because it ran beside a Debug build of the same tree, and that Debug build left debug shaders in the main tree; they were rebuilt and compared byte for byte with a clean Release build.
- 458 sanitizer reports a run are one false alarm of the tool (a local of NVRHI's `BindingLayoutItem` helper marked out of scope before its last three bytes are copied); the director's first explanation of why was not the right one, the second opinion's is.

## 8. What is in this folder

| Path | What |
|---|---|
| `HANDOFF.md` | this file |
| `reports\director-fixes-and-proofs.md` | every change of `ee5881e9` with its proof, the second opinion's findings and what was done |
| `reports\collision-agent.md`, `skinning-agent.md` | the two hunting agents' first-round reports (findings, tests, what was not reached) |
| `reports\dx12-agent-in-progress.md` | the renderer agent's unfinished report |
| `reports\second-opinion.md` | the review of the director's fixes (part 1) and the rulings N-1 to N-7 (part 2) |
| `reports\state-at-the-stop.md` | the director's state file, with the plan as it stood |
| `briefs\` | the rules for every agent, the four briefs, and `later-instructions.md`: what each agent was asked afterwards and had not finished |
| `unmerged\collision\fix-*.diff`, `unmerged\skinning\fix-*.diff` | the proposed fixes, one a file, against the state before `ee5881e9` |
| `unmerged\trees\*-tree-as-stopped.diff` | each agent's whole tree against that state: tests, switches and unfinished second-round edits together |
| `tools\`, `director-tests\`, `agent-scripts\` | the rig tools, the director's checks, and the agents' own scripts and fixture generators (paths in them are the development PC's) |

`.gitattributes` here keeps the patches' bytes: they hold the line ends of the files they change.
