# Answer cm: the collision system, read and tested (phase 7, 2026-12-17)

Tree `D:\NecroGame\claudespace\rbdoom-u7-cm` (copy of main at 10:40). All line numbers below are of
`D:\NecroGame\claudespace\rbdoom-u7-ref` unless marked "my tree"; each was looked up in this session. Fix candidates are
`phase7\cm\fix-N.diff` against rbdoom-u7-ref, one change each, written by `phase7\cm\mkfixes.py`. Status: DONE as far as
listed; section 7 says what was not reached.

## 0. Base check

- `cm-01.exe` (unchanged tree), alphalabs4: `clipTraceTest 10000 1` 0xbbee187f, second run equal; `clipSectorTest 10000 1`
  set 0x48128b22, order 0x6917c14c, 0 missed, 0 wrong, pack parity 0 diffs. Equal to COMMON.md.
- With every experiment switch of mine off the later exes give the same: `cm-10` run `cv` 0xbbee187f; `cm-12` run `dg`
  section "base" 0xbbee187f.

## 1. Findings, ranked

### F1 (Q7). A text .cm does not carry the node lists: a session that parses it numbers the polygons and orders each node's list otherwise than the session that built the model

- **Place.** `cm/CollisionModel_files.cpp:850` (`ParsePolygons`) files every polygon it reads into the tree with
  `R_FilterPolygonIntoTree`, which links through `AddPolygonToNode` (`CollisionModel_load.cpp:826`): `pref->next =
  node->polygons; node->polygons = pref`, so every node lists its polygons in the reverse of file order. The writer
  (`WritePolygons`, `CollisionModel_files.cpp:125`) stores no lists, only the polygons in the order it walks them.
  `NumberPolygons_r` (`CollisionModel_load.cpp:4011`, called at `:4099` for a built model and
  `CollisionModel_files.cpp:1048` for a parsed one) numbers the polygons by walking those lists. A polygon's number is the
  `modelFeature` of a `CONTACT_TRMVERTEX` (`CollisionModel_translate.cpp:419`, `:479`, `CollisionModel_rotate.cpp:1092`).
- **Stock / fork.** The reversed lists are stock; the numbering by walk is the fork's (OQ-B4, which replaced the
  truncated pointer).
- **Proof.** The director's map rebuilt with my exe (`mkst.py`, the text of `t_cm.py`'s `boxmap`; compiled, pillar set
  nonsolid, compiled `.cm` removed so the game builds): `st-s1`, the rebuild session, gives 0x6eec8ecc (the director's
  `-2`); `st-s2`, which parses the file `st-s1` wrote, 0x42741544 (the director's `-3`); `st-s3`, which reads the `.cmb`
  that `st-s2` wrote, 0x42741544. In the rebuild session, `cm_propertyTest 1 1 swap ...` gives the built model, in place,
  what its own text form has:
  - ids only: 0x4149d285;
  - ids and node lists: 0x42741544, the parsed sessions' digest to the bit;
  - and then every value (planes and bounds rounded by the text, edge normals, materials, brushes, model fields, 412
    values): 0x42741544 still. The values change nothing.
  - Case by case (`g_selftestTraceCases 1`, `cmpcases.py`, `run-cm-st-s1d.log` against `run-cm-st-s2d.log`): of 2,000
    cases, 0 differ in result, fraction or end. 362 hits differ only in the polygon id. 3 hits (1 box, 2 Rotation) report
    another feature at the same fraction and end: ties, which the list order breaks (an edge named through its other
    polygon, -35 for 35; a world vertex on the box face for a box vertex on the wall; at fraction 0 the ceiling for the
    floor).
  - The text test (`cm_propertyTest ... text`) counts 576 polygons in 34 models whose id differs through text; model 0's
    polygon of id 0 is the ceiling in the built model and the floor in the parsed one. Each text round trip reverses the
    lists again (`st-s2`: the parsed model's own text form has the ceiling as id 0 again).
- **Is either result wrong?** No. Same fractions, same ends, same entities; the contacts differ in the polygon's number
  and, at three ties, in which of two touching features is named. Both are right.
- **Why Rotation "on a probe" moves 12 to 36.** It is the test's count, not a trace. `ClipTest_OnProbe`
  (`d3xp/physics/Clip.cpp:3635`) also takes a world contact as a probe hit when its material is the render probes'
  material (the map's first opaque surface: lfwall2, which every wall of this map wears), its type
  `CONTACT_TRMVERTEX`, model feature 0 and trace model feature 0. Feature 0 is the polygon of id 0: the ceiling in the
  built model, the floor in the parsed one, and rotations of points (trace model vertex 0) end on the floor often. In the
  dump: on a probe by id, Rotation 12 in both sessions; by that guess, Rotation 0 in the built session and 24 in the
  parsed one. Swapping ids moves the count to 35, the lists to 36.
- **What it can break.** (a) Any digest, replay or comparison across sessions that got the map's collision in different
  ways: built in the session, or loaded from rbdmap's binary `.cm` (built lists and ids, `st-c1`: 566 ids differ from the
  text form), against parsed from text and the `.cmb` cache made from that. (b) A `modelFeature` kept in a saved game
  (`SaveGame.cpp` `WriteContactInfo`, `Event.cpp` trace arguments) names another polygon when the save is loaded in a
  session that numbered them otherwise; its only reader is debug drawing (`idClip::GetModelContactFeature`). (c) Ties:
  at a corner, which surface's normal a trace reports differs between such sessions; a lock-step or replay across machines
  where one rebuilt the map and one parsed the file would diverge there.
- **The director's candidate (free the built models after a successful write and load the written file).** Sound for the
  question asked: the swap proves that the text form's ids and node lists reproduce the later sessions bit for bit and the
  values do not matter, so a rebuild session that parses its own file is a later session. Conditions: parse only when the
  write succeeded (`written`, `CollisionModel_load.cpp:6288`), else keep the built models as now; the `.cmb` made later
  already matches (`st-s3`). What it leaves: a map compiled by rbdmap is loaded from its binary with the built lists and
  ids, so the compiled map and the same map rebuilt by the game still differ (ids, ties). To make every form agree, rbdmap
  would write its binary from the parse of its own text form too; or the text format would carry each node's list (a
  format change). Numbering parsed polygons in file order (which is the writer's walk, so the built ids) would fix the ids
  everywhere but not the ties. Not done by me: the director has the candidate in main.
- **How to check.** `st-s1`/`st-s2` as above; `cm_st1.cfg` (rebuild with swaps), `cm_st2.cfg`, `cm_st1d.cfg`/`cm_st2d.cfg`
  (per-case dumps), `cmpcases.py`. **Confirmed.**

### F2 (Q6). After a load, the combat model of an actor that was never presented is linked with no model; idClip then traces the world model at the actor's place

- **Place.** The restores link the combat model before the entity has a render entity: `idAFEntity_Base::Restore`
  (`d3xp/AFEntity.cpp:638`), `idAFEntity_Gibbable::Restore` (`:1145-1149`) and `idAI::Restore` (`d3xp/ai/AI.cpp:764-765`)
  call `SetCombatModel` and `LinkCombat`; `LinkCombat` (`AFEntity.cpp:972`, `:551`, `:1741`, `Actor.cpp:1816`) links
  with `modelDefHandle`, which is -1 for an entity that saved none (`Entity.cpp`, restore re-adds a render entity only for
  a saved handle). `idRestoreGame::RestoreObjects` presents the entities only afterwards
  (`d3xp/gamesys/SaveGame.cpp:1524`), without linking again. A clip model made from render handle -1 has contents
  `CONTENTS_RENDERMODEL` (`Clip.cpp:632`), no render model, no trace model, no collision model; `idClipModel::Handle`
  (`Clip.cpp:798-816`) warns and returns 0, the world's handle, and idClip traces the world model at the clip model's
  origin and axis.
- **Stock.** Reachable whenever a save holds an actor that never thought: stock dormancy keeps a never-woken monster out
  of the player's PVS asleep from its first frame (`DormantAreaTest`), and the fork's distance tier does the same.
- **Proof.**
  - The 39 byte differences of `testSaveRoundTrip` on alphalabs4 are 13 combat models x (origin, bounds, absBounds).
    With `g_selftestClipTrace 1` (`run-cm-rt2.log`): monster_zsec_pistol_1's combat model is unlinked in save 1; load 1
    links it with bounds 0 at z -288.0; save 2 holds that; load 2 finds the render entity that load 1's Present made and
    links it from it (bounds (-48.9 -72.9 -41.8)-(48.6 72.5 109.1), z -287.75); save 3 holds that.
  - `clipModellessTest` (`run-cm-q6b.log`): before a save 16 combat models are linked, none without a model; after a real
    save and load, 34 are linked and 13 name no model. 832 shots from them call `Handle` 984 times (the warning). In
    alphalabs4 no shot stopped on the displaced world (none of its polygons lies along those shots near the world's
    origin).
  - What such a shot does where the world does lie along it: `clipModellessTest place X Y Z` links the same kind of clip
    model in the director's room (`run-cm-place.log`): at (200 0 1), 15 of 64 shots stop sooner, all 15 at the fraction
    of the world model placed there, e.g. a shot that goes 463 units to the west wall stops after 260 units in mid-air
    on the room's wall as seen from the clip model, reported as a hit on the entity.
- **The smallest sound change** (`fix-9.diff`): (1) every `LinkCombat` unlinks instead of linking when the entity has no
  render entity, which also covers `idActor::Show` before the first Present; (2) `RestoreObjects`, after presenting,
  links the combat models of `idAFEntity_Base` and `idAFAttachment` entities. Touches combat-model linking only.
- **How to check.** `g_testFixCombatLink 1` (the same change as a switch in my tree): `testSaveRoundTrip` PASS, 0 trace
  mismatches, 0 byte differences (was 39); `clipModellessTest` after a real save and load: 34 linked, 0 without a model
  (`run-cm-q6fix.log`). **Confirmed.**

### F3. A model vertex contact is reported where the vertex would be had the trace model stayed at its start; rotations report the trace model polygon's normal unturned

- **Place.** `TranslateVertexThroughTrmPolygon` (`cm/CollisionModel_translate.cpp:522-531`): `c.point = v->p +
  fraction * ( endp - v->p )` and `c.dist = -trmpoly->plane.Dist()`. The model vertex does not move; the trace moved the
  vertex by `-dir` instead of moving the trace model, so point and plane are off by the distance travelled.
  `RotateVertexThroughTrmPolygon` (`CollisionModel_rotate.cpp:1164-1171`): `c.normal = -trmpoly->plane.Normal()`, the
  polygon as it was at the step's start, not as turned at the contact.
- **Stock**, not in the skill's table (new).
- **Proof.** New box property (contact by type; `run-cm-cv3.log`, seed 1, 4,000 cases): 175 of 1,492 translation hits
  report a model vertex contact off the model, each by exactly the distance the box travelled (case 16: 96.3112 off,
  moved 96.3112); 1 rotation's model vertex contact normal is more than 1 degree off. With the change as a switch
  (`cm_testFixModelVertexContact 1`): 0 and 0. clipTraceTest 10000 1: 532 hits change only in contact point and plane
  (translations), 22 Rotation and 46 Motion hits in contact normal and plane; no fraction or end moves (digest
  0x697e9f14).
- **What it costs.** The contact point is the lever arm and the place of the impulse in `idPhysics_RigidBody`
  (`CollisionImpulse`, `r = collision.c.point - ...`) and `idPhysics_AF` (`:6104-6126`), the place of a projectile's
  decal and impulse (`Projectile.cpp` `ProjectDecal`, `ApplyImpulse`) and the pusher's rotation point (`Push.cpp`); off by
  the step's travel whenever an obstacle's vertex meets a face of the moving body (a crate edge-on into another crate's
  corner, a box projectile into a corner). Contacts (`Contacts`, depth 0.25, 2.0 for AFs) are off by up to the depth.
- **The smallest sound change** (`fix-7.diff`): translation: point `v->p`, plane through it; rotation: the normal turned
  back by the contact angle (`CM_RotatePoint( normal, vec3_origin, tw->axis, -tanHalfAngle )`), plane through `v->p`.
- **How to check.** `cm_propertyTest 4000 1 boxes` with and without `cm_testFixModelVertexContact 1`. **Confirmed.**

### F4. PointContents tests only the leaf's brushes; a brush linked on an inner node is not seen

- **Place.** `cm/CollisionModel_contents.cpp:473`; brushes that straddle every split below a node are linked on that node
  (`R_FilterBrushIntoTree`, `CollisionModel_load.cpp`). Used by every `Contents`/position test without a trace model.
- **Stock.** **Proof.** alphalabs4: 2,547 of 6,160 brushes sit on inner nodes; at a point inside each, 1,468 read 0; of
  4,000 random points 423 lie in a brush and 210 are missed. `cm_testFixPointContents 1`: 0 and 0. The existing
  `cm_selfTest` contents check cannot see it (it compares only where the oracle agrees). clipTraceTest moves no digest.
- **Change** `fix-1.diff` (walk from the leaf up through `node->parent`). **Check** `cm_propertyTest ... contents`.
  **Confirmed.**

### F5. Plücker lines are taken from the model's origin: far from it the sidedness and edge-edge times lose their sign

- **Place.** Every `FromLine`/`FromRay` of the translation (`CollisionModel_translate.cpp`, seven places: model edges,
  their expel copies, model vertex rays, trace model vertex rays and edges) uses model-space coordinates. The permuted
  inner product cancels terms as large as the square of the lines' distance from that origin.
- **Stock** (new). **Proof.** The far boxes (the box's own geometry at an offset in its model, `far`): translations that
  pass more than 0.002 into the box: 0 at (4096 -2048 1024), 56 at (32768 -16384 8192), 186 at (120000 -100000 30000) of
  about 1,500 hits; one point passes through a 3-unit box whole. alphalabs4's world, seed 7, 20,000 cases: the "split"
  property fails 10 times and "steps" 2 (stops on one edge pair 0.07 to 0.17 apart, 3,700 to 4,400 units out). With the
  lines taken from the trace's start (`cm_testPlueckerLocal 1`): 0, 0, 0 penetrations; split 0, steps 1.
- **But that change is not sound for every input**: in clipTraceTest's "long" traces (8,192 to 262,144 units, aimed
  through probes near their own origin) 9 of 1,000 hits flip between hit and miss, because the probe's edges are then far
  from the trace's start. So the lines want an origin near the features being compared: for each model edge, its own
  midpoint, with the moving feature's line moved to it (consistent between the polygons that share the edge). Designed,
  not written or tested. `exp-8-pluecker-from-trace-start.diff` is the measured experiment, named so as not to be merged.
- Short traces move by rounding only with the experiment (box ends: median 3e-5, largest 0.009 units).
- **Confirmed** as the cause of the far penetrations and of the world's split/steps failures; **the fix is not settled.**

### F6. Rotations whose axis passes through a convex trace model skip polygons, edges and vertices behind a plane: unsound

- **Place.** `CollisionModel_rotate.cpp:529` (edge), `:1040` (trace model vertex), `:1112` (model vertex), `:1221`
  (polygon, centre behind). A point behind a plane whose circle's centre is behind it too can cross to the front and
  back within less than 180 degrees. **Stock.**
- **Proof.** Box case 321 (seed 1): the box's centre 0.06 below a slab's top plane and reaching 18 units above it turns
  8.8 degrees into the slab; world case 903 the same. `cm_testNoRotationCull 1` fixes both.
- **Change** `fix-3.diff` (the four culls removed; cost not measured). **Confirmed.**

### F7. Rotation180 turns the trace model's vertices to startAngle but not its polygons' normals

- **Place.** `CollisionModel_rotate.cpp:1612-1619` turn the vertices, `:1691-1712` turn the planes by the axes only, `:1719`
  fits each plane through a turned vertex. Every step after the first of a rotation of 180 degrees or more tests model
  vertices against wrongly turned faces. **Stock.**
- **Proof.** Box cases 621, 1755 (seed 1): one call of -279.7 or 262.3 degrees stops past the overlap with an edge
  contact; two half calls stop before it. `cm_testFixStartAngle 1` fixes both. **Change** `fix-4.diff`. **Confirmed.**

### F8. A rotating edge pair whose lines first meet off the edges is dropped; their second meeting can be on both

- **Place.** `RotateTrmEdgeThroughPolygon`, `CollisionModel_rotate.cpp:645-649`. **Stock.**
- **Proof.** Box cases 2023, 3019: one call of 130 or 141 degrees misses a contact that eight parts catch.
  `cm_testFixEdgeRoots 1` (now with `std::nextafter`, the form of the diff) fixes both. **Change** `fix-5.diff`.
  **Confirmed.**

### F9. A vertex stopped where it is furthest from a plane is then tested with a line parallel to the plane

- **Place.** `RotatePointThroughEpsilonPlane` (`CollisionModel_rotate.cpp:997-1000` sets `tanHalfAngle = startTan`;
  `:1020-1028` take the direction of motion there, which is parallel to the plane); the callers test whether that line
  "moves between the polygon's edges". **Stock.**
- **Proof.** World case 2600: a point 0.15 in front of a wall turns away and back without leaving the zone and passes
  into the wall in one 30-degree call; 2 to 128 parts stop. `cm_testFixFurthest 1` fixes it. **Change** `fix-6.diff`
  (the line along the plane's normal at that stop). **Confirmed.**

### F10. The lost rotational root (the skill table's)

- **Place.** The cancelling branch of the quadratic in `RotateEdgeThroughEdge` (`:332-345`), `EdgeFurthestFromEdge`
  (`:470-483`), `RotatePointThroughPlane` (`:758-771`), `PointFurthestFromPlane` (`:877-890`): with `c == 0`, `q` is
  exactly 0 and the second root 0/0. **Stock.**
- **Proof.** Root test: all 5 rotations that turn away from a face starting exactly on its epsilon plane end inside the
  box with fraction 1 (expected 0.49 to 0.85). `cm_testFixRoot 1`: PASS; clipTraceTest moves no digest (no case has
  `c == 0`). **Change** `fix-2.diff`. **Confirmed.**

### F11 (known fault, shown). TrmFromModel_r copies a polygon's edges into `edges[16]` unchecked

- `cm_propertyTest 2000 1 trm` (opt-in): two-sided plates of 3 to 32 corners through text and `TrmFromModel` under a
  structured exception handler: 3 to 18 convert; 19 to 32 end in an access fault inside `TrmFromModel` (14 FAIL). 17 and
  18 write past the array into unused trace model fields without a fault (by reading `CollisionModel_load.cpp:6703-6716`
  of my tree), so the test cannot see them. Fixed in main by the director.

### Smaller findings and suspicions

- **S-text-materials.** Through text, model 1 (`powercell1_lo.lwo`) polygons of material `_default` get contents 0x3
  instead of 0x1 (`FindMaterial` of the written name is another material than the one the model was built with). Only a
  model file whose collision is parsed from text sees it. Not settled further.
- **S-text-placement.** One leaf has a polygon fewer through text (a bound rounded across a split plane, so the polygon
  is filed elsewhere). Not settled further.
- **S8** `ConvertMesh` (`CollisionModel_load.cpp` ~3698): a mesh face of more than 64 indices writes past a 64-point
  stack winding; `MapPolygonMesh::Parse` checks neither index counts nor values. The fork's code. By reading; not run.
- **S9** `ConvertBrush` ORs the contents of every side but the last (stock). `clipMapContentsTest` printed "0 brushes" on
  alphalabs4 (the loaded map file holds no brush primitives then); not settled.
- **S10** text `.cm` brush contents by name drop bits without a name; latent. **S11** `CreatePolygon` keeps the users it
  added on shared edges when it refuses a polygon. Both by reading.
- `1 << 32` (translate `:1106`, contents `:303`, `:397`) for a 32-edge trace model: undefined behaviour, harmless on x64
  MSVC (bit 0 unused). Rotation of 360 degrees or more returns the end of a 360-degree turn. `BCM_MAGIC` ORs 'C' and 'M'
  into the same byte (`'M' << 16`), consistently in writer and reader. `TouchTriggers`' list can dangle if a touch
  deletes a later entity synchronously (stock, latent).

## 2. The brief's questions

- **Q1 (the skill table).** One-chord rotation broad phase: fixed in the fork (`CollisionModel_trace.cpp` steps by arc
  length; the chord bound is right). Lost root: present, F10. 64-entry caches: safe to the byte (65 entries; every
  writer, merge and reader caps polygons at 64). Truncated-pointer feature: fixed (ids), but see F1 for what the ids do
  across sessions. `1 << 32`: present, harmless on this compiler. Static trace state: not reached from two threads today
  (Q2).
- **Q2 (off the game thread).** Cleared. The game thread works only between `SignalWork` and `WaitForThread`
  (`framework/common_frame.cpp`); the main thread calls the collision manager outside that window (sound `Render` after
  the wait, console commands, loads). No front-end job reaches it. During a load `UpdateLevelLoadPacifier` calls
  `soundSystem->Render()` from inside `LoadMapChecked` (`CollisionModel_load.cpp` ~6414-6424) and `MapShutdown`: the same
  thread re-entering; memory-safe because `numModels == 0` and the NULL-model checks hold there.
- **Q3 (are results right).** Property tests: contents (F4), root (F10), boxes against a 15-axis separating-axis oracle at
  0.25-degree samples (F6-F8, F3), far boxes (F5), the world (F9, F5), text (F1). With all six trace switches on, seed 7
  and 20,000 cases still fail: box rotations 3183 (-204 degrees, 1.1 degrees into the box; one call and 8 parts stop on a
  model vertex, 32 and 128 parts on an edge pair 2.8 degrees sooner) and 4403 (262 degrees, every part count stops 2.5
  degrees past the first overlap, where only edges cross): an edge-edge miss in rotation, **not settled**. World 2718: a
  point ends inside brush 1544 after entering it through its bottom face, which has no polygon at the crossing (removed by
  the build); the start probably lies outside the playable space: **not settled**. Three rotation edge contacts lie 0.66
  to 0.72 off the model's edge: **not settled**.
- **Q4 (packed sectors under churn).** `g_clipSectorVerify 1` (packed and legacy walks compared on every gather, order
  included): alphalabs4 fight of 72 (76,614 checks), killMonsters (81,414), 16 ragdolls (4,224 + 4,800), gibs after a load
  (53,930), map reload (11,614); game/admin spawn and kill (29,258; 33,670); game/delta1 spawn, kill, save and load
  (24,131; 27,167; 2,030): **0 diffs**. Not covered: the first 120-200 frames after a load on alphalabs4 and admin (the
  census was reset by the load and counted 0 checks there).
- **Q5 (the build half).** F1 (the text form), F11, S8-S11, the text test's other counts (edge normals differ by at most
  4.8e-7, planes by 5e-11, bounds of values under 1e-4 lose digits; none moves a trace, F1's swap). Hash limits,
  `MAX_SUBMODELS` and `CM_MODEL_MAX_NORMAL` not reached.
- **Q6.** F2. **Q7.** F1.

## 3. What each fix candidate moves in clipTraceTest 10000 1 (alphalabs4, `run-cm-dg.log`, `digestmoves.py`, `enddeltas.py`)

| Change | Digest | Cases that change |
|---|---|---|
| none | 0xbbee187f | - |
| fix-1 PointContents | 0xbbee187f | 0 |
| fix-2 root | 0xbbee187f | 0 |
| fix-3 culls | 0xdf254fba | Rotation 2 stop sooner (4.9 units); Motion 21 stop sooner, 2 misses become hits, 32 hits name another feature at the same fraction |
| fix-4 start angle | 0x4b42d7dd | Rotation: 1 sooner, 1 later, 1 miss becomes a hit (6.9 to 27.7 units) |
| fix-5 edge roots | 0x6f5903c2 | Rotation 2 sooner, 1 miss becomes a hit; Motion 1 sooner |
| fix-6 furthest | 0x64afb7f2 | Rotation 1 later, 1 miss becomes a hit; Motion 1 sooner |
| fix-7 model vertex contact | 0x697e9f14 | 532 translation hits: point and plane only; Rotation 22, Motion 46: normal and plane only; no fraction moves |
| exp-8 Pluecker from start | 0x1a81cd3f | ~1,100 ends move by rounding (median 3e-5 units); 9 long traces flip hit/miss (why it is not a fix) |
| all eight switches with exp-8 | 0x1744138b | the sum of the rows above |
| fix-1 to fix-7 and fix-9 together | 0x52f84f20 | built from the diffs themselves (`cm-15`) and equal, bit for bit, to `cm-14` with the switches (`run-cm-eq-clean.log`, `run-cm-eq-exp.log`); clipSectorTest unchanged (0x48128b22 / 0x6917c14c, PASS) |

Every Rotation and Motion change goes the way the property tests predict for its defect (stops sooner where the
defect let the box turn in; later or not at all where a wrongly turned face or a parallel-line test stopped it). Which
of those individual clipTraceTest cases is right is not checked against an oracle (clipTraceTest has none).

## 4. Tests (all `CMD_FL_CHEAT`, change nothing unless called)

| Command | Covers | Result (where) |
|---|---|---|
| `cm_propertyTest [count] [seed] contents` | PointContents vs brushes on inner nodes and brute force | FAIL 1,468 / 210 (F4); PASS with fix |
| `... root` | 5 exact rotations off an epsilon plane, both signs | FAIL 5 (F10); PASS with fix |
| `... boxes` | translation and rotation of a point or box against a box: no pass-in, no false stop, end on fraction, contact by type | seed 1: 6 rotations in, 175 + 1 contacts (F3, F6-F8); 0 with fixes |
| `... far` | the same boxes with their geometry at 4096, 32768, 120000 | 0 / 56 / 186 translations in (F5) |
| `... world` | model 0: ends out of solid, split, step chains | seed 7: split 10, steps 2, 1 point end (F5, Q3) |
| `... text` | every model against its text form, field by field, ids | FAIL by design: lists, ids (F1) |
| `... trm` (opt-in) | TrmFromModel on plates of 3-32 corners | 14 faults (F11) |
| `... swap ids/order/values/...` | the loaded models take their text form's ids, lists or values | F1 |
| `... boxcase N`, `farcase K N`, `worldcase N` | one case replayed, with 1/2/8/32/128 parts and the brushes at the end | used for F6-F9, Q3 |
| `clipModellessTest [trace]`, `place X Y Z` | combat models linked with no model; shots past them | F2 |
| `clipMapContentsTest` | map brushes whose last side adds contents | 0 brushes read (S9) |
| `g_selftestClipTrace 1` | prints each combat/render clip model's save, restore, link | F2 |
| `g_selftestTraceCases 1` | clipTraceTest prints every case of its first pass | F1, section 3 |

Scripts in `phase7\cm`: `mkst.py` (the director's stale map), `mkq7.py` (my Q7 map, not needed in the end),
`cmpcases.py`, `digestmoves.py`, `enddeltas.py`, `mkfixes.py`. Cfgs in `testrig\save-cm\base`: `cm_*.cfg`.

## 5. Files changed in my tree

- `neo/cm/CollisionModel.h`, `CollisionModel_local.h`: the selftest declarations (non-retail), `plOrigin` in
  `cm_traceWork_t` (experiment), `cmPropPtrMap_s` forward.
- `neo/cm/CollisionModel_debug.cpp`: the property tests, text test, swap, replays.
- `neo/cm/CollisionModel_rotate.cpp`, `_translate.cpp`, `_contents.cpp`: experiment switches, default 0 = the code as
  it was: `cm_testFixRoot`, `cm_testNoRotationCull`, `cm_testFixStartAngle`, `cm_testFixEdgeRoots`, `cm_testFixFurthest`,
  `cm_testFixPointContents`, `cm_testFixModelVertexContact`, `cm_testPlueckerLocal`.
- `neo/d3xp/gamesys/SysCmds.cpp`: `cm_propertyTest`, `clipMapContentsTest`, `clipModellessTest`.
- `neo/d3xp/physics/Clip.cpp`: `g_selftestClipTrace`, `g_selftestTraceCases`.
- `neo/d3xp/AFEntity.cpp`, `Actor.cpp`, `gamesys/SaveGame.cpp`: `g_testFixCombatLink` (experiment, default 0).
- Exes `phase7\bin\cm-01` to `cm-15` (cm-03, cm-07 failed builds; cm-15 is the clean fixes, built once with the six files of `phase7\cm\combined` in my tree, which were then put back from `phase7\cm\mytree-backup`, byte for byte).

## 6. Fix candidates (against rbdoom-u7-ref; each alone)

`fix-1.diff` PointContents (F4), `fix-2.diff` root (F10), `fix-3.diff` culls (F6), `fix-4.diff` start angle (F7),
`fix-5.diff` edge roots (F8), `fix-6.diff` furthest (F9), `fix-7.diff` model vertex contact (F3), `fix-9.diff` combat
link (F2). Each was proven by its switch in my tree. All eight apply together to rbdoom-u7-ref (`patch -p1 --binary`,
no rejects; the diffs keep the files' mixed CRLF/LF bytes) and were built together into my tree for one build (`cm-15`,
the experiment files put back afterwards): the same results as the switches, bit for bit: clipTraceTest 10000 1
0x52f84f20, contents and root PASS, boxes digest 0x14d9b412, world digest 0x3f793d04, `testSaveRoundTrip` PASS.
`exp-8-...diff` is not a fix (F5).

## 7. Not reached, not done

- F5's sound fix (per-edge origin) is designed, not written; rotation and position tests keep model-space Plücker lines
  too (the far rotations fail 13 times at 120000 against 6 at the origin).
- Q3's open cases: rotations 3183 and 4403 (edge-edge), world 2718, three rotation edge contacts 0.66-0.72 off the edge.
- Performance of fix-3 (more polygons tested in rotations about the body) not measured. No Debug build was run (S8 not
  exercised). AAS, Physics_*.cpp and Push.cpp callers read only where cited. alphalabs2 not run (not in the rig).
- The director's Q7 candidate was judged, not built by me.
- Working notes from earlier in the session (S1-S15, the run log) are folded into the findings above; logs are
  `phase7\logs\run-cm-*.log`.

---

# Part 2 (second round, asked by the director at 11:55; written as I go, rough first)

## P2.0 State after the stop at 12:32 (checked at 13:58)

- `changed.py cm`: 13 changed files (my test code and switches, as listed in part 1 section 5, plus `CollisionModel_pluecker.h`
  added); the three game files equal `mytree-backup`; no half-written file (every edit of mine is a whole-file script that
  checks each replacement before it writes). `build-27.txt`: cm-27 built, exit 0, 12:30. No run of mine was cut: the last
  one (`run-cm-ovl.log`) finished; `cm_s11.cfg` was written and never run.
- The F5 change in my tree is plain code (double lines), with a compile-time switch back to float (`CM_PLUECKER_FLOAT`,
  section P2.1). So "every switch off" gives 0xbbee187f only on the float build: measured on cm-21 (float) 0xbbee187f, on
  cm-20 (double) 0xc56d042a (`run-cm-f5-float.log`, `run-cm-f5-double.log`). To be checked again on the current tree.

## P2.1 Builds of the second round

| exe | what |
|---|---|
| cm-16 | F5 first form: `cmPluecker` (double) in place of `idPluecker` in the collision code; plOrigin experiment removed |
| cm-17 | failed build (`idList::Sort` does not exist) |
| cm-18 | double, new tests `edges`, `position`, `long` |
| cm-19 | the same, float (`CM_PLUECKER_FLOAT` defined for that build only) |
| cm-20 / cm-21 | double / float, plus the double oracle in clipTraceTest's long-trace dump |
| cm-22 | double, the tests' own-input oracles (the segment as Translation transforms it) and the edge products at a slip |
| cm-23 | double, `cm_testFixTies` (a ray exactly on an edge's line is inside both polygons of the edge) |
| cm-24 | double, `PropExplainPath` (walks a segment: brushes and render areas entered, polygons at each crossing) |
| cm-25 | double, rotation decision prints for replays (`cm_explainRotation`), closest edge pairs at the first overlap |
| cm-26 | double, `cm_testFixEdgeOverlap`; rotation edge contacts judged on the trace model's edge |
| cm-27 | double, rotation counters (`cm_rotCount`) and `cm_testSoundRotationCull` (not run yet) |

## P2.2 F5: the precision fix, what it is and what it showed (rough)

- Form chosen: double Pluecker lines, not a per-edge origin. Each line is defined once, by its float points; every product
  of two floats is exact in double, so a moment is its exact value rounded once, the same in every polygon of a shared
  edge, and the inner product keeps its sign far below the float resolution of the points. No origin is involved, so the
  long-trace failure of exp-8 cannot occur. New header `neo/cm/CollisionModel_pluecker.h` (`cmPluecker`); the types of
  `cm_trmVertex_t::pl`, `cm_trmEdge_t::pl`, `plzaxis`, the two polygon caches and the locals and arguments that hold lines
  or inner products change in `CollisionModel_local.h`, `_translate.cpp`, `_rotate.cpp`, `_contents.cpp`. The same number
  of operations, in double.
- `run-cm-f5-float.log` (cm-21) against `run-cm-f5-double.log` (cm-20), alphalabs4:
  - switches off: clipTraceTest 10000 1 float 0xbbee187f (the stock arithmetic, bit for bit: the float build is idPluecker
    operation for operation), double 0xc56d042a; clipSectorTest unchanged in both (0x48128b22 / 0x6917c14c).
  - far boxes with the other fixes on, translations passing into the box at 0 / 4096 / 32768 / 120000: float 0 / 0 / 56 /
    186, double 0 / 0 / 0 / 0; rotations: float 0 / 0 / 0 / 5, double 0 / 0 / 0 / 0.
  - position tests of boxes far out (new `position`): float 0 / 0 / 10 / 104 wrong, double 0 everywhere.
  - shared edges and corners of boxes (new `edges`), points that pass the target: float 40 / 88 / 78 / 148 and boxes that
    end in the model 0 / 1 / 80 / 183; double 1 / 6 / 3 / 0 points, 0 boxes.
  - world, seeds 7, 11, 13 (20,000 each): split float 10 / 7 / 6, double 0 / 0 / 0; steps float 2 / 2 / 1, double 1 / 0 / 0.
  - long point traces against a double oracle (new `long`): float and double alike 1 missed, 70 passed into the box.
- The double build's remaining point slips at box corners (`run-cm-f5c.log`): each ray passes exactly through at least one
  edge's line (the inner product is exactly 0 in double) at the corner. The side test takes 0 as the outside of one of the
  two polygons of the edge, by the edge's direction; around a corner that can leave the ray outside every polygon. New
  defect F12 (stock: the same rule in float). `cm_testFixTies 1` (0 is inside both polygons of the edge; the side is then
  not cached): 0 slips at all four offsets (`run-cm-f5d.log`).
- The long traces' 71 failures are the float transform of a far start into the model, not the collision code: against
  the segment as Translation computes it in the model (float, `CM_PropSegmentAsTraced`), 70 of the 71 are right to 0.01
  (`run-cm-f5c.log`); one case left to look at.
- The world's "ends in solid" in the edges test (15) were starts outside every render area (in a monster clip brush,
  where faces that look into the void are not made, by design): with the start required in an area, 0 of 608 shots fail
  (`run-cm-open1.log`).

## P2.3 The cases left open in part 1 (rough)

- World 2718: the brush that holds the end is map brush 3207 of the worldspawn (`findbrush.py`): five sides
  `textures/common/nodraw`, which `materials/invisible.mtr` declares `nonsolid`, and a top `sflgratetrans1`. Only solid
  sides make polygons; the brush's contents (the sides' OR) are solid. A point from below enters through the nonsolid
  bottom, as the map says, and stops 0.25 under the floor above, inside the slab (`PropExplainPath`, `run-cm-open1.log`:
  render area 16 continues into the slab). Not a trace fault, and the build is right to make no polygon for a nonsolid
  side: the property's assumption "a brush with solid contents is closed" fails for such a brush. To do: the property
  counts an end reached through a face without a polygon apart, as it does one-sided surfaces.
- Three rotation edge contacts 0.66-0.72 off the model's edge: a rotation's edge contact point is on the trace model's
  edge where it stopped (`CollisionBetweenEdgeBounds`, "collision point on the edge at-bt"), not on the model's. Judged on
  the trace model's edge (cm-26), 0 are off. The test's limit.
- Box rotations 3183 and 4403 (seed 7): one cause, read from the decision prints (`run-cm-open1.log`). The rotational
  edge-edge test checks the edges for overlap only where the trace model edge's line meets the expanded edge's line
  (3183: at -63.23 degrees, off the edges) or, when the lines start within each other's zone, at the step's start (4403:
  "between the edge and its expel copy", off the edges). An edge that slides into overlap later while the lines stay
  within the zone is never tested again: 3183 turns 1.1 degrees and 4403 2.5 degrees into the box. `cm_testFixEdgeOverlap
  1` (where those tests fail, the lines' own meetings are tested and the first on both edges stops the turn):
  seed 7 20,000 cases 0 (was 2), seed 1 0 at all offsets (`run-cm-ovl.log`).
- Seed 11 (20,000 cases, every switch on, with or without the overlap fix): 4 rotations stop where turning on never comes
  near the box (87, 8629, 12111, 13851), two of them at fraction 0. Not yet known whether stock: `cm_s11.cfg` written.
- Far rotations: the same cause as F5 (double: 0 at every offset, float 5 at 120000).
- Checked at 14:05 on the current tree: cm-28 (the same sources built float) with every switch off: clipTraceTest 10000 1
  0xbbee187f, clipSectorTest 0x48128b22 / 0x6917c14c, 0 missed, 0 wrong, pack parity 0 (`run-cm-ref-float28.log`); cm-27
  (double): 0xc56d042a, clipSectorTest the same (`run-cm-ref-double27.log`). The ground holds.

### P2.3a Seed 11 and 13 rotation stops, settled (14:10-14:25, cm-29 to cm-32)

- Seed 11, every switch off (`run-cm-s11.log`): rotations 23 passed into the box, 3 stopped away from it, 12 model vertex
  contacts off; translations 835 model vertex contacts off (F3). With every switch of part 1 on and the overlap switch:
  4 stopped away (87, 8629, 12111, 13851), 0 passed in (`run-cm-zone.log`). 87 is stopped away in stock too.
- 8629 and 12111: a model vertex BEHIND the trace model polygon's plane (d < 0) is taken by `RotatePointThroughEpsilonPlane`
  as inside the polygon's epsilon zone (`d <= CM_PL_RANGE_EPSILON` holds for any negative d) and, turning towards the
  plane, is stopped at once (fraction 0). A point behind the plane is not in the zone; it meets the expanded plane only
  after it has come through the plane itself. Stock hides this with the back-face cull of F6 (the polygon is left out); with
  the cull gone (fix-3) the false stop shows. `cm_testFixBehindPlane 1`: a point behind the polygon's own plane (by more
  than CM_PL_RANGE_EPSILON) is not in the zone; its first meeting with the expanded plane is on its way out, and it is
  stopped only at the next one, coming in: 8629 and 12111 pass, seed 11 2 left (`run-cm-zone.log`). So fix-3 must ship
  with this one.
- 87 and 13851, one cause (`run-cm-bnd.log`, cm-32, the bounds prints): `CollisionBetweenEdgeBounds` decides whether a
  meeting of the turned trace model edge's line with the EXPANDED edge's line is on both edges by crossing the
  UNEXPANDED edge, projected along the way the trace model edge's far end moves. The two lines do not meet (the expanded
  one does), so the crossing found is the meeting carried along that way by (offset along the lines' common normal) /
  (the way's sine to the plane of both lines). Where the way lies nearly in that plane, the carry has no bound:
  - 87 (stock): crossed at 0.57 of the trace model edge and 0.14 of the edge, 37.5 units along the way (sine 0.0093);
    the expanded edge is really met at -0.017 and -0.164, off both edges; the boxes are 11.6 apart at the stop.
  - 13851: crossed 108.5 units along the way (sine 0.0017); really met at 0.82 and -0.87, off the edge; the boxes 39.8
    apart at the stop.
  Fix candidate `cm_testFixEdgeBounds 1`: the bounds test takes the line that was met (the expanded edge where the angle
  is a meeting with it, the edge itself where it is not) and the point where the lines meet or pass closest, found along
  their common normal, on both edges ( 0 <= s, t <= 1 ); the contact point is that point on the trace model edge.
  Both cases pass. Every switch on with it (no EdgeExit): seed 11, 13, 7 at 20,000 cases and seed 1 at the four far
  offsets: 0 failures of any kind (`run-cm-bnd.log`). Seed 1's four far digests are unchanged by it.
- `cm_testFixEdgeExit` (cm-29) was wrong and is withdrawn: it took a copy meeting as "going out" when the edge's own line
  was met first, but lines parallel at the start (boxes with the same axes: 15175) have a spurious meeting at angle 0,
  and the rule then skipped the true entry (15175 turned 7 degrees into the box). 13851, which it seemed to fix, is the
  bounds fault above; the exact bounds test settles it without any exit rule. The prints show going-out meetings exist
  (15175, trace model edge 5 at 88.9 degrees: the line came round through parallel, met the edge and leaves the zone on
  both edges), but with exact bounds such a stop is near the box and was never a failure in 64,000 cases; not pursued.
