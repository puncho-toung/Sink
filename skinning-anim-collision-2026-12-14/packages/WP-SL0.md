# `WP-SL0` — Measurement first: the town maps in the game, the share of repeated chunks in real maps

**Track:** 6 (Sharelocked Prefabs; drafted as cluster F), measurement (the plan's evidence-first rule, `WP-U0`)
**Priority / Order:** 1st of cluster F. S0-1 .. S0-5 need no engine change and run now; S0-6 .. S0-8 need only the
game of `join-91m` and the town maps. Their numbers decide `WP-SL3`'s expected compile time, `WP-SL4`'s Owner
decisions 1 and 2, and `WP-SL5`'s choice between candidates (A) and (B).
**Primary Owners:** scripts only, in `plans/single-map/2C/instancing/` (beside `town.py`); a run driver in the pattern
of `plans/map-graph/gates-2b/runs/r32-game/drive.py`. No engine or editor source changes.

Line numbers are join-91m's (`5d1c353f`); re-verify on the plan's target branch.

---

## 1. Purpose

Nothing at run time has been measured (`review/design2/RULINGS.md` section 3). Before any of `WP-SL2` .. `WP-SL6` is built, measure what
can overturn their choices, with today's compiler and game, and count how much of the user's real maps would be
shared. Each measurement below says what it decides.

## 2. Design

### 2.1 What exists

- `town.py` builds one 27-brush building placed N times (`PITCH = 384`, `town.py:23`) in a sealed box with one light
  (`:92` `'"light_radius" "%d %d 600"' % (half + 64, half + 64)`), in two forms: copies (every brush in the world) and
  shared (one `func_static` master, every other copy a `func_static` with `model` = the master, `:82`, `:85`), and
  compiles them with the join's rbdmap (`:20` `EXE = CS / 'build-win-j91m/tools/compilers/Release/rbdmap.exe'`) through
  `compile_map(..., words=('noAAS', 'noAcoustic'), ...)` (`:106`). Results for N = 4, 25, 100, 400 are in `town/`.
- The copies form is, by ruling, exactly what `WP-SL3`'s visibility, `WP-SL4`'s collision and `WP-SL5`'s (B) drawing
  produce at run time: **every run-time measurement of the copies form is a measurement of the shared design's run
  time** (collision bit for bit by `WP-SL4`; drawing up to the per-surface split of `WP-SL5` 2.2). The shared form is an
  upper bound of candidate (A)'s cost: each copy there is a full game entity (spawn, clip model, think list) on top of
  a render definition.

### 2.2 The measurements

**S0-1 Compile phases (done, read from `town/`).** At 400 copies: `optimize` 167,939 ms of 172 s
(`town_copies_400.log:4871`), T-junctions 1,568 ms (`:4873`), collision build 525 ms and write 541 ms (`:4880`, `:4881`),
the BSP-side phases about 1.3 s (`:4861`-`:4868`); the collision model 15,128 KB (`:4856`); 4,728 warnings
"ChopWindingWithBrush: primitive 0 more than 128 windings" (count of the line in the log). Decides nothing alone; it
is the baseline.

**S0-2 The world side of `WP-SL3`, with today's compiler.** A variant of `town.py` (proposed `town2.py`, same folder)
writes `town_caulk_N`: the copies form with every building brush in `textures/common/caulk`, which seals
(`base/materials/invisible.mtr:96` `forceOpaque			// will still seal levels`) and makes no drawn face
(`usurface.cpp:405`). Compile N = 25, 100, 400, 1,600 with the same command as `town.py:106`.
*Decides:* the expected compile time of `WP-SL3` (the world cut by copies, the copies' faces gone): if `optimize`
stays near 168 s at 400, the time is in the footprint-cut floor, not in the copies, and `WP-SL3` 2.5's estimate is
wrong; the `.proc` world part's size. Also the leak verdict and `portal summary` must equal the copies form's.

**S0-3 Rotated and flush variants.** `town2.py` also writes (a) `town_rot_N`: each copy yawed by a non-multiple of
90 degrees (17 + 23 k degrees), its brushes as Valve 220 point triples rotated in double and written to 17 digits;
(b) `town_seam_N`: copies in rows of 8, wall against wall with no gap, on the floor, and rows ending flush against a
world wall; (c) `town_lights_N`: the copies form with 16 lights of radius 600 spread over the town. Each in copies and
shared forms. *Decides:* (a) the `.cm` and compile cost of rotated copies, the input to `WP-SL4`'s prediction-hit
question (the hit rate itself needs `WP-SL4`); (b) the maps for every seam gate (`WP-SL4` Gates C, D; `WP-SL3`
Gate A); (c) the per-copy light cost of candidate (A) in S0-6.

**S0-4 Share-class maps for the gates.** `town2.py` writes each map of S0-2/S0-3 once more in the ruled map text
(`review/design2/RULINGS.md` section 5): one `func_sharechunk` (brushes in the building's coordinates, key `name`) and one
`info_shareplace` a copy (`chunk`, `origin`, `rotation` nine numbers). Today's engine cannot compile them; they are the
inputs of `WP-SL2` .. `WP-SL6`'s gates, and their geometry equals the copies form's.

**S0-5 Census of real maps.** A script (proposed `share_census.py`, standard library only, reads `.map` text, writes a
CSV and a summary) over the maps the user names (Owner decision 1):
- per `func_group` with `_tb_prefab` and `_tb_prefab_hash` (`review/design2/RULINGS.md` section 3): the prefab, its copies, brushes and
  patches per copy, whether entities carry `_tb_group` = the group's `_tb_id` (a prefab with an entity cannot be
  sharelocked: `WP-PK1`), and the class of its `_tb_transformation` (identity, translation only, 90-degree yaw, other
  rotation, mirror or scale: the last cannot be locked, RULINGS section 1);
- the same for groups that share a `_tb_linked_group_id` but carry no prefab key (repeats the mapper could make
  prefabs of);
- totals: brushes in the map; brushes in groups with 2 copies or more; of those, lockable; the `.map` bytes those
  copies take (their text span) against one copy a group plus 200 bytes a record (estimate of a record's text).
*Decides:* whether sharelocking pays on the user's maps at all (`.map`, `.proc`, `.cm` bytes; compile time), the copy
counts and brush counts for `WP-SL4`'s RAM figure and `WP-SL5`'s video-memory question (S0-8), and whether patches in
prefabs matter (`WP-SL2` Owner decision 3). A search of this PC's claudespace for `.map` files holding `_tb_prefab"`
or `_tb_linked_group_id` (60 s) found none, so the census waits for the user's maps.

**S0-6 Frame time, the town in the game.** A run driver (proposed `sl0/drive.py`) in the pattern of the r32-game
driver (`eng.py send` / `waitfor.py`, `drive.py:31`-`:32`), on the join's game, Windows, window in front (user notes:
a background window runs 50-75 % slower), `+set in_mouse 0`, `g_stopTime 1`, `noclip`, a fixed list of `setviewpos`
poses: (1) above the town looking down at all copies, (2) street level down a long street, (3) inside a building,
(4) at the town edge facing out. For each map of {copies, shared} x {N = 25, 100, 400, 1,600} and `town_lights_N`:
`com_speeds 1` front-end and back-end milliseconds (`Common.cpp:85` `idCVar com_speeds( "com_speeds", "0", ...`) over
300 frames per pose, `r_showPrimitives 1` (`RenderSystem_init.cpp:252` "report drawsurf/index/vertex counts"),
`r_useParallelAddModels` 1 and 0; both orders on one day (user notes: same-day baseline).
*Decides:* `WP-SL5`'s choice. (shared - copies) at a pose is an upper bound of (A)'s per-frame price for that many
visible copies; copies' time is (B)'s.

**S0-7 Trace cost and seam behaviour.** (a) On copies and shared forms of `town_seam_N` and `town_N`:
`cm_testCollision 1` with `cm_testModel 0` at fixed origins between buildings (`CollisionModel_debug.cpp:396`-`:408`,
the timed loop `:496`-`:499`) gives the world-model trace cost that `WP-SL4` keeps; it cannot trace the shared form's
clip models, so (b) a scripted player walk through the same streets with `g_clipProfile 1`
(`Clip.cpp:1008` "time outermost clip queries for MAP statistics") on both forms, read back with `listMap`
(`SysCmds.cpp` `Cmd_ListMap_f`) for the clip-query time, gives the clip-model alternative's price (an entity's clip
model is the same query path as `WP-SL4` 2.7's world-owned one). (c) Seam census of today: the walk of (b) along
`town_seam_N`'s flush walls, strafing into the wall, and over the row's flush floor joins, logging every stop with
`getviewpos` per frame: the copies form is today's unique-brush behaviour (the baseline of `WP-SL4` Gate SL4-D);
the shared form shows the clip-model alternative's seams without an edge mask.
*Decides:* `WP-SL4` 2.7 with numbers (expected: (b) shared slower near many copies; (c) shared catches where copies do
not).

**S0-8 Memory and load.** For each map of S0-6: map load time (the engine's load phases; `load phase bproc`
`RenderWorld_load.cpp:2145`; "msec to load collision data" printed by the collision build, `CollisionModel_load.cpp:5176`,
or by the `.cm` load), `listMap` MAP bytes (models, `cm`), and the process's peak working set (Windows
`Get-Process` PeakWorkingSet64). *Decides:* RAM per copy of `WP-SL4`'s stamped model (copies form) against the census
counts (S0-5) and the 16 GB budget; video bytes per copy of (B) (copies form models) against the 8 GB budget; together
with S0-6 the input to `WP-SL5` Owner decision 1. If `listMap` does not separate vertex-buffer bytes (not read), the
copies' vertex bytes are computed from `r_showPrimitives` vertex counts x 32 bytes (estimate).

### 2.3 What cannot be measured before something is built

- `WP-SL4`'s file size, prediction hit rates, decode time (needs the codec); its equality is a gate, not a measurement.
- `WP-SL5` (B)'s stamping time at load; (A) without the game entity around it (only its upper bound, S0-6).
- `WP-SL3`'s exact world compile (S0-2 approximates it with caulk: the caulk faces' sides still clip as copies' would,
  but the T-junction pass sees no copy edges in either; the approximation is close by construction, not proven).
- `WP-SL2`'s parse cost at 10,000 records (a parse of the S0-4 maps needs `WP-SL2`).
- Catches at seams of the stamped model: by `WP-SL4`'s equality they are the copies form's (S0-7 c), which is
  measurable now.

### 2.4 Corrections from review r2 (reviewer A, `review/r2/opusA/report-part2.md`; each cited line checked by the director)

Everything the package names exists on the Windows PC (the join's game and `rbdmap`, the farm, `eng.py`, `waitfor.py`, the r32 driver, the town kit, every cvar and command). S0-1 to S0-4 can run as written; S0-5 waits for the owner's maps. Three steps cannot give what they promise as written:

1. **S0-7 (b) and (c) need a movement driver that does not exist (A-29, MAJOR as drafted).** The only scripted walk, `walkTics` (`neo/d3xp/GameVerify.cpp:884`), sets the player's origin directly (`:615` `player->SetOrigin( w.start + w.dir * ( float )step );`): it makes no movement queries and cannot catch on a seam. A walk through the game's own movement needs input fed into the game (proposed: a console command that queues movement commands for the player for N tics, in `GameVerify.cpp` beside `walkTics`), since the game's window on this PC cannot be relied on to take focus for typed keys. Until it exists, the seam census of today's behaviour and the price of the clip-model alternative are **not measurable**; `WP-SL4` 2.7 then rests on its source argument and on Gate SL4-C's trace sweep, which needs no walk.
2. **S0-6 and S0-8 read the per-frame table, not `com_speeds` (A-30).** `com_speeds` prints whole milliseconds a frame (`framework/Common_frame.cpp:1680-1687`): too coarse for a price per copy. `r_showPrimitives` prints views, draws and triangles, not vertex counts, so "vertex counts times 32" cannot be done; `listMap` holds no clip time. The instrument that exists and that the kits use is the per-frame table `com_mapRowsLog` (`Common_frame.cpp:205`), whose columns (`:302`) include `usRF`, `usRB`, `usFrameBusy`, `draws`, `tris`, `staticVtxKB`, `frameKB`, `clipUs`, `cmModels`.
3. **S0-7 (a) needs settings (A-31).** `cm_testCollision` times its traces in whole milliseconds a batch (`neo/cm/CollisionModel_debug.cpp:496`): `cm_testTimes` of 100,000 or more; `cm_testOrigin` to fix the start. It traces the world model only, so only the copies form of a town map gives the cost `WP-SL4` keeps.

## 3. CVars and commands

None new. Used: `com_speeds`, `r_showPrimitives`, `r_useParallelAddModels`, `g_clipProfile`, `cm_testCollision`,
`cm_testModel`, `listMap`, `setviewpos`, `getviewpos`, `noclip`, `g_stopTime`, `in_mouse`.

## 4. Verification gates and rollback

- **Gate SL0-A:** S0-2 .. S0-4 maps compile with today's rbdmap (copies, shared, caulk forms) with the same leak verdict
  and `portal summary` within each family; the scripts' CSV and the compile logs are kept in `instancing/town2/`.
- **Gate SL0-B:** S0-6 .. S0-8 each run twice in both orders on one day; a number is reported with its spread; a
  difference smaller than the spread is reported as "no difference".
- **Gate SL0-C:** the census script on the town maps reproduces the known counts (400 copies of 27 brushes; lockable).
- **Rollback:** nothing to roll back; scripts and results only.

## 5. Owner decisions

1. **Which real maps make the census (S0-5):** the user names them (outdoor maps are the user's measure of this phase,
   per the user's notes; the om32k test maps hold no prefabs as far as this session found). Recommendation: the two or
   three maps the user expects to build with prefabs, plus one stock id map as a control.
2. **Whether S0-6 also runs under Vulkan** (both APIs are built): recommendation: DX12 first, Vulkan once for the 400
   pose set.

## 6. Not verified

- Line numbers are join-91m's; re-verify on the plan's target branch.
- Not read: `compile.py`, `bake_check.py` (used by `town.py`), `eng.py`, `waitfor.py`, what `listMap`'s MAP rows contain
  beyond the `MAP bytes` line (`SysCmds.cpp`, read in part), `setviewpos`/`getviewpos`, the load-phase reporting.
- The census search found no prefab maps on this PC within its time limit; the claudespace tree is large and on a USB
  drive, so absence is not proven.
- All expected outcomes stated in 2.2 are expectations, not results.
