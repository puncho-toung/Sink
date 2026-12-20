# WP-AD5 Verification & Build Summary

- **Package:** `WP-AD5` Rev 3 — Settle-Triggered Two-Tier Dynamic Obstacle Overlay, Dynamically Sized Persistent 64u OBB Prop Grid (`R2-B7`), and `E-R77-3` Fix
- **Date:** 2026-12-20
- **Branch:** `aas-dod-ad5` (off `aas-dod-ad4` @ `a66aced2`) in `W:\NecroGame\claudespace\rbdoom-ad0`
- **Build Output:** `W:\NecroGame\claudespace\build-win-ad0` (Release `RBDoom3BFG.exe`, `rbdmap.exe`, `aasrouterbake.exe` — **0 errors, 0 warnings** across all modified files)
- **Baseline Backups:** `W:\sandbox\temp\ad5-gates\RBDoom3BFG_ad4.exe`, `W:\sandbox\temp\ad5-gates\rbdmap_ad4.exe`
- **Save / Wire Impact (`ED4`):** Zero bytes added to `SaveGame` or snapshots; `BUILD_NUMBER == 1436` unchanged.

---

## 1. Acceptance Gates

| Gate | Target / Fixture | Result | Key Metrics | Log |
| :--- | :--- | :--- | :--- | :--- |
| **Gate B1** (Sleep/Wake, Dwell, Teleport, Bound, `brokenModel`, Fracture) | `s2b0d100/cE0N0` (`aiDynObsTest b1`) | **PASS** | 20 crates (2A), 20 barrels (2A), 10 light cans (Tier 1 -> NONE), 1 heavy barricade (2B + valid `aasHandle`), 1 bound crate excluded across master move, 1 `brokenModel` crate preserved across `Killed()`, 1 hidden crate unregistered, 1 `SetOrigin`+`PutToRest` teleport crate zero-ghost at P0 & registered at P1, 1 kicked barrel unregistered >20u, 1 intact `func_fracture` (2B) unregistered on `Killed()` | `W:\sandbox\temp\ad5-gates\gate_b1_b2b_b3.log` |
| **Gate B2-b** (10,000-prop stress `R2-B7` + Arch Pass-Through Guard) | `s2b0d100/cE0N0` (`aiDynObsTest b2_stress`) | **PASS** | 10,000 props registered with dynamic bucket rehash (`2048 -> >= 8192`), 0 dropped props, multi-cell dedup verified across origin/mid/corner, full unregister leaves 0 active props and every bucket head `-1`; solid block rejected as non-arch, hollow arch detected as pass-through, `aas_obstacle 1` overrides pass-through | `W:\sandbox\temp\ad5-gates\gate_b1_b2b_b3.log` |
| **Gate B2-a** (`E-R77-3` Capped, `ai_flowField 1`) | `r77/om64k_strip_d200_capped` (16 imps, 768 solid `suzanne.obj`) | **PASS** | **0/16 stalled** (down from 4/16 baseline), 14/14 cohort reached goal, `pathReq=603520`, `pathFail=0`, `dormViolations=0`, `OBS_VERIFY: PASS (1024 props)`, 0 faults (122.6s) | `W:\sandbox\temp\ad5-gates\r77_run\ad5_cap_ff1\result.json` |
| **Gate B2-a** (`E-R77-3` Capped, `ai_flowField 2`) | `r77/om64k_strip_d200_capped` (all 16 imps forced onto flow field) | **PASS** | **0/16 stalled**, 14/14 cohort reached goal, `flowSteps=137849`, `pathReq=465686`, `pathFail=0`, `dormViolations=0`, `OBS_VERIFY: PASS (1024 props)`, 0 faults (102.7s) | `W:\sandbox\temp\ad5-gates\r77_run\ad5_cap_ff2\result.json` |
| **Gate B2-a** (`E-R77-3` Full 64-Imp, `ai_flowField 1`) | `r77/om64k_strip_d200` (64 imps, 768 solid `suzanne.obj`, 78,017 tics) | **PASS** | **0/64 stalled** (down from 11/64 baseline — **`E-R77-3` lifted**), 37/37 cohort reached goal, `pathReq=2856570`, `pathFail=0`, `dormViolations=0`, `OBS_VERIFY: PASS (1024 props)`, 0 faults (348.6s) | `W:\sandbox\temp\ad5-gates\r77_run\ad5_full_ff1\result.json` |
| **Gate B2-a** (`E-R77-3` Full 64-Imp, `ai_flowField 2`) | `r77/om64k_strip_d200` (all 64 imps forced onto flow field, 78,017 tics) | **PASS** | **0/64 stalled**, 34/34 cohort reached goal, `flowSteps=1466608`, `pathReq=1204094`, `pathFail=0`, `dormViolations=0`, `OBS_VERIFY: PASS (1024 props)`, 0 faults (224.9s) | `W:\sandbox\temp\ad5-gates\r77_run\ad5_full_ff2\result.json` |
| **Gate B3 (`MapRestart` Parity)** | `s2b0d100/cE0N0` (`restart` / `LocalMapRestart` with `time != 0`) | **PASS** | Pre-restart == Post-restart exact `OBS_HASH`: `static2A=64 static2B=0 dyn2A=0 dyn2B=0 frac2B=0 activeProps=64 backlog=0 build=1436 hash=0xd5c5da3d02ca634e`, `OBS_VERIFY: PASS` | `W:\sandbox\temp\ad5-gates\gate_b1_b2b_b3.log` |
| **Gate B3 (Full Steady-State Save/Load Parity `ED4`)** | `s2b0d100/cE0N0` (`aiDynObsTest b3_seed` + `saveGame`/`loadGame`) | **PASS** | Pre-save == Post-load exact `OBS_HASH`: `static2A=64 static2B=0 dyn2A=2 dyn2B=1 frac2B=1 activeProps=68 backlog=0 build=1436 hash=0x7a5c1a9229facdbc`, `OBS_VERIFY: PASS (errors=0 activeTracks=68)` | `W:\sandbox\temp\ad5-gates\gate_b1_b2b_b3.log` |
| **WP-AD4 Regression (`a1`, `a3`, `a4`)** | `openmap/om8k_split_hull` (`aas_router 1` + `.nlw4`) | **PASS** | `a1: PASS (0 leaks)`, `a3: PASS (rebuilds=0 wallFlush=0)`, `a4: PASS (S=4 G=175 S2=10 baseHops=23 detourHops=19 capPair=4->175 detours=3/0/1 routerActive=1)` | `W:\sandbox\temp\ad5-gates\gate_ad4_a4.log` |
| **Post-Flip Default Smoke** | `s2b0d100/cE0N0` (0 AD5 CVar overrides) | **PASS** | `OBS_HASH: static2A=64 activeProps=64 backlog=0 build=1436`, `GATE_B2_STRESS: PASS`, `GATE_B1: PASS`, `OBS_VERIFY: PASS`, `aasObstacleTest a1/a3: PASS` | `W:\sandbox\temp\ad5-gates\smoke_default.log` |
| **Post-Flip Legacy Fallback Smoke** | `s2b0d100/cE0N0` (all 4 gated CVars set `0`) | **PASS** | `OBS_HASH: activeProps=0 backlog=0 build=1436`, `OBS_VERIFY: PASS (errors=0 activeTracks=0)`, `aasObstacleTest a1/a3: PASS`, 0 faults/crashes | `W:\sandbox\temp\ad5-gates\smoke_fallback.log` |

---

## 2. Multi-Agent Build, Review & Resolution Record

- **Builders:** Two parallel `Gemini Neon (High)` builders on strictly disjoint file sets (each used 1 of 2 permitted read-only `Claude Opus` consultations).
  - **Patrol & Cutscene Script Audit:** Audited all `base/script/*.script`; only `ai_monster_base.script:1350` (`check_blocked`, combat-only callers) and `ai_monster_hunter_berserk.script:1468,1502` read `AI_BLOCKED`; `path_corner`, `character::checkBlocked`, `char_sentry`, and `ai_alphalabs2_scientist1` never read `AI_BLOCKED`; cutscenes guarded by `!gameLocal.inCinematic` + `isMoving`. Safe to default `ai_blockedFailSafeNoEnemy` to `1`.
- **Adversarial Reviews (Parallel):**
  - **Gemini Carbon High:** `0 Blockers, 3 Majors, 4 Minors`.
  - **Claude Fable 5.2 Max (`ultrathink`, readonly):** `0 Blockers` (dark landing), `8 Majors, 26 Minors`.
- **Key Review & Gate-Testing Fixes Applied:**
  1. `IsArchPassThrough` (`Game_local_world.cpp`): checks `!cm->IsTraceModel() && !cm->IsRenderModel()` before calling `cm->Handle()` (`meshHandle > 0`), sweeps only immutable world-0 + prop's own CM via `collisionModelManager->Translation` sized from smallest loaded AAS bounding box (`aas48` 48×82) with floor trace + 3 lateral lanes (immune to 2-leaf doors/crates/actors), with bounded 16-hit multi-door disable loop for unlinked probe fallback.
  2. `RebuildObstacleOverlay( bool immediateMapRest )` (`Game_local.cpp`, `Game_local_world.cpp`): passes `true` on `InitFromNewMap`/`LocalMapRestart` (`time != 0`) and `false` on `InitFromSaveGame`/CVar sync; releases only `obsTrack[]`'s own `aasHandle`s; uses `ent->GetTimeGroup()`.
  3. `Physics_Static.cpp`: added `idStaticEntity` hooks on `SetOrigin`, `SetAxis`, `Translate`, `Rotate`, and `SetMaster` + `(dirty & OBS_DIRTY_WAKE) == 0` check for pure rotations.
  4. `AI_crowd.cpp` (`PropRepulsion`): box-surface gap `dist - (|nx|*hx + |ny|*hy)`, `propMargin = Max(FLOW_WALL_MARGIN, 16.0f)`, `gatherReach = 1.42*r + propMargin`, deterministic `entityNumber` sort, separate `pushNormal`/`pushTangent` clamping (`<= 1.0f` each) + `8.0f` centerline deadband eliminating prop-pocket oscillation on `ai_flowField 2`.
  5. `AI_navigation.cpp` (`GetMovePos` + `BlockedFailSafe`): `!forceDetour` gate in `GetMovePos` so stalled followers get full string-pulled `PathToGoal` + `CheckObstacleAvoidance` for `Max(blockedMoveTime * 3, 2000)` ms; `blockedRadius <= 0.0f` guard.
  6. `AI_pathing.cpp`: static props appended after actors, capped at 24 nearest by 2D surface distance, thin planar prop padding (`< 0.5f`).
  7. `Game_local_world.cpp`: pure read-only `const IsStaticPropAvoidable`, `AI_PROP_AUTO_MAX_SPAN = 512.0f` cap, `< 4u` settled Tier-2A OBB refresh for B3 parity, yaw-invariant OBB extents for 40u/72u thresholds, finite-coord guard, `maxRadius` recompute on unregister, mass CVar sync, `ai_dynObsBudgetPerTic` clamped `1..64`, `compile_time_assert` on `aiDynObstacleTrack_t` (64 B), `aiPropObstacle_t` (72 B), and `aiPropCellNode_t` (24 B).
  8. **OD-7 TrenchBroom FGDs:** Staged `exportFGD` verified **0 new `schema-drift.txt` entries**; cleanly merged all 8 engine-generated `aas_obstacle` + `ai_obstacle_tier` blocks (`+48` lines each, CRLF-normalized, all `model({ "path": ... })` previews preserved) into `base/_tb/fgd/DOOM-3-{all,slim,all-and-models,slim-and-models}.fgd`.

---

## 3. WP-AD5 CVars (`neo/d3xp/gamesys/SysCvar.cpp`)

| CVar | Default | Range | Purpose |
| :--- | :--- | :--- | :--- |
| `ai_dynObstacles` | `"1"` (flipped `0 -> 1`) | bool | Master enable for settle-triggered two-tier dynamic obstacle overlay |
| `ai_dynObsSettleMs` | `"250"` | `0..5000` | Millisecond rest dwell before settled dynamic prop registers |
| `ai_dynObsBudgetPerTic` | `"8"` | `1..64` | Max Tier-2B AAS obstacle updates processed per tic |
| `ai_lightPropMass` | `"40.0"` | `0..10000` | Max mass for pushable small moveables classified as Tier 1 |
| `ai_heavyPropMass` | `"200.0"` | `0..100000` | Min mass for moveables promoted to Tier 2B AAS obstacles |
| `ai_lightPropWalkthrough` | `"1"` (flipped `0 -> 1`) | bool | Skip Tier 1 light props in `GetObstacles` |
| `ai_avoidStaticProps` | `"1"` (flipped `0 -> 1`) | bool | Register solid static mesh props in 64u OBB prop grid & `GetObstacles` |
| `ai_blockedFailSafeNoEnemy` | `"1"` (flipped `0 -> 1`) | bool | Keep `BlockedFailSafe` active during non-enemy moves & escalate stalled flow followers to OBB detour |

---

## 4. `git diff --stat` (`aas-dod-ad5`, uncommitted)

```text
 base/_tb/fgd/DOOM-3-all-and-models.fgd  |   48 +
 base/_tb/fgd/DOOM-3-all.fgd             |   48 +
 base/_tb/fgd/DOOM-3-slim-and-models.fgd |   48 +
 base/_tb/fgd/DOOM-3-slim.fgd            |   48 +
 base/def/func.def                       |    4 +
 base/def/moveable.def                   |    2 +
 neo/d3xp/BrittleFracture.cpp            |   13 +
 neo/d3xp/Entity.h                       |    4 +-
 neo/d3xp/Game_local.cpp                 |    6 +
 neo/d3xp/Game_local.h                   |  123 ++
 neo/d3xp/Game_local_frame.cpp           |    6 +
 neo/d3xp/Game_local_world.cpp           | 3136 +++++++++++++++++++++++++++++++
 neo/d3xp/Misc.cpp                       |   21 +
 neo/d3xp/Misc.h                         |    1 +
 neo/d3xp/Moveable.cpp                   |    7 +
 neo/d3xp/Moveable.h                     |    4 +-
 neo/d3xp/ai/AI.cpp                      |    1 +
 neo/d3xp/ai/AI.h                        |    2 +
 neo/d3xp/ai/AI_crowd.cpp                |  192 ++
 neo/d3xp/ai/AI_locomotion.cpp           |   25 +-
 neo/d3xp/ai/AI_navigation.cpp           |   25 +-
 neo/d3xp/ai/AI_pathing.cpp              |  124 +-
 neo/d3xp/gamesys/SysCmds.cpp            |    2 +
 neo/d3xp/gamesys/SysCvar.cpp            |    9 +
 neo/d3xp/gamesys/SysCvar.h              |    9 +
 neo/d3xp/physics/Physics_RigidBody.cpp  |   29 +
 neo/d3xp/physics/Physics_Static.cpp     |   37 +
 27 files changed, 3959 insertions(+), 15 deletions(-)
```
