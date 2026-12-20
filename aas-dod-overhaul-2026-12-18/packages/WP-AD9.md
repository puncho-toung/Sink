# WP-AD9: Phase 3 — `idSinkXWorld` `SX_EVENT_SLEEP`/`WAKE` Switchover, Conditional `.baas` v2 Global-ID LRU Paging & 300-AI / 64k Acceptance

**Revision 3 (2026-12-19):** Post-Restructuring Sequential Audit (Claude Opus 5.5 + Gemini Carbon double-check against `join-91m` @ `b6b8836d`). Updates `neo/sinkx` to 13 sources (adding link + `Step()` prerequisite), fixes `sxStatus_t GetBodyOwner` ABI, replaces `pendingWakes` (wiped by `EndWakeClosure()`) with persistent `reportedAsleep` bitset + delta `eventsDropped` check, retains `idMoveable` remove/hide/bind hooks + `SX_START_ASLEEP` seeding + `bodyCap` scaling, and redesigns `.baas` v2 streaming around `AASFile_optimize.cpp:93-98`'s RAM math as a strictly conditional **post-`WP-AD7` `> 1.5 GB` AAS-RAM Go/No-Go gate (`OD-8`)** using 64 KB global-ID LRU pages (`reachPts[]` resident).

| Field | Value |
| :--- | :--- |
| **Phase / Lane** | Phase 3 — Full-Scale Physics Switchover, Conditional Cold Paging & Final Acceptance |
| **Dependencies** | **PREREQUISITE: `idSinkXWorld` facade implemented & linked into `${APP_NAME}` (`neo/CMakeLists.txt:1439`) + moveables running on SinkX** (currently declared only in `SinkX.h:29-77`, 0 definitions across 13 sources in `neo/sinkx/CMakeLists.txt:24-38`), plus `WP-AD1`, `WP-AD5`, `WP-AD7`, `WP-AD8`, `MP-E1`, `WP-SK1`/`WP-SK2` |
| **Target Files (`rbdoom-j91m`)** | **SinkX switchover:** `neo/CMakeLists.txt:488, 1439`, `neo/sinkx/CMakeLists.txt:24-38`, `SinkX.h:29-79`, `SinkX_records.h:49, 168-169, 241, 343, 533-535, 658-672`, `SinkX_body.h/.cpp:1058, 1659, 1816`, `SinkX_det.cpp:1052, 1064, 1073, 1229`, `SinkX_island.h/.cpp:549-550, 940-949, 1111`, `SinkX_island_rebuild.cpp:886, 966, 1065-1105`, new `SinkX_world.cpp`; `neo/d3xp/Game_local.h`, `Game_local.cpp:1804-2184 (:2154-2163)`, `Game_local_frame.cpp:866, 1238-1243, 1320, 1341`, `Moveable.cpp`, `neo/framework/BuildVersion.h:70` (`BUILD_NUMBER = 1436`). **Conditional `.baas` v2 (ONLY if `OD-8` triggers):** `neo/aas/AASFile.h:442-456`, `AASFile_local.h`, `AASFile.cpp:1319-1344, 1517-1569`, `AASFile_optimize.cpp:93-98`, `AASFile_sample.cpp:240-271, 438-461`, `AASFile_router.cpp:216-270`, `neo/d3xp/ai/AAS.cpp:431-459`, `AAS_router.cpp:258-276`, `AAS_routing.cpp:151-174, 271-307, 753-761, 1086, 1096, 1424, 1451, 1552, 1586-1813`, `AAS_pathing.cpp:58-359, 936-1025, 1197-1272, 1454, 1606-1680`, `AI_navigation.cpp:290`, `AI_pathing.cpp:713-722`, `AAS_vis.cpp:1212-1250`, `AASFile_vis.cpp:170-225`, `SysCmds.cpp:2247, 2249`, `SysCmds_tools.cpp:492` |
| **Save / Wire Impact** | **Zero save fields added by `WP-AD9` itself.** Any `BUILD_NUMBER` (`1436 -> 1437`, `neo/framework/BuildVersion.h:70`) bump belongs strictly to the SinkX physics switchover PR (`MP-G3`/`MP-G6`) when moveables persist SinkX state. |
| **Proposed CVars** | `aas_streamChunks` (`0`, conditional on `OD-8` Go/No-Go gate), `aas_streamRadius` (`8192.0`) |

---

## 1. Problem & Verified Baseline (`join-91m` @ `b6b8836d`)

1. **`idSinkXWorld` facade & linking do not exist yet (R2-B8):**
   - `neo/sinkx/SinkX.h:29-79` declares `idSinkXWorld` (pimpl, `sizeof == 8`), but none of the **13** source files in `neo/sinkx/CMakeLists.txt:24-38` defines it; `neo/CMakeLists.txt:488` calls `add_subdirectory(sinkx)` but **never links `sinkx` into `${APP_NAME}` (`:1439`)**, and `0` `d3xp` files reference SinkX.
   - `sxBodyDef_t::owner` (`uint32`) ALREADY exists and saves/restores (`SinkX_records.h:343`, `SinkX_body.cpp:1058, 1659, 1816`), `sxEvent_t` (`:658-672`) carries handles **`a` and `b`** (not `bodyA`/`bodyB`), and no `sxEvent_t` is ever emitted yet (`SinkX_det.cpp:1229` size check only).
   - `stats.sleeps`/`stats.wakes` (`SinkX_island.cpp:549-550`) count **islands**, not bodies; `pendingWakes`/`reportedWakes` (`SinkX_island.h:238-241`, `SinkX_island_rebuild.cpp:1065-1105`) are intra-step wake-closure scratch bitsets **wiped by `EndWakeClosure()` before `Step()` returns**!
   - `eventsDropped` (`SinkX_records.h:241`, `GetStats()` `SinkX.h:71`) is a **cumulative `uint64`**; default caps are `maxEventsPerBody = 4U` (`SinkX_det.cpp:1052`), `bodyCap = 2048U` (`:1064`), and `eventCap = 65536U` (`:1073`).
2. **Why the Revision 2 `.baas` v2 streaming split broke — AND the `AASFile_optimize.cpp:93-98` RAM math bombshell:**
   - **Five verified blockers in Rev 2's chunking split:**
     1. Per-cluster travel times break long routes past `8192u` because `UpdateAreaRoutingCache` / `RouteToGoalArea` (`AAS_routing.cpp:1086, 1096, 1424, 1451, 1552`) floods distant clusters reading `areaTravelTimes` + `reach->start`.
     2. `idAI::PathToGoal` calls `PushPointIntoAreaNum(goalAreaNum)` (`AI_navigation.cpp:290` → `AASFile_sample.cpp:438-461`), reading `faces[]`/`faceIndex[]` for distant goals anywhere on the map.
     3. `FinishAreas` (`AASFile.cpp:1319-1344`) touches every area at load (already solved by `WP-AD7` v1 baking `bounds`, `center`, and `BAAS_FLAG_RUNTIME_FIXES_F5`).
     4. Six+ additional cold readers were missed (`FlowFieldExit :1668`, `EdgeSplitPoint`/`FloorEdgeSplitPoint :296-359`, wall helpers `:58-275`, `GetWallEdges :936-1025`, `BuildAreaWalls :1197-1272`, `AAS.cpp:431-459` via `AI_pathing.cpp:713-722`, `AASFile.h:442-448` virtuals, debug/tool readers `AAS_vis.cpp:1212-1250`, `AASFile_vis.cpp:170-225`, `SysCmds_tools.cpp:492`).
     5. Edges and vertices can be shared by **3+ chunks**, breaking `min(chunk0, chunk1)` ownership.
   - **CRITICAL RAM math (`AASFile_optimize.cpp:93-98`):** `Optimize()` **ALREADY strips all edges and vertices of every non-`FACE_FLOOR | FACE_LADDER` face at compile time**! On `om64k` (330k areas, 2.91M reaches) and `650k` (6.0M reaches):
     - `edges[8B] + edgeIndex[4B] + vertices[12B]` is ONLY **`~19.0 MB` on `om64k`** (`~14–15 MB` net savings!) and **`~37.5 MB` on `650k`** (`~28–30 MB` net!).
     - `faces[24B] + faceIndex[4B]` is `~50.2 MB` on `om64k` / `~99.0 MB` on `650k`; `reachPts[24B]` (`start`/`end`) is `~69.8 MB` / `~144.0 MB`.
     - **Complete unstreamed flat `.baas` v1** (`WP-AD3` + `WP-AD7`, with `aas_routerLazyStock 1`) is only **`~288 MB` on `om64k` and `~584 MB` on `650k`** inside the **`16 GB`** RAM budget! Streaming only `edges/verts` for `15–30 MB` (`< 0.2%` of 16 GB) is negative ROI — `.baas` v2 MUST be gated behind a real RAM threshold (`OD-8`) and, if ever needed, page `faces[] + faceIndex[]` alongside `edges[] + edgeIndex[] + vertices[] + PROP`!

---

## 2. Concrete Design & Integration

### 2.1 `idSinkXWorld` Prerequisite Contract & Tic-Boundary Switchover (R2-A7, F1–F9, E2–E3)
Before `WP-AD9` replaces `WP-AD5`'s interim `idPhysics_RigidBody` hooks for SinkX-owned bodies, the `idSinkXWorld` facade + moveable switchover PR MUST provide:
1. **Build link & `RunFrame` `Step()` order:** Link `sinkx` into `${APP_NAME}` (`neo/CMakeLists.txt:1439`), scale `bodyCap` above default `2048U` (`SinkX_det.cpp:1064`) for map moveables, and run `idSinkXWorld::Step()` inside `RunFrame` (`Game_local_frame.cpp:866`) **after** entity/shared thinks (`:1135-1230`) and **before** `DrainDynamicObstacleQueue()` at **`Game_local_frame.cpp:1238`** (prior to `BuildNeighborGrid()` at `:1242` and `idEvent::ServiceEvents()` at `:1320`).
2. **Status-returning owner ABI (`SinkX.h:59-62` convention):**
   - `sxStatus_t idSinkXWorld::GetBodyOwner( sxBodyHandle_t h, uint32& out ) const;` (via `Body_Resolve`, returning `SX_STALE` on stale handles instead of ambiguous `0`). Store 31-bit `(spawnIds[n] << GENTITYNUM_BITS) | n` (`Game_local.h:82, 1290`) in `sxBodyDef_t::owner` to guard same-tic slot reuse.
3. **Persistent `reportedAsleep` bitset + reserved `eventCap` + delta `eventsDropped` reconciliation:**
   - For `SX_EVENT_SLEEP`/`SX_EVENT_WAKE`, carry the body handle in **`sxEvent_t.a`** and leave **`sxEvent_t.b`** invalid.
   - Maintain a persistent **`reportedAsleep` bitset** in `sxWorldImpl_t` (NEVER reuse `pendingWakes`/`reportedWakes`, which `EndWakeClosure()` wipes before `Step()` returns!), diffed against `(pool.flags[s] & SX_BODY_ASLEEP)` at end of `Step()` (seeded on `CreateBody`/`Load`, cleared silently on `DestroyBody`, collapsing intra-step wake+re-sleep flaps).
   - Reserve `eventCap` (`65536`) slots for `SLEEP`/`WAKE` (or emit them first before `TOUCH`/`IMPACT`), **AND** keep delta-checked overflow reconciliation mandatory: compare **`stats.eventsDropped != prevEventsDropped`** (NEVER `eventsDropped > 0`, which stays true forever!) and run a deterministic `IsAsleep(h, out)` sweep over a compact SinkX-obstacle entity list whenever the counter advances!
4. **Zero `idEvent` churn, `SX_START_ASLEEP`, Dwell & Retained Removal Hooks:**
   - Drain `sinkxWorld.GetEvent(0..NumEvents()-1)` at **`Game_local_frame.cpp:1238`**, commit inside `WP-AD4`'s **`scopedAASBatch_t`** (`BeginAreaStateBatch`/`EndAreaStateBatch`), bumping `clusterRev[c]++` at most once per touched cluster per tic.
   - **Retain `idMoveable` remove/hide/BecomeNonSolid/bind hooks (`E3`):** Because `ServiceEvents()` (`:1320`) runs after `:1238` and `RemoveBody` (`SinkX_island.cpp:1111`) suppresses wake events on destroyed slots, keep `~idMoveable()` / `Hide()` / `BecomeNonSolid()` / `Bind()` → `NotifyObstacleRemove` active!
   - **Spawn & Save Load:** Seed `SX_START_ASLEEP` bodies (`SinkX_island.cpp:940-949`) as resting at spawn; in `InitFromSaveGame()` (`Game_local.cpp:1804-2184`, after `:2163`), walk tracked SinkX-obstacle bodies calling **`IsAsleep(h, out)`** (`SinkX.h:61`, NOT internal `SX_BODY_ASLEEP`). Lock dwell semantics: promote SinkX `SX_EVENT_SLEEP` at `0 ms` extra game dwell (since SinkX already enforces `calmTicks`/`balanceTicks`/`brakeTicks` at `SinkX_records.h:533-535`, matching immediate `InitFromSaveGame` registration) or document steady-state post-dwell save parity.

### 2.2 Conditional `.baas` v2 Global-ID LRU Paging (`aas_streamChunks`, Strictly Gated by `OD-8`)
**Go/No-Go Gate (`OD-8`):** Do **NOT** implement `.baas` v2 unless post-`WP-AD7` profiling (using `WP-AD3`'s fixed `idAASFileLocal::MemorySize()` at `AASFile.cpp:1517-1569`) measures total resident `idAAS::FileBytes` across active monster sizes **`> 1.5 GB`** OR total process RSS **`> 12 GB`** (e.g., `1M+` area maps with multiple AAS types).

**If `OD-8` triggers, use this sound global-ID LRU page architecture:**
- **ALWAYS RESIDENT (zero long-route breaks, zero `"RTG2"` edge-weight baking!):**
  - `baasHeader_t`, `settings`, `planes[]`, `nodes[]`, **`areas[numAreas]`** (with `WP-AD7` v1's pre-baked `bounds`, `center`, and `BAAS_FLAG_RUNTIME_FIXES_F5`), `portals[]`, `portalIndex[]`, `clusters[]`, `areaReachOffset[]`, `reachHot[]`, `revReachOffset[]`, `revReachHot[]`, **`reachPts[]` (`start`/`end`, `24 B`/reach)**, `SCC1`, and `.nlw5` lists!
  - Because `reachPts[]` stays resident, `CalculateAreaTravelTimes` (`AAS_routing.cpp:271-307`), `RouteToGoalArea` (`:1086, 1096, 1424, 1451, 1552`), `FindNearestGoal` (`:1586-1813`), `SetObstacleState` (`:753-761`), and router load (`AASFile_router.cpp:216-270`, `AAS_router.cpp:258-276`) are **100% resident with zero cold misses**!
- **Paged on demand via 64 KB Global-ID Pages + 8–16 MB LRU Page Cache (`~70 MB` @ `om64k`, `~138 MB` @ `650k`, `>260 MB` @ `1.3M`):**
  - Page **`faces[]`, `faceIndex[]`, `edges[]`, `edgeIndex[]`, `vertices[]`, and `'PROP'` hulls** using global-ID page tables (solving 3+-chunk shared edges/vertices cleanly!).
  - **All runtime cold readers handled:** wall builders (`GetWallEdges :936-1025`, `BuildAreaWalls :1197-1272`, wall helpers `:58-275`), `EdgeSplitPoint`/`FloorEdgeSplitPoint` (`:296-359`), `FlowFieldExit` (`:1668`), `idAASLocal::GetEdge`/`GetEdgeVertexNumbers` (`AAS.cpp:431-459` via `AI_pathing.cpp:713-722`), `PushPointIntoAreaNum` (`AI_navigation.cpp:290` → `AASFile_sample.cpp:438-461`, runs once per path start, faulting `<= 1–2` pages on distant goals), `AASFile.h:442-448` virtuals, and debug/tool readers (`AAS_vis.cpp:1212-1250`, `AASFile_vis.cpp:170-225`, `SysCmds_tools.cpp:492`).
  - Every cold accessor miss loads synchronously into the LRU cache and increments a **cold-miss counter**.
  - **Tic-boundary pinning (`Game_local_frame.cpp:1340`):** Pin active pages around BOTH players (`aas_streamRadius = 8192.0`) **AND awake engaged AI** (`g_dormantDistanceFirst` at `Entity.cpp:547, 1302-1308` can wake engaged monsters past `8192u`!).

---

## 3. Ordered Implementation Checklist

1. Verify `idSinkXWorld` facade + SinkX moveable switchover prerequisite (`neo/CMakeLists.txt:1439` link, `SinkX_world.cpp` impl, `sxStatus_t GetBodyOwner`, persistent `reportedAsleep` bitset + reserved `eventCap` + `eventsDropped`, `Step()` before `Game_local_frame.cpp:1238`, `bodyCap` scaled above `2048U`).
2. Wire `sinkxWorld.GetEvent()` into `WP-AD5`'s `DrainDynamicObstacleQueue()` at **`Game_local_frame.cpp:1238`** (bypassing `idEvent` completely, inside `scopedAASBatch_t`, with delta `stats.eventsDropped != prevEventsDropped` reconciliation); disable interim `idPhysics_RigidBody` sleep/wake hooks for SinkX-owned bodies while **retaining** `idMoveable` remove/hide/BecomeNonSolid/bind hooks; seed `SX_START_ASLEEP` bodies; verify `InitFromSaveGame()` (`Game_local.cpp:2163`) `IsAsleep(h, out)` re-registration.
3. Evaluate **`OD-8` post-`WP-AD7` RAM Go/No-Go gate** (`idAAS::FileBytes > 1.5 GB` or RSS `> 12 GB` using fixed `MemorySize()`). **Only if triggered:** implement `.baas` v2 64 KB global-ID LRU paging (`reachPts[]` resident; `faces+faceIndex+edges+edgeIndex+vertices+PROP` paged; sync fallback + miss counter; active-AI + player horizon pinning at `Game_local_frame.cpp:1340`).
4. Run full-scale 64k / 300-AI / 120 Hz Windows + Linux acceptance soak alongside `MP-E1` + `WP-SK1`/`WP-SK2`.

---

## 4. Verification & Acceptance Gates

- **Gate AD9-1 (`SinkX` Burst & Delta-Overflow Gate — Requires Moveables on SinkX):** Detonate an explosion scattering 80+ SinkX moveables + invoke a named forced-overflow test hook advancing `eventsDropped`: **0** obstacle-driven `idEvent` schedules/cancels, all resting bodies register cleanly via `SX_EVENT_SLEEP` (or reconcile on delta `eventsDropped != prevEventsDropped` — do NOT compare body event counts against island-level `stats.sleeps`!), `DrainDynamicObstacleQueue < 0.15 ms/tic`, at most 1 `clusterRev[c]++` per touched cluster per tic, and `ServiceEvents()`-destroyed moveables leave 0 ghost obstacles.
- **Gate AD9-2 (Conditional `.baas` v2 Global-ID LRU Paging Parity — ONLY if `OD-8` triggers):** `aas_streamChunks 1` vs `0` across 64k traversal including awake engaged monsters `> 8192u` and distant `PathToGoal` targets: 0 crashes, cold-miss counter `== 0` outside debug commands and rare distant path-start `PushPointIntoAreaNum` faults, measurable cold-geometry RAM savings (`faces+edges+verts+PROP`), bit-identical long routes past `8192u`.
- **Gate AD9-3 (Full-Scale 300-AI / 64k / 120 Hz Acceptance):** All packages enabled (`WP-AD1`–`WP-AD9` + `MP-E1` + `WP-SK1`/`SK2`): AI think within `1–3 ms/frame` (`MD10`), p99 tic `< 8.33 ms`, RAM `<= 16 GB`, VRAM `<= 8 GB`, `testSaveRoundTrip` (`SysCmds.cpp:2247`) + `testSaveTraceCompare` (`:2249`) pass identically on Windows and Linux.
