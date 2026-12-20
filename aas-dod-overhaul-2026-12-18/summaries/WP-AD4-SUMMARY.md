# WP-AD4 Verification & Gate A1–A4 Telemetry Ledger

- **Worktree:** `W:\NecroGame\claudespace\rbdoom-ad0` (branch `aas-dod-ad4` off `6ee3687f` / `aas-dod-ad3`, cleanly modified/uncommitted, 19 modified files, 0 untracked)
- **Build dir:** `W:\NecroGame\claudespace\build-win-ad0` (Release x64, `RBDoom3BFG`, `rbdmap`, `aasrouterbake`, `BUILD_EXIT_CODE=0`, 0 warnings in modified files)
- **Backup executables:** `W:\sandbox\temp\ad4-gates\RBDoom3BFG_ad3.exe`, `W:\sandbox\temp\ad4-gates\rbdmap_ad3.exe`
- **Raw logs:** `W:\sandbox\temp\ad4-gates\run_verify\base\`
- **Default CVar state:** `aas_obstacleFix` = `"1"` (latched per map load via `AAS_LatchObstacleFix()`), `aas_strictSettings` = `"0"` (`OD-1`), `aas_routerDetourExpansions` = `"512"`, `ai_flowFieldOriginFree` = `"1"` (`M5`)

---

## 1. Implementation Scope (19 Modified Files)

- **Builder A (10 files — Core AAS, Settings Hash, Consult-10 Router, & Gate Harness):** `neo/aas/AASFile.h`, `AASFile.cpp`, `neo/libs/aasrouter/rt_base.h`, `rt_goaltable.h`, `neo/d3xp/ai/AAS_router.h`, `AAS_router.cpp`, `AAS.h`, `AAS_local.h`, `AAS.cpp`, `AAS_routing.cpp`
  - `idAASSettings::ComputeHash32()` (FNV-1a 32-bit over runtime/hull settings, excluding compile-time CLI flags `writeBrushMap`/`playerFlood`) + `aas_strictSettings` (`OD-1`, validated on both fresh and `Keep` reloads).
  - Consult-10 `idAASRouter` + `nl::GoalTable` blocking-only overlay: `EDGE_USE_STOCK = nl::NONE - 1` (`0xFFFFFFFEu`), 3-state `Ask3`, backwards `Fill` propagation of `EDGE_USE_STOCK`, `p->table->Clear()` on every block/unblock, standalone `LocalDetour` A\* on dedicated per-profile scratch buffers (never touching `areaUpdate[]`/`portalUpdate[]`, Invariant 10) honoring `g.enabled`/`closedArea`/`gate->shut`/`dynBlockedArea`/`dynBlockedEdge`, Rule 5 door-layer stock fallback without `SwitchOff()`, optional `SetDetourHook` slot for `WP-AD6` (zero cycle), and `ClearAllDynamicReachBlocks()`.
  - Immutable flat reach arrays + `uint16 reachDisableCount[]` + `uint64 disabledReachBits[]` + geometric-growth `aasObstacleSlot_t` (`MAX_AAS_OBSTACLE_SLOTS = 65535`), fixed polarity & line-746 skip, 2-stage endpoint AABB pre-filter before `LineIntersection`, `O(k)` symmetric removal over recorded `blockedReachIds[]`.
  - Per-owner deduplicated area sets (`(entityNumber + spawnId, channel)` with zero-flicker increment-new-before-decrement-old replace rule), `E-P2b-5` per-AAS `AREACONTENTS_OBSTACLE | AREACONTENTS_CLUSTERPORTAL` retry, nestable `BeginAreaStateBatch`/`EndAreaStateBatch`, dual-stamped revisions (`clusterRev[]`, `portalRev`, monotonic `portalGraphRev`, monotonic `areaStateRev`, `routerRev`, monotonic `globalEpoch` with wraparound reset), scoped `RemoveRoutingCacheUsingArea`, `GetPortalRoutingCache` in-place dual-stamp validation, `E-OMW-29` `ResetForKeepReload()` before `SetupRouter()`, and `#if !defined(ID_RETAIL)` `aasObstacleTest` harness.
- **Builder B (9 files — Game Allocator, Doors/Movers/Misc Owners & Destructors, Flow/Wall Pathing, Vis & SysCmds):** `neo/d3xp/ai/AAS_pathing.cpp`, `AAS_vis.cpp`, `neo/d3xp/Game_local.h`, `Game_local_world.cpp`, `Game_local.cpp`, `neo/d3xp/Mover_binary.cpp`, `neo/d3xp/Misc.h`, `Misc.cpp`, `neo/d3xp/gamesys/SysCmds.cpp`
  - Centralized generational obstacle allocator (`15-bit gen | 16-bit slot`, `MAX_AAS_OBSTACLE_SLOTS = 65535`, multi-AAS `!file`-safe, stale/double-remove safe, anti-aliasing retire on `RemoveAllAASObstacles`, `MapClear` teardown).
  - Non-copyable RAII `scopedAASBatch_t` wrapped around all door/portal/record batches (`Mover_binary.cpp`), separate `AAS_OWNER_LOCK` vs `AAS_OWNER_PLAYERONLY` (`OD-6`, including `start_open` + `ApplyRecordState`/`Restore`/`Show`), virtual destructor teardown in `~idMover_Binary()`, `~idDoor()`, `~idFuncAASPortal()`, `~idFuncAASObstacle()`, and throttled `E-OMW-18` `developer` warnings in `Misc.cpp` (zero savegame changes, `ED4`).
  - Static wall-quad `~TFL_INVALID` masking across `EdgeEndsAtEdge0Reach`/`EdgeSharedWithWalkArea`/`BuildAreaWalls`/`GetWallEdges`/`GetWallQuads`, monotonic `globalEpoch` + `portalRev` + `goalClusterRev` + `routerRev` flow-field validation, and `M5` `ai_flowFieldOriginFree 1` (`AreaCenter`).

---

## 2. Adversarial Code Reviews & Fixes Applied

- **Gemini Carbon (`High`):** `0 Blockers`, `4 Majors`, `3 Minors`.
- **Claude Fable 5.2 Max (`ultrathink`):** `1 Blocker`, `4 Majors`, `10 Minors`.
- **All Blocker, Major, and Actionable Minor Fixes Applied & Verified Before Gating:**
  - **Fable B1 (Blocker):** Restored byte-exact `byte--` (`0 -> 255`) wrap in legacy `SetObstacleState` under `aas_obstacleFix 0`, preserving `aas_flatReachVerify 1` parity.
  - **Fable M1 (Major):** Added `routerRev` on `idAASLocal` and `aasFlowField_t` (bumped whenever `router != NULL` receives any area or reach change), preventing flow-field cells from mixing across `GoalTable::Clear()` generations without touching stock portal caches.
  - **Carbon M1 + Fable M2 (Major):** Latched `aas_obstacleFix` per map load (`AAS_LatchObstacleFix()` in `Game_local::LoadMap` covering `InitFromNewMap` & `InitFromSaveGame`, forcing non-`Keep` reload in `idAASLocal::Init` if the mode changed between maps).
  - **Carbon M2 + Fable M3 + Fable Minor 4 (Major):** Fixed `OD-6` `AAS_OWNER_PLAYERONLY` in `idMover_Binary::ApplyRecordState`, `idDoor::Restore` (`startOpenSwapped` assigned before `!RecordAtPosition2()`), `idDoor::Show` (`!slaveDoor->RecordAtPosition2()`), and `idDoor::Spawn` (`!IsHidden()`).
  - **Carbon M3 (Major):** Assigned `field->goalAreaNum` and `field->travelFlags` strictly *after* `AdvanceGlobalEpoch()` in `FlowFieldExit` so wraparound never zeroes the claimed slot.
  - **Carbon M4 + Fable Minor 2 (Major):** Made `portalGraphRev` process-monotonic across `Keep` reloads (`NextGlobalPortalGraphRev()`), dropped leftover legacy `obstacleList` entries without inverted `SetObstacleState`, unconditionally zeroed `reachDisableCount`/`disabledReachBits`/`activeBlockedReaches`/`numRoutingFlagSets`, and called `FlushWallCache()` in `ResetForKeepReload()`.
  - **Minors:** `MapClear` now calls `RemoveAllAASObstacles()` before clearing `aasObstacleSlots` (Fable Minor 3); geometric `obstacleSlots` growth (Fable Minor 5); `ClearAllDynamicReachBlocks()` restricted to edge blocks only (Carbon Minor 1); `ValidateSettingsAgainstDefs()` factored onto both fresh and `Keep` loads excluding compile-time CLI flags `writeBrushMap`/`playerFlood` (Carbon Minor 3 / Fable Minor 7); `initiallyInvalidAreas` guard in `EnableArea` and zero-copy `EndAreaStateBatch`; hardened Gates A1/A3/A4 harnesses (Carbon Minor 2 / Fable M4).

---

## 3. Acceptance Gate Results (`aas_obstacleFix 1`, `aas_flatReach 1`)

| Gate / Check | Fixture(s) | Result | Key Metrics |
|---|---|---|---|
| **Gate A1** (`aasObstacleTest a1`) | `s2b0d400/cE0N0`, `r77/om64k_strip_d200` | **PASS (2/2)** | 100 overlapping multi-AAS scrambled remove = `0` leaks; slot-reuse anti-aliasing = `0`; 300-overlap `maxCount=300` (`uint16` non-wrap) restored = `0`; per-owner `LOCKx3`/`OD-6`/overlap + real `func_aas_obstacle` destructor teardown = `0` leaks |
| **Gate A2** (`a2_setup -> devmap -> a2_check`) | `s2b0d400/cE0N0`, `openmap/om32k_split_hull` (`aas_router 1`) | **PASS (2/2)** | Logged `Keeping ...` + `AAS Keep reset (E-OMW-29): clearedAreas=5`; `activeBlockedReaches=0`, `liveBlockers=0`, `router=active`, `dynBlocks=0/0` |
| **Gate A3** (`aasObstacleTest a3`) | `s2b0d400/cE0N0`, `composed/s2b0q21lite_composed`, `openmap/om32k_split_hull` | **PASS (3/3)** | 1-portal cluster A toggle preserved `B..K=10` portal caches (`rebuilds=0`, `hits=+13`), `wallFlush=0`, `nestedBatches=+2`; dead-end 1-portal cluster C interior block (`portalRev` unchanged, `clusterRev` bumped) immediately returned `blocked=0/0` (route & flow) and `restored=1/1` |
| **Gate A4** (`aasObstacleTest a4`) | `openmap/om32k_split_hull` (`aas_router 1`) | **PASS** | `S=1301 -> G=5017`: `baseHops=16` -> `detourHops=17` (cycle-free), adjacent neighbor `S2=1290` merged cleanly, `EDGE_USE_STOCK` cap hit & O(1) cached repeat without re-expansion (`detours=3/0/105`), unblock cleared table and restored exact 16-hop baseline route, `routerActive=1` (`0 SwitchOff`) |
| **`aasFlatTest` Regression** (`aas_flatReachVerify 1`) | `s2b0d400/cE0N0` (`aas_obstacleFix 0` & `1`) | **PASS (2/2)** | Both `aas_obstacleFix 0` (Fable B1 verified!) and `1` passed all subchecks + `immutableHash=0x4fee726eaed7c5a4 MATCH` |
| **`om64k_bench` Pre-Filter** | `openmap/om64k_split_hull.aas48` (`area=2698`, `400x400` deg) | **Measured** | `usAdd=7.173 ms`, `usRemove=0.730 ms` (`O(k)`), `blockedReaches=468`, **`lineTestsSkipped=12,203` vs `lineTestsRun=1,721` (87.6% skipped!)** |

---

## 4. Post-Flip Default (`aas_obstacleFix` = `"1"`) vs Fallback (`0`) Smoke Verification

- Flipped `aas_obstacleFix` default `"0" -> "1"` (and `s_obstacleFixLatched = true`) in `neo/d3xp/ai/AAS_routing.cpp:55-58` and rebuilt `RBDoom3BFG`, `rbdmap`, `aasrouterbake` (`BUILD_EXIT_CODE=0`, 0 warnings).
- **Default launch (omitting `aas_obstacleFix`):** `"aas_obstacleFix" is:"1" default:"1"`, `EXIT=0`, Gates `a1`, `a3`, and `a4` all **PASS**.
- **Fallback launch (`set aas_obstacleFix 0` before `devmap`):** `"aas_obstacleFix" is:"0" default:"1"`, `EXIT=0`.
- **Multi-hop `aasRoute` parity (`s2b0d400/cE0N0`):** `POSTFLIP_ROUTE_PARITY_EXACT=True` (**19/19 lines identical**).
