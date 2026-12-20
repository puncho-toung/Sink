# WP-AD4: Stock Dynamic-Obstacle Bug Fixes, Per-Owner Area Sets, Dual-Stamped Revisions & Consult-10 `idAASRouter` Blocking-Only Overlay

**Revision 3 (2026-12-19):** Post-Restructuring Sequential Audit (Claude Opus 5.5 + Gemini Neon double-check against `join-91m` @ `b6b8836d`). Incorporates earlier Fable 5.2 (`max`) blockers R2-B1..B4 & amendments R2-A1..A4/A11/A12 plus `EDGE_USE_STOCK = nl::NONE - 1` (`0xFFFFFFFE`) 32-bit sentinel fix, monotonic `uint32 globalEpoch` flow-field revision with wrap/LRU safety, nestable `scopedAASBatch_t`, per-owner `(entityNumber+spawnId, channel)` sets with destructor teardown, `Mover_binary.cpp` / `Game_local_world.cpp` split sync, and `OD-6` `playerOnly` door override rule.

| Field | Value |
| :--- | :--- |
| **Phase / Lane** | Phase 1D-2 — Dynamic Obstacle Integrity & Router Compatibility |
| **Dependencies** | `WP-AD3` (immutable reach arrays on `idAASFile` + dense `reachId` `0..numReach-1`); **zero dependency on `WP-AD6`** (cycle broken!) |
| **Target Files (`rbdoom-j91m`)** | `neo/d3xp/ai/AAS_local.h`, `AAS_routing.cpp:535-854, 1052, 1187-1243, 1362-1508, 1670`, `AAS_router.h/.cpp:57-109, 208-213, 233-234, 241-244, 391-399, 554-556`, `AAS.cpp:135-144`, `AAS_pathing.cpp:68-75, 460, 1173, 1656-1688`, `AAS_vis.cpp:1876, 2119`, `neo/libs/aasrouter/rt_base.h:21-22`, `neo/libs/aasrouter/rt_goaltable.h:20-68`, `neo/d3xp/Game_local.h`, `neo/d3xp/Game_local_world.cpp:586-620`, `neo/d3xp/Mover_binary.cpp:607-649, 1330, 1450-1462, 1588-1659, 1742-1766, 2262-2308, 2340-2375`, `neo/d3xp/Misc.cpp:3599-3621, 3664, 3672-3687` |
| **Save / Wire Impact** | **Zero** (`ED4`, derived runtime state only) |
| **Proposed CVars** | `aas_obstacleFix` (`0 -> 1`), `aas_strictSettings` (`0`), `aas_routerDetourExpansions` (`512`), `ai_flowFieldOriginFree` (`1`) |

---

## 1. Problem & Verified Baseline (`join-91m` @ `b6b8836d`)

All six baseline defects are verified live on `join-91m` @ `b6b8836d`:
1. **`SetObstacleState` inverted polarity & skip-on-invalid (`AAS_routing.cpp:729-788, 808, 827, 1364-1365`)** + handle shift on `RemoveIndex` (`:830`) + multi-AAS assert (`Game_local_world.cpp:601`, `:586-620`).
2. **`byte disableCount` wrap (`AASFile.h:115`) & `E-OMW-29` (`AAS.cpp:135-144`)** leaking disabled state across `Keeping` reloads.
3. **Global cache nukes (`AAS_routing.cpp:551-552, 578, 604`)** destroying all portal caches, flow fields, and wall quads on every area/door toggle.
4. **Global `idAASRouter` kill-switch (`AAS_routing.cpp:1366`, `AAS_router.cpp:208-213`)** turning `router` off map-wide on any dynamic obstacle or non-`.rtd` disabled area.
5. **Cross-owner area re-enable & unpaired door toggles (`Mover_binary.cpp`, `Misc.cpp` — R2-B3):**
   - A locked door closes its area multiple times across spawn/lock/hide/show/restore (`Mover_binary.cpp:607-649, 1330, 1450-1462, 1588-1659, 1742-1766, 2340-2375`) and unlocks once; additionally, two overlapping doors or a `func_aas_obstacle` sharing an area can prematurely re-enable each other's closed area (and `Mover_binary.cpp:2262-2308` contains the `playerOnly` override bug where toggling `playerOnly` vs lock stomps area state — tracked in **`OD-6`**). Raw area refcounting strands doors closed!
6. **`EdgeEndsAtEdge0Reach` (`AAS_pathing.cpp:68, 75`):** Tests `travelType == TFL_WALK` — if obstacles set `TFL_INVALID` without masking, dropping `FlushWallCache()` makes wall quads build-order-dependent!

---

## 2. Concrete Design & Data Structures

### 2.1 Immutable Reach Arrays + Per-Owner Area Sets & Generational Obstacle Slots (R2-B3, R2-B4)
- **Reach Immutability (narrowed cleanly to reach arrays from `WP-AD3`):** NEVER write `TFL_INVALID` into `WP-AD3`'s `reachHot[]`/`revReachHot[]` on `idAASFile`. All runtime dynamic reach blocks live exclusively on `idAASLocal`:
  - `uint16* reachDisableCount;` (`numReach`, exact refcount across active `aasObstacleSlot_t`s — cap active obstacle slots at **`65,535`** so `uint16` can never wrap!)
  - `uint64* disabledReachBits;` (`(numReach + 63) / 64` words — read by all reach-blocking readers: `AAS_routing.cpp:1052, 1670`, `AAS_pathing.cpp:460`, `AAS_vis.cpp:1876, 2119`, plus router `reachToEdge`; `~18–37 MB` total per AAS at 2.91M–6.0M reaches, `~0.6 MB` at 40k/160k).
  - Area `TFL_INVALID` remains as the file mirror on `areas[a].travelFlags`, updated exclusively on `0 ↔ 1` transitions of `idAASLocal::areaOwnerCount[a]` (which also updates the router).
- **Per-Owner Deduplicated Area Sets with Destructor Teardown (R2-B3 — Fixes Locked & `playerOnly` Doors!):**
  - Maintain per `idAASLocal`: `uint16 areaOwnerCount[numAreas]` and per-owner records (`aasAreaBlocker_t { aasOwnerKey_t ownerKey; idList<int> areas; }`) keyed by **`(entityNumber + spawnId, channel)`** where `channel ∈ { LOCK, PLAYERONLY, AAS_OBSTACLE, AAS_PORTAL, TIER2B }`.
  - **Replace rule:** Updating an existing `ownerKey` increments `areaOwnerCount` on the new area set **before** decrementing the old area set (preventing transient `1 -> 0 -> 1` flicker!). Only `0 -> 1` disables the area (updating file flag + router) and `1 -> 0` re-enables it!
  - Calling `SetAreaState` twice for the same `(door, LOCK)` deduplicates cleanly, and separating `LOCK` from `PLAYERONLY` fixes the `Mover_binary.cpp:2262-2308` override bug cleanly under `aas_obstacleFix 1` (`OD-6`).
  - **Mandatory destructor teardown:** Release all held `ownerKey`s in `~idDoor()`, `~idFuncAASObstacle()`, and `~idFuncAASPortal()` so destroyed entities never strand closed areas!
- **Centralized Generational Obstacle Handles (`Game_local_world.cpp:586-620`):**
  - Allocate `aasHandle_t` (`15-bit gen | 16-bit slot`, max `65,535` slots) once on `idGameLocal` and dispatch `AddObstacleAtSlot`/`RemoveObstacleAtSlot` across all `aasList[i]` (skipping `!file`, removing the `:601` multi-AAS mismatch assert!). Each `aasObstacleSlot_t` records the exact `reachIds[]` it blocked for `O(k)` symmetric removal.
  - **Pre-filter for high-degree areas (R2-Major):** Before running `in × out` `LineIntersection` tests (`AAS_routing.cpp:743-766`), pre-filter reaches whose endpoint `bounds` or segment AABB cannot intersect the obstacle's expanded AABB; measure on `om64k` via `WP-AD0` before enabling Tier-2B there.

### 2.2 Dual-Stamped Revisions & Monotonic `globalEpoch` Flow Fields (R2-B1)
Fixes both the dead-end 1-portal cluster ping-pong counterexample AND per-cell flow-field staleness with `0 B/area` bloat:
- Maintain on `idAASLocal`:
  - `uint32* clusterRev;` (`numClusters`, init `1`)
  - `uint32  portalRev;` (init `1`, bumped on any portal-area change or multi-portal cluster change)
  - **`uint32  portalGraphRev;`** (init `1`, bumped on ANY change at a portal area or reach touching a portal area at `AAS_routing.cpp:569, :595, :746-782` — keys `WP-AD6` C2 `dynClusterComp`!)
  - **`uint32  areaStateRev;`** (init `1`, bumped on `Init()`, `Keep`, `DisableArea :569`, and `EnableArea :595`; **never repeats across maps** — keys `WP-AD6` C3!)
  - **`uint32  globalEpoch;`** (init `1`, monotonic epoch for flow-field cells!)
- **Dual-stamp portal caches (`idRoutingCache`):** Store BOTH `uint32 portalRev;` AND `uint32 goalClusterRev;` (capturing `clusterRev[goalCluster]` when built). `GetPortalRoutingCache` invalidates whenever `cache->portalRev != portalRev || cache->goalClusterRev != clusterRev[goalCluster]`.
- **Monotonic `globalEpoch` Flow Fields (`aasFlowField_t` + `flowCells`):**
  - Stamp written cells with `cell.stamp = globalEpoch`. A cell is valid iff **`cell.stamp >= field->stamp && cell.stamp >= clusterRev[cluster(area)]`** (using `max(clusterRev[c0], clusterRev[c1])` when `area` is a portal area!).
  - **Three mandatory invariants:**
    1. `FlowFieldExit` STILL checks `field->portalRev != portalRev || field->goalClusterRev != curGoalClusterRev` and sets `field->stamp = ++globalEpoch` on mismatch (with `max(c0, c1)` for portal goal areas).
    2. LRU slot takeover sets **`field->stamp = ++globalEpoch`** (NEVER `field->stamp++`, which would collide with older valid cells!).
    3. On `globalEpoch` wraparound (`UINT32_MAX`), reset `globalEpoch = 1`, zero ALL `flowCells`, and reset all `field->stamp` / `clusterRev[]` / `portalRev` together.
- **Wall cache soundness (`AAS_pathing.cpp:68, 75, 1173`):** In `EdgeEndsAtEdge0Reach`, test `(travelType & ~TFL_INVALID) == TFL_WALK` (and ignore `disabledReachBits`) so static wall quads stay invariant under dynamic obstacles and dropping `FlushWallCache()` from `DisableArea`/`EnableArea` is 100% sound.
- **Nestable RAII `scopedAASBatch_t` (`E-RECOIL-10`):** Wrap `BeginAreaStateBatch()`/`EndAreaStateBatch()` with a **depth counter** so nested batches commit only when depth returns to `0` (`idDoor::Hide`/`Show` recurses into `companion` at `Mover_binary.cpp:1596, 1645`!). Wrap `SetAreaState_r`, `ApplyObstacle`, `Mover_binary.cpp:611, 635, 1588, 1637, 1742, 2267, 2293`, and the `ApplyRecordState` pair.

### 2.3 Sound Consult-10 `idAASRouter` + `nl::GoalTable` Integration (R2-B2)
1. Track `dynBlockedArea[]`, `dynBlockedEdge[]`, `numDynBlocked` on `idAASRouterProfile` (never throwing or calling `SwitchOff()`!). Remove `obstacleList.Num() == 0` kill-switch at `AAS_routing.cpp:1366`.
2. **Five Soundness Rules for `nl::GoalTable` (R2-B2):**
   - **Rule 1 (Unblock Clear):** On **any unblock**, clear every `GoalTable` slot (or void all `hasDetourOrNoRoute` slots) — guarantees no stale `"no route"` or detour cell survives to trip `Need(n.edge != NONE)` (`rt_goaltable.h:65`) → `SwitchOff()` (`AAS_router.cpp:554-556`)!
   - **Rule 2 (Block Clear):** On a block of areas/edges `B`, simplify to **`p->table->Clear()`** (fast `O(slots)` stamp bump, guaranteeing zero stale goal/path entries across `aas_routerGoals`).
   - **Rule 3 (Cycle-Free Detour Commit):** When `Fill()` detects a baked route hits a blocked edge `e_hit`, run standalone **`idAASRouter::LocalDetour` A\*** (honoring `p->gate->shut` & `p->closedArea` at `AAS_router.cpp:233-234`, Euclidean/area-center heuristic + optional injected C2/ALT callback from `WP-AD6` once landed — **zero cycle with `WP-AD6`!**, dedicated scratch buffer — **never `areaUpdate[]`**!, capped at `aas_routerDetourExpansions = 512`). Commit the stitched route strictly through `Fill`'s own backwards, never-overwriting loop (`rt_goaltable.h:61-66`).
   - **Rule 4 (32-Bit `EDGE_USE_STOCK` Sentinel — Blocker Fix!):** `Cell.edge` is `uint32_t` (`rt_goaltable.h:28`, `rt_base.h:21-22`, `NONE = UINT32_MAX`), so `0xFFFE` collides with valid edge `65534`! Define **`EDGE_USE_STOCK = nl::NONE - 1` (`0xFFFFFFFEu`)** with `Need( edges.size() < nl::NONE - 1 )`. Use a 3-state `Ask` (hit / miss / use-stock) so `rt.origin[EDGE_USE_STOCK]` is NEVER indexed; `Route` returns `false` (stock fallback) without calling `SwitchOff()`. In `Fill` (`:65`), propagating `EDGE_USE_STOCK` stamps `x.edge = EDGE_USE_STOCK; x.time = 0; x.stamp = s.stamp;`.
   - **Rule 5 (Door-Layer Sets):** When `p->neckDoors != NULL` and `numDynBlocked > 0`, answer via stock routing (avoiding unpinned loops recorded in `HANDOFF.md:296`).

### 2.4 `E-OMW-29`, `E-OMW-18`, `E-P2b-5`, & `M5`
- **`E-OMW-29` (`AAS.cpp:135-144` Keep):** Clear all obstacle slots, per-owner area sets, `disabledReachBits[]`, `areaOwnerCount[]`, **file area `TFL_INVALID` flags, AND cluster/portal caches** and bump `areaStateRev` **BEFORE `SetupRouter()`**!
- **`E-OMW-18` & `E-P2b-5`:** Perform the `AREACONTENTS_OBSTACLE | AREACONTENTS_CLUSTERPORTAL` retry **per-AAS inside `idAASLocal`** (not just once in `Misc.cpp:3672`), and emit throttled `developer` warnings for both `func_aas_obstacle` and `func_aas_portal` (`Misc.cpp:3599-3621, 3664, 3672-3687`) when 0 areas match. Check `settingsHash32` against `aas.def` (`developer` warning by default; error if `aas_strictSettings 1`; `OD-1`).
- **`M5` (`AAS_pathing.cpp:1664`):** Pass `file->GetArea(areaNum).center` when `ai_flowFieldOriginFree 1`.

---

## 3. Ordered Implementation Checklist

1. Add centralized generational obstacle allocator (`65,535` slot cap) on `idGameLocal` (`Game_local_world.cpp:586-620`) + `aasObstacleSlot_t` + `disabledReachBits[]`/`reachDisableCount[]` + per-owner `(entityNumber+spawnId, channel)` sets + `areaOwnerCount[]` on `idAASLocal` + destructor teardown in `~idDoor`/`~idFuncAASObstacle`/`~idFuncAASPortal`.
2. Fix `SetObstacleState` polarity + line-746 skip + endpoint AABB pre-filter; verify all reach-blocking readers (`AAS_routing.cpp:1052, 1670`, `AAS_pathing.cpp:460`, `AAS_vis.cpp:1876, 2119`, router `reachToEdge`); mask `TFL_INVALID` in `EdgeEndsAtEdge0Reach` (`AAS_pathing.cpp:68, 75`) and drop `FlushWallCache()` from `DisableArea`/`EnableArea`.
3. Add `clusterRev[]`, `portalRev`, `portalGraphRev`, `areaStateRev` (non-repeating across maps), and monotonic `globalEpoch` (with wrap/LRU/mismatch guards); dual-stamp portal caches & flow fields; add nestable `scopedAASBatch_t` around `Mover_binary.cpp:611, 635, 1588, 1637, 1742, 2267, 2293` + `ApplyRecordState`.
4. Implement Consult-10 `idAASRouter` blocking overlay with `EDGE_USE_STOCK = nl::NONE - 1`, 3-state `Ask`, `p->table->Clear()` on block/unblock, `LocalDetour` honoring `p->gate->shut` & `p->closedArea` on dedicated scratch, `Fill` `EDGE_USE_STOCK` propagation, door-layer stock fallback, and optional C2/ALT callback slot for `WP-AD6`.
5. Implement `E-OMW-29` Keep reset (clearing file area flags + caches before `SetupRouter()`), per-AAS `E-P2b-5` retry + `E-OMW-18` warnings for `func_aas_obstacle` & `func_aas_portal`, `aas_strictSettings`, and `M5` `AreaCenter`.

---

## 4. Verification & Acceptance Gates

- **Gate A1 (Symmetry, Multi-AAS, & Locked/Destroyed-Door Gate — Dev Console Harness):** Add a dev console harness exercising 100 overlapping `AddAASObstacle` calls across multi-AAS (incl. unloaded `!file`), scrambled remove + stale double-remove → 0 aliasing, `activeBlockedReaches == 0`. Add 300 overlapping obstacles on 1 reach → no `uint8` wrap, clean restore. Lock, unlock, toggle `playerOnly`, and delete a closed `idDoor`/`func_aas_obstacle` → areas cleanly reopen with 0 leaked owner keys!
- **Gate A2 (`E-OMW-29` Keep Reload):** Shut 3 doors + 2 `func_aas_obstacle`s, trigger `Keeping` reload → file area flags, caches, and blocked bits are 0 before `SetupRouter()` and before entities spawn; `aas_router 1` inherits 0 closed doors.
- **Gate A3 (Scoped Invalidation & Dead-End Cluster Gate — R2-B1):** (a) Toggle a non-portal door inside a **1-portal cluster A** with warm goals in B..K → B..K portal caches survive, `wallQuads` untouched, 1 nested batch fires. (b) Place goal inside a **1-portal dead-end cluster C**, block its doorway, then reopen → outside monsters immediately report unreachable (0 ping-pong at P!) and immediately resume pathing on reopen!
- **Gate A4 (Consult-10 Router Block/Unblock/512-Cap Gate — R2-B2):** With `aas_router 1`, drop a Tier-2B barricade (triggering detour + second monster entry + unblock + a 512-cap failed detour) → `router` NEVER calls `SwitchOff()`, 0 cycles, 0 `Need(n.edge != NONE)` throws, failed detour stamps `EDGE_USE_STOCK = nl::NONE - 1` without re-expanding 512 areas per tic, and unblock restores the direct route.
