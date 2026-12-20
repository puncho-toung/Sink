# Master Implementation Plan: Dynamic AAS Overhaul, AI Navigation Toolkit, Sharelock Integration & DoD Reformatting

**Date:** 2026-12-18 (**Revision 3:** 2026-12-19 — Post-Restructuring Sequential 1-by-1 Audit by Claude Opus 5.5 + Gemini Neon & Gemini Carbon against `join-91m` @ `b6b8836d`, building on the Revision 2 dual Fable 5.2 `max` review)  
**Status:** Implementation-Ready (Rulings `E-R77-3`/`Q-D2`, `HANDOFF.md` §0.6, and `E17`→`E20` lifted; all 10 packages individually source-audited & double-checked post-29-file split)  
**Target Engine Tree:** `W:\NecroGame\claudespace\rbdoom-j91m` (branch `join-91m` @ `b6b8836d`, clean working tree)  
**Session Handoff (Start Here):** [HANDOFF.md](HANDOFF.md)  
**Rulings & Invariants:** [RULINGS.md](RULINGS.md)  
**Archived Rev 2 Reviews:** [review/fable-review-1.md](review/fable-review-1.md) | [review/fable-review-2.md](review/fable-review-2.md)  
**Coordinated Sibling Plan:** [../skinning-anim-collision-2026-12-14/00-PROPOSAL.md](../skinning-anim-collision-2026-12-14/00-PROPOSAL.md) (`WP-U0`, `WP-F1`, `WP-F2`, `WP-CQ1`–`WP-CQ6`, `WP-SK1`–`WP-SK3`, `WP-SL0`–`WP-SL6`, `WP-EC1`–`WP-EC3`)

---

## 1. Verified Live Baseline (`rbdoom-j91m` `join-91m` @ `b6b8836d`)

All file paths, line numbers, struct sizes, and CVars below were re-verified package-by-package against post-restructuring `join-91m` (`b6b8836d`, after commits `3e694af0`, `bff69cb4`, and `b6b8836d` split 29+ monolithic files into modular translation units such as `Game_local_{frame,spawn,world}.cpp`, `AI_{combat,locomotion,navigation}.cpp`, `Player_move.cpp`, `Mover_binary.cpp`, `Clip_{model,selftest}.cpp`, `SysCmds_{tests,tools}.cpp`, `Anim_{Animator,Channel}.cpp`, `Passes/SsrRtPass_frontend.cpp`, `RenderBackend_NVRHI*.cpp`, and `FileSystem_{open,resources}.cpp`):

- **Already LIVE on `b6b8836d`:**
  - **AAS 2C & Router:** Widened 32-bit area/cluster/portal indices & `MAX_REACH_PER_AREA = 4096` (`neo/aas/AASFile.h:87-205`); `aas_clusterGroups=1` & `aas_keepPortalContents=1` (`AASCluster.cpp:40-41`); `aas_bspMidSplit=1024`, `aas_airSplit=1`, `func_aas_solid`, `AAS_ParallelFor`, `.aasvis`; auto route-cache budget (`aas_routingCacheAuto=1` up to 256 MB) + travel-flag split + origin-free pricing (`AAS_routing.cpp:43-99`); **`AAS-router` (`5f6f03d5`) 100% merged** (`aas_routerBake=1`, runtime `aas_router=0`).
  - **AI Crowd & Harness:** Wall-quad cache (`ai_avoidWallCache=1`), flow fields (`ai_flowField=0`), 64u neighbour grid (`ai_neighborGrid=0`, `AI_crowd.cpp:86-335`), separation, tiered avoidance (`ai_avoidTiers=0`), phased think, WP-R0 profiler (`ai_profile`).
  - **OOP Cap, Census & DoD Foundations:** `idEntityHot` table (`neo/d3xp/EntityHot.h`, assert `(sizeof & 63) == 0` at `:208`; `EntityPasses.cpp`), `idClip` telemetry methods (`Clip.cpp:310, 1936, 2073`, `Clip_selftest.cpp:377, 742` — **note: console commands `clipCensus`/`clipTraceTest`/`clipSectorTest` are NOT registered yet; `WP-AD0` registers them!**), `WP-CQ2` packed clip sectors (`g_clipSectorPack=1`, `Clip_local.h:34-51`, base depth `12` growing to `16` at `Clip_model.cpp:1005, 1105-1114`), `WP-SK3` 64-bit SSE2 joint math, `WP-F2` `GLMB_VERSION 109`, `MAX_GENTITIES = 32768` (`Game_local.h:82-83`), `MAX_RENDER_ENTITY_DEFS = 65536` (all slots `0..65535` usable, `RenderWorld_local.h:36-43`), Join-92 Track F7 (`surfLights`), `3e694af0` (`BINDING_LAYOUT_GLASS_PBR_SKINNED`), and `Passes/SsrRtPass_frontend.cpp:1574-1661`.
  - **Physics:** Stock `idPhysics_RigidBody` live in `d3xp/`. **`neo/sinkx/` (`idSinkXWorld`) is declared in `SinkX.h:29-79` ONLY — 0 definitions across 13 sources in `neo/sinkx/CMakeLists.txt:24-38`, NOT linked into `${APP_NAME}` (`neo/CMakeLists.txt:1439`)**, and `SX_EVENT_SLEEP`/`WAKE` are enum-only (`SinkX_records.h:168-169`).
- **NOT yet merged onto `b6b8836d`:**
  - `WP-U0` anim + skin census (`AnimCensus.h`, `skinCensus` — `1b4fb431` on `origin/cacked_skinning`; `tr_trace.cpp:595-743` is already live), `WP-F1` (`poseVersion` + serial callback pre-pass), `WP-SK3` `Simd_AVX2`, `WP-SK1`/`WP-SK2`, `WP-CQ1`/`WP-CQ3`–`WP-CQ6`, `WP-SL0`–`WP-SL6`, `WP-EC1`–`WP-EC3`, and the `idSinkXWorld` facade + moveable switchover.
- **Live defects & traps confirmed on `b6b8836d`:**
  1. `SetObstacleState` polarity is inverted + skips `TFL_INVALID` before checking `enable` + `RemoveObstacle` shifts handles + multi-AAS handle desync (`AAS_routing.cpp:729-832`, `Game_local_world.cpp:586-620`); `disableCount` is `uint8` (wraps 255→0); `RemoveRoutingCacheUsingArea()` nukes global `DeletePortalCache()` + `FlushFlowFields()`, and `DisableArea()` nukes `FlushWallCache()`.
  2. `idAASRouter` switches off globally if `obstacleList.Num() > 0` or any non-`.rtd` area is disabled (`AAS_routing.cpp:1366`, `AAS_router.cpp:208-213`), and `.nlw4` staleness checks only mtime (`AAS_router.cpp:311-315`).
  3. `idClass::~idClass()` (`Class.cpp:374`) calls `idEvent::CancelEvents(this)` unconditionally, scanning 100% of both event queues for >95% objects with 0 events; `ResetMapStats` (`Event.cpp:1044-1056`) & `CancelQueuedEvents` (`:1010-1022`) also walk `eventNode`/`EventQueue` directly.
  4. `AASBuild_file.cpp:34-58` still hardcodes `VERTEX_HASH_SIZE = 4,096` and `EDGE_HASH_SIZE = 16,384` (quadratic chains on 64k maps); `neo/tools/compilers/main.cpp:628` still has the 1-line Win64 QPC bug.
  5. `idRenderEntityLocal` is **`>= 936 B`** (~15 cache lines) and `areaReference_t` is **`56 B`** (linked at **tail**, FIFO oldest-first, `RenderWorld.cpp:2364-2369`, growing to `64 B` with `packSlot`); `R_AddSingleLight` makes up to 5 virtual calls on `idRenderModel*`; `R_AddSingleModel` (`tr_frontend_addmodels.cpp:833-916`) linearly scans all `viewLights` (where `static_assert(sizeof(viewLight_t) == 1264)` at `RenderCommon.h:578`); `Passes/SsrRtPass_frontend.cpp:1574-1661` adds a 4th `area->entityRefs` walk.

---

## 2. Complete 10-Package Index (`WP-AD0`–`WP-AD9`)

| Pkg | Phase / Lane | Title | Depends On | Activation / Default | Save / Format Impact | Spec |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`WP-AD0`** | 0 (Gate) | Telemetry Censuses (Thread-Safe `r_frontendCensus`, `g_eventCensus`, `AASFile.cpp` `aasLoadCensus`, `om64k` Probes), `clipCensus` Cmd Reg, Split Anim/Skin `WP-U0` Port & `AASBuild_file.cpp` 64k Hash Scale Fix | Nothing (**Ship 1st**) | Censuses default `0`; hash fix always-on | **Zero** (`0` save, `0` `.aas` output diff) | [WP-AD0.md](packages/WP-AD0.md) |
| **`WP-AD1`** | 1A (Events) | Event Queue Binary Min-Heap `(time, seq)` & `idClass` Intrusive Per-Object Chain (`80 B` `idEvent` w/ `heapPos=-1` default init, `ResetMapStats` latch, `32 KB` `Save()` sort, DoD #3) | `WP-AD0` (`g_eventCensus`) | `g_eventHeap 0 -> 1` (latched empty) | **Zero** (`Save` sorts by `(time, seq)`, bit-identical `.save`) | [WP-AD1.md](packages/WP-AD1.md) |
| **`WP-AD2`** | 1B (Renderer) | Renderer Front-End DoD (Exact `64 B` Cull Hot Row `uint32 flags`, Forward `uint32 areaEntities[]`, `SsrRtPass_frontend.cpp`, Two-Lane `REGISTER_PARALLEL_JOB`, `viewDef_t` `contactedLights`, `+0 B` `uint32 poseSortKey` Bucket B) | `WP-AD0` (`r_frontendCensus`); Sub-phase B2 after `WP-F1` | `r_areaEntityPack 0 -> 1`; `r_poseBatchSort 0 -> 1` (unconditional in Sub-phase B2, `OD-3`) | **Zero** (transient renderer state) | [WP-AD2.md](packages/WP-AD2.md) |
| **`WP-AD3`** | 1D-1 (AAS DoD) | Immutable Flat CSR/SoA `idReachability` (`16 B` `reachHot` + `16 B` `revReachHot`, 52 Walkers, Compiler Linked-List Dual-Rep + `FlattenReachabilities()`, Pre-AD4 `reachDisableCount[]`, Updated `MemorySize()`) | `WP-AD0` (`aasLoadCensus`) | `aas_flatReach 0 -> 1` after Gate AAS-A | **Zero** (`0` save/wire; reads stock `.aas`) | [WP-AD3.md](packages/WP-AD3.md) |
| **`WP-AD4`** | 1D-2 (Obstacles) | Stock Obstacle Fixes, Per-Owner `(entity+spawnId, channel)` Sets + Destructor Teardown, Nestable `scopedAASBatch_t`, Monotonic `globalEpoch` Flow Rev, Consult-10 `idAASRouter` (`EDGE_USE_STOCK = nl::NONE - 1`), `E-OMW-29`/`18`/`P2b-5`/`M5` | `WP-AD3` | `aas_obstacleFix 0 -> 1`, `ai_flowFieldOriginFree 1` | **Zero** (`ED4`, runtime derived columns) | [WP-AD4.md](packages/WP-AD4.md) |
| **`WP-AD5`** | 1D-3 (Settle) | Settle-Triggered Two-Tier Dynamic Obstacle Overlay (`Rest()`/`Activate()`/`SetOrigin()` Hooks, `IsAtRest() && time - GetRestStartTime() >= ms`, State-Based Drain at `Game_local_frame.cpp:1237`), Dynamic 64u Prop Grid, `TraceBounds` Arch Guard & `E-R77-3` Fix | `WP-AD4` (plus `om64k` Tier-2B probe) | `ai_avoidStaticProps 0 -> 1`, `ai_lightPropWalkthrough 0 -> 1`, `ai_dynObstacles 0 -> 1` | **Zero** (`ED4`, unified `RebuildObstacleOverlay()`) | [WP-AD5.md](packages/WP-AD5.md) |
| **`WP-AD6`** | 1D-4 (AI Toolkit) | General AI Navigation Toolkit: Exact-Origin AAS Area Memo (512-Slot ~`22 KB` Shared Hash Cache, `SE12.25`), 32-Bit Unreachable Rejection (`C2`, Exact Directed Rule & `!aas_runtimeFixes` Guard), History N-Grams (`C1`, `24 B` / `48 KB`, 8 `AAS_vis.cpp` Sites) | `WP-AD4` (`areaStateRev`, `portalGraphRev`) | `aas_unreachableReject 1`, `ai_cacheCurrentArea 1`, `ai_tacticalNgram 0 -> 1` | **Zero** (`ED4`, cleared on map/save transitions) | [WP-AD6.md](packages/WP-AD6.md) |
| **`WP-AD7`** | 2A (Binary AAS) | Zero-Copy Normalized Flat Global `.baas` v1 (`MP-E4c`, `CRC@12` + `sectionsCRC32` + `propBakeCRC`, Dropped `RVOF`/`RREV`, 64-Bit FNV-1a), `RTG2`/`"stamp"` (`rd_native.h` `rtdContentHash64`), `Prefetch_Take` Fixes & `nlw5` (`oob,farb<=13`, `iob<=24`, `NL_FORMAT`) | `WP-AD3`, `WP-AD4`, `WP-AD6` (`SCC1`); aligns with `WP-CQ6` | `aas_writeBinary 1`, `aas_loadBinary 1`; `aas_router 1` after Gate AAS-C | **New optional `.baas` / `nlw5` sidecar** (`0` save bump; ASCII fallback intact) | [WP-AD7.md](packages/WP-AD7.md) |
| **`WP-AD8`** | 2B (Sharelock) | Sharelocking (`WP-SL0`–`WP-SL6`) & Map-Key Skip-In-Place Static-Props-as-Rows (`staticPropTable_t` w/ World-Owned `idClipModel` `id = row + 1`, `0 B` `contactInfo_t` Growth, `MapInlineEligible`, Split `LoadMap`/Link Lifecycle, `propBakeCRC`, `>=48u` Concave Guard) | `WP-CQ2`, `WP-AD2`, `WP-AD5`, `WP-AD7`, `WP-CQ6`, `WP-SL0`–`SL6`, `WP-EC1`–`EC3` | Map-key driven (`InitFromNewMap` SP override `g_staticPropRows`; save refused if mismatched); `aas_propBakeMinRadius 48.0` | **Zero save schema bump** (`contactInfo_t` untouched; peer-symmetric skip-in-place) | [WP-AD8.md](packages/WP-AD8.md) |
| **`WP-AD9`** | 3 (SinkX/Scale) | `idSinkXWorld` `SX_EVENT_SLEEP`/`WAKE` Switchover (`reportedAsleep` Bitset + Delta `eventsDropped` + `sxStatus_t GetBodyOwner`), Conditional `.baas` v2 Global-ID LRU Paging (`OD-8` `> 1.5 GB` Gate), & 300-AI / 64k Acceptance (`MP-E1` + `WP-SK1`/`SK2`) | `idSinkXWorld` facade linked + moveables on SinkX, `WP-AD1`, `WP-AD5`, `WP-AD7`, `WP-AD8` | `aas_streamChunks 0` (conditional on `OD-8`), `aas_streamRadius 8192.0` | **Zero fields in `WP-AD9`** (any `BUILD_NUMBER` bump `1436->1437` belongs to SinkX switchover PR) | [WP-AD9.md](packages/WP-AD9.md) |

---

## 3. Master Dependency & Phased Execution DAG

*(No cycles: `WP-AD4`'s `LocalDetour` works standalone and accepts an optional C2/ALT callback hook registered by `WP-AD6`; `WP-AD9` explicitly depends on `idSinkXWorld` being implemented, linked into `${APP_NAME}`, and running moveables.)*

```mermaid
flowchart TD
    subgraph P0["Phase 0: Zero-Risk Censuses & Compiler Hash Fix (0 Behavior Change)"]
        AD0["WP-AD0: clipCensus Cmds + Split Anim/Skin WP-U0 Port\n+ Thread-Safe r_frontendCensus + g_eventCensus + aasLoadCensus\n+ om64k Probe + AASBuild_file Hash Scale + Win64 QPC Fix"]
    end

    subgraph P1["Phase 1: Zero-Save-Diff OOP Caps (0 BUILD_NUMBER Bump — Parallel Lanes)"]
        AD1["Lane 1A — WP-AD1:\nEvent Binary Min-Heap + ResetMapStats Latch\n+ idClass Intrusive Chain (32 KB Save Sort)"]
        WF1["Sibling — WP-F1 + WP-SK3 AVX2\n+ WP-CQ1/3/4/5"]
        AD2["Lane 1B — WP-AD2:\n64 B Cull Hot Row (uint32 flags) + Forward areaEntities[]\n+ SsrRtPass_frontend + viewDef contactedLights + uint32 poseSortKey"]
        AD3["Lane 1D-1 — WP-AD3:\nImmutable Flat SoA (52 Walkers + Compiler Dual-Rep)\n+ Pre-AD4 reachDisableCount[] + Updated MemorySize()"]
        AD4["Lane 1D-2 — WP-AD4:\nPer-Owner (ent+spawnId, chan) Sets + Nestable Batch\n+ Monotonic globalEpoch Flow + Consult-10 (EDGE_USE_STOCK=NONE-1)"]
        AD5["Lane 1D-3 — WP-AD5:\nRest/Activate/SetOrigin Hooks + IsAtRest Dwell\n+ Drain @ Game_local_frame:1237 + TraceBounds Arch Guard"]
        AD6["Lane 1D-4 — WP-AD6:\n512-Slot (~22 KB) Exact Area Memo + Exact Directed C2\n+ 24 B C1 N-Grams + 8 AAS_vis.cpp Sites"]
    end

    subgraph P2["Phase 2: Single Coordinated Disk/Compile Wave (0 Save Bump)"]
        CQ6["Sibling — WP-CQ6:\nCMBF v2 .cm / CMBM v2 .bcmodel"]
        AD7["Lane 2A — WP-AD7:\n0 MB NormalizeToReloadedState .baas v1 (Drop RVOF/RREV)\n+ FNV64 + RTG2/stamp + Prefetch Fixes + nlw5 (iob<=24)"]
        SL["Sibling — WP-SL0..SL6 & WP-EC1..EC3:\nBrush Sharelocks + Editor Compile IPC"]
        AD8["Lane 2B — WP-AD8:\nMap-Key Skip-In-Place staticPropTable (World idClipModel id=row+1)\n+ MapInlineEligible + >=48u Concave Guard + propBakeCRC"]
    end

    subgraph P3["Phase 3: SinkX Facade & 64k / 300-AI Scale"]
        SXF["Prereq — idSinkXWorld Facade Linked + Moveables\n(sxStatus_t GetBodyOwner + reportedAsleep + Delta eventsDropped)"]
        AD9["WP-AD9: SinkX SX_EVENT_SLEEP Switchover\n+ Conditional .baas v2 LRU Paging (OD-8 >1.5 GB Gate)\n+ MP-E1 300-AI / WP-SK1-SK2 Acceptance"]
    end

    AD0 --> AD1
    AD0 --> WF1
    AD0 --> AD2
    AD0 --> AD3
    WF1 --> AD2
    AD3 --> AD4
    AD4 --> AD5
    AD4 --> AD6
    AD3 --> AD7
    AD4 --> AD7
    AD6 --> AD7
    CQ6 --> AD7
    CQ6 --> SL
    AD2 --> AD8
    AD5 --> AD8
    AD7 --> AD8
    SL --> AD8
    SXF --> AD9
    AD1 --> AD9
    AD5 --> AD9
    AD7 --> AD9
    AD8 --> AD9
```

---

## 4. The Four Cross-Format Force Multipliers

1. **Shared `.proc` Portal Area Backbone (`0..numPortalAreas-1`) + Exact-Origin AAS Memo:** Preserved untouched by `WP-SL3` and shared across Renderer `portalAreas[a]` (`WP-AD2`), `idPVS` bounds-area sets, and `snd_emitter.cpp` emitter rooms, paired with `WP-AD6`'s exact-origin 512-slot (~22 KB) AAS area memo eliminating 60–85% of redundant `PointReachableAreaNum` walks without unsound AABB approximations.
2. **Map-Key Skip-In-Place Entity-Free Static Props (`WP-SL5` + `WP-AD8` + `WP-CQ2` + `.baas` `'PROP'` + `WP-AD5` Dynamic 64u Grid):** Eligible inlined solid static props skipped in-place identically on host and clients feed Renderer Light Static Job Lane (`WP-AD2`), world-owned `idClipModel` (`entity = gameLocal.world`, `id = row + 1`, `~264 B/prop` total, zero `contactInfo_t` changes, zero `Clip.h:40` joint collision!), compile-time CM convex AAS brush baking (`>= 48u` with concave guard + `propBakeCRC`), full-planner `.baas` `'PROP'` CSR (`< 48u` via `maxDynamic`), and flow-follower `PropRepulsion` (`aiPropGridCells[]`).
3. **Immutable Flat SoA (`WP-AD3`) ↔ Zero-Copy Normalized Flat `.baas` v1 (`WP-AD7`) ↔ `idAASRouter` ↔ Scoped `disabledReachBits[]` (`WP-AD4`):** `.baas` v1 mirrors `WP-CQ6`'s `geometryCRC @ 12` & trailing FourCC directory, uses `0 MB` `NormalizeToReloadedState()`, drops `RVOF`/`RREV` on disk (~25–46 MB saved, rebuilt in `< 8 ms`), bulk-loads straight into `reachHot[]`/`reachCold[]` (**555 MB ASCII tens of seconds → `< 0.5 s`**), streams 4 reverse reaches per cache line in Dijkstra floods, and keeps `idAASRouter` active across unaffected routes during dynamic barricades.
4. **`idSinkXWorld` `SX_EVENT_SLEEP`/`WAKE` (`WP-AD9`) ↔ Tic-Boundary Batching (Bypassing `idEvent`):** Once the `idSinkXWorld` facade is linked and moveables switch over, draining persistent `reportedAsleep` sleep/wake events straight into `DrainDynamicObstacleQueue()` at `Game_local_frame.cpp:1238` avoids flooding `WP-AD1`'s `EventPool` during explosion settles and collapses all updates into at most 1 `clusterRev[c]++` per touched cluster per tic.

---

## 5. Complete Conflict-Free CVar & Command Registry

*(All proposed names verified against `join-91m` @ `b6b8836d` — **0 collisions**; `ai_cacheAreaMoveDist` dropped in Revision 3 as redundant with `PointReachableAreaNum`'s initial `PointAreaNum` walk.)*

| CVar / Command | Pkg | Flags / Definition Site | Initial → Target Default | Purpose |
| :--- | :--- | :--- | :--- | :--- |
| `r_frontendCensus` | `WP-AD0` | `CVAR_RENDERER \| CVAR_BOOL` (`extern` `RenderCommon.h:1980`) | `0` | Thread-safe zero-alloc frontend cull/light/model-job telemetry |
| `g_eventCensus` | `WP-AD0` | `CVAR_GAME \| CVAR_BOOL` | `0` | `Schedule`/`CancelEvents`/`ServiceEvents` walk telemetry |
| `aasLoadCensus` | `WP-AD0` | `CVAR_SYSTEM \| CVAR_BOOL` (**defined in `AASFile.cpp`**, NOT `SysCvar.cpp`!) | `0` | AAS load/parse/link/traveltime/obstacle-cost/free timers & bytes |
| `clipCensus` / `clipTraceTest` / `clipSectorTest` | `WP-AD0` | `SysCmds_tests.cpp` / `SysCmds.cpp:2173-2177` | commands | Register missing console commands for live `idClip` telemetry |
| `g_eventHeap` | `WP-AD1` | `CVAR_GAME \| CVAR_BOOL` | `0` → `1` (latched empty) | Binary min-heap + `idClass` per-object event chain (`0` = stock) |
| `g_eventHeapVerify` | `WP-AD1` | `CVAR_GAME \| CVAR_BOOL` | `0` (latched w/ heap) | Dual-run parity check vs stock linked-list queue |
| `r_areaEntityPack` | `WP-AD2` | `CVAR_RENDERER \| CVAR_BOOL` | `0` → `1` | `64 B` cull hot row (`uint32 flags`) + forward `uint32 areaEntities[]` |
| `r_areaEntityVerify` | `WP-AD2` | `CVAR_RENDERER \| CVAR_BOOL` | `0` | Dual-walk verification (`viewEntities`, shadow order, `SsrRtPass`, counters) |
| `r_modelJobBatchSize` | `WP-AD2` | `CVAR_RENDERER \| CVAR_INTEGER` | `16` (`0` = stock 1/job) | Light static lane entities per `R_AddModelBatch` job |
| `r_poseBatchSort` | `WP-AD2` | `CVAR_RENDERER \| CVAR_BOOL` | `0` → `1` (`OD-3`, unconditional in Sub-phase B2 after Gate AD2-3) | Group-serial Bucket B parallel `CreateFrame` dispatch via `uint32 poseSortKey` |
| `aas_flatReach` | `WP-AD3` | `CVAR_SYSTEM \| CVAR_BOOL \| CVAR_INIT` | `0` → `1` | Immutable flat CSR/SoA `reachHot` + `revReachHot` (`0` = stock) |
| `aas_flatReachVerify` | `WP-AD3` | `CVAR_SYSTEM \| CVAR_BOOL` | `0` | Dual-resident parity check (reaches, travel times, router, obstacles, queries) |
| `aas_routerLazyStock` | `WP-AD3` | `CVAR_GAME \| CVAR_BOOL` | `1` | Split eager checks/portal times from `mutable` lazy `areaTravelTimes` fill |
| `aas_obstacleFix` | `WP-AD4` | `CVAR_GAME \| CVAR_BOOL` | `0` → `1` | Polarity fix, generational handles, per-owner sets, `globalEpoch` flow, Consult-10 router, `E-OMW-29` |
| `aas_strictSettings` | `WP-AD4` | `CVAR_SYSTEM \| CVAR_BOOL` | `0` | `0` = dev warning on `aas.def` mismatch (`OD-1`); `1` = hard error |
| `aas_routerDetourExpansions` | `WP-AD4` | `CVAR_GAME \| CVAR_INTEGER` | `512` (`0..8192`) | Max area expansions for `LocalDetour` before `EDGE_USE_STOCK = nl::NONE - 1` |
| `ai_flowFieldOriginFree` | `WP-AD4` | `CVAR_GAME \| CVAR_BOOL` | `1` | Fix `M5`: pass `AreaCenter(areaNum)` in `FlowFieldExit` |
| `ai_dynObstacles` | `WP-AD5` | `CVAR_GAME \| CVAR_BOOL` | `0` → `1` | Master switch for settle-triggered Tier 2A/2B dynamic overlay |
| `ai_dynObsSettleMs` | `WP-AD5` | `CVAR_GAME \| CVAR_INTEGER` | `250` (`0..5000`) | Sleep dwell hysteresis in ms (`IsAtRest() && time - GetRestStartTime() >= ms`) |
| `ai_dynObsBudgetPerTic` | `WP-AD5` | `CVAR_GAME \| CVAR_INTEGER` | `8` (`1..64`) | Max Tier-2B AAS mutations drained per tic boundary |
| `ai_lightPropMass` | `WP-AD5` | `CVAR_GAME \| CVAR_FLOAT` | `40.0` | Tier 1 light kickable/walk-through mass ceiling (`SE11.17`) |
| `ai_heavyPropMass` | `WP-AD5` | `CVAR_GAME \| CVAR_FLOAT` | `200.0` | Tier 2B AAS-blocker mass threshold |
| `ai_lightPropWalkthrough` | `WP-AD5` | `CVAR_GAME \| CVAR_BOOL` | `0` → `1` | Skip Tier 1 light props in `GetObstacles` (gated rollout) |
| `ai_avoidStaticProps` | `WP-AD5` | `CVAR_GAME \| CVAR_BOOL` | `0` → `1` | Dynamically sized persistent 64u prop grid + `PropRepulsion` (`E-R77-3`) |
| `ai_blockedFailSafeNoEnemy` | `WP-AD5` | `CVAR_GAME \| CVAR_BOOL` | `0` → `1` | Stall escape + C++ avoidance force for non-enemy move orders (`E-R77-3`) |
| `ai_cacheCurrentArea` | `WP-AD6` | `CVAR_GAME \| CVAR_BOOL` | `0` → `1` | Exact bitwise-origin AAS area memo (`80 B/AI` + 512-slot ~`22 KB` shared hash cache) |
| `ai_cacheCurrentAreaVerify` | `WP-AD6` | `CVAR_GAME \| CVAR_BOOL` | `0` | Compare every C3 memo hit against live `PointReachableAreaNum` |
| `aas_unreachableReject` | `WP-AD6` | `CVAR_GAME \| CVAR_BOOL` (`static` in `AAS_routing.cpp`) | `0` → `1` | 32-bit exact directed static component/SCC + `portalGraphRev` dynamic rejection |
| `aas_unreachableRejectVerify` | `WP-AD6` | `CVAR_GAME \| CVAR_BOOL` (`static` in `AAS_routing.cpp`) | `0` | Run stock routing on every rejection; assert 0 false negatives |
| `ai_tacticalNgram` | `WP-AD6` | `CVAR_GAME \| CVAR_BOOL` | `0` → `1` | Enable `idAITacticalNgram` cluster-transition predictor (`24 B` / `48 KB` table) |
| `ai_tacticalNgramHalfLifeSec` | `WP-AD6` | `CVAR_GAME \| CVAR_INTEGER` | `60` (`5..600`) | Deterministic integer Q16.16 half-life for N-gram weights |
| `ai_tacticalNgramVerify` | `WP-AD6` | `CVAR_GAME \| CVAR_BOOL` | `0` | Verify `sum(P) == 1.0`, zero routing mutation, determinism |
| `aas_writeBinary` / `aas_writeText` | `WP-AD7` | `CVAR_TOOL \| CVAR_BOOL` | `1` / `1` | `rbdmap` writes normalized flat `.baas` v1 alongside optional ASCII `.aas` |
| `aas_loadBinary` / `aas_baasVerify` | `WP-AD7` | `CVAR_SYSTEM \| CVAR_BOOL` | `1` / `0` | Prefer `.baas` on load / verify `NormalizeToReloadedState()` vs fresh disk `Load()` |
| `aas_routerFormatVersion` | `WP-AD7` | `CVAR_TOOL \| CVAR_INTEGER` | `0` (`0`=auto `4`/`5`, via `NL_FORMAT`) | Passed as `NL_FORMAT` env var to standalone `aasrouterbake` (`4` or `5`) |
| `aasDumpText` / `aasVerifyBinary` | `WP-AD7` | `CMD_FL_SYSTEM \| CMD_FL_TOOL` | commands | Export `.baas` to byte-identical ASCII `.aas` (descending `number`) / verify vs ASCII |
| `aas_propBakeMinRadius` | `WP-AD8` | `CVAR_TOOL \| CVAR_FLOAT` | `48.0` | Horizontal radius split: `>=` CM brush bake (w/ concave guard), `<` `.baas` `'PROP'` |
| `g_staticPropRows` | `WP-AD8` | `CVAR_GAME \| CVAR_INTEGER \| CVAR_INIT` | Map-key driven (SP `InitFromNewMap` override; save refused on mismatch) | Load map-key-marked inlined solid static mesh props as `staticPropTable_t` rows |
| `aas_streamChunks` | `WP-AD9` | `CVAR_SYSTEM \| CVAR_BOOL` | `0` (**conditional on `OD-8` `> 1.5 GB` gate**) | Global-ID 64 KB LRU cold-page streaming (`faces+edges+verts+PROP`; `reachPts[]` resident) |
| `aas_streamRadius` | `WP-AD9` | `CVAR_SYSTEM \| CVAR_FLOAT` | `8192.0` (max w/ awake AI horizon) | Active horizon pinning streamed `.baas` v2 cold pages (only if `OD-8` triggers) |

---

## 6. Memory, CPU & Load-Time Budget Summary (120 Hz / 8.33 ms Tic, 32,768 Entities, 16 GB RAM / 8 GB VRAM)

*(Figures below are engineering estimates from verified `b6b8836d` struct layouts; all runtime timings must be measured via `WP-AD0` censuses before/after flipping defaults.)*

| Subsystem / Package | CPU Impact | Steady-State RAM (Verified Scale) | Scaling / Notes |
| :--- | :--- | :--- | :--- |
| **`WP-AD1` Event Heap** | `~idClass()` `O(Q) → O(1)`; `< 40 ns` schedule/cancel | **`+512 KB`** (`2 × 16,384 × 16 B` heaps) + **`+8 B/idEvent`** (`80 B` total) | `32 KB` `Save()` sort buffer; zero cascade stalls; bit-identical saves |
| **`WP-AD2` Renderer Front End** | Cuts virtual calls (`5→0`), job count (`10–20×`), `O(V_e * V_l)` scan | **`64 B` exact × `entityDefs`** (`~4.0 MB` @ 65,536 defs) + `areaReference_t` `56→64 B` + `uint32` area packs | `+0 B` on `renderEntity_t` (`uint32 poseSortKey`); `sizeof(viewLight_t) == 1264` preserved |
| **`WP-AD3` Flat SoA + `revReachHot`** | Sequential 4-edge/line reverse flood; `GetAreaReachability` `O(k)→O(1)` | **330k/2.26M:** `147 MB` vs `265 MB` (**`-118 MB`**); **`om64k` (2.91M):** `189 MB` vs `341 MB` (**`-152 MB`**); **650k/6M:** `389 MB` vs `704 MB` (**`-315 MB`**); extra `-200–320 MB` w/ lazy travel-time fill | `4.5M–12M` heap allocs → `6` flat reach arrays (`~10` total); `MemorySize()` updated |
| **`WP-AD4` Scoped Obstacles + Router** | Target `< 0.05 ms` toggle (measure `om64k` first!); `< 0.2 µs` clear router hit | **40k/160k:** `~0.6 MB` / AAS; **2.91M–6.0M (`om64k`–650k):** **`~18–37 MB`** / AAS (`reachDisableCount` `uint16` + `disabledReachBits` + `reachTravelTimeOffset`) + `~200 KB`/profile | Monotonic `globalEpoch` flow rev (`0 B/area` bloat); `EDGE_USE_STOCK = nl::NONE - 1` |
| **`WP-AD5` Settle Overlay + Dynamic 64u Grid** | `0.00 ms` steady state; `< 0.15 ms` burst drain; target `< 0.06 ms` `PropRepulsion` | **`2.0 MB`** `obsTrack[32768]` (`64 B × 32,768`) + dynamically sized prop grid (`~110 B/prop` + cell nodes: `~1.1 MB` @ 10k props) | Fixes `E-R77-3` (`11/64 → 0/64` stalled imps); zero overflow on 10k–16k prop maps |
| **`WP-AD6` AI Toolkit (C1 + C2 + C3)** | Target net **`-0.35` to `-0.80 ms/tic`** @ 166 AI (C3 exact memo saves 60–85% walks; C1 `< 0.01 ms`; C2 `< 0.02 µs`) | **`~48 KB`** table / `~64 KB` total (C1, `24 B` entries) + **`~480 KB` @ 40k / `~4 MB` @ 330k** (`uint32` C2 IDs, 2 profiles) + **`80 B/AI` + `~22 KB`** 512-slot shared hash cache (C3) | Eliminated 2.5 MiB thrashing `actorAreaMemo`; exact bitwise-origin default |
| **`WP-AD7` Normalized Flat `.baas` v1 + `nlw5`** | Load time: **555 MB ASCII tens of seconds → `< 0.5 s`** (`~130–160 MB` `.baas`; `< 8 ms` reverse CSR rebuild); FNV-1a `0 ms` on `.baas` load / `~0.1 s` compile/fallback | `0 B` net overhead (complete unstreamed `.baas` v1 is `~288 MB` on `om64k` / `~584 MB` on `650k`); **dropping `RVOF`/`RREV` saves 25–46 MB on disk** | `0 MB` `NormalizeToReloadedState()`; closes stale `.nlw4`/`.nld4` & `Prefetch_Take` bugs |
| **`WP-AD8` Map-Key `staticPropTable_t`** | `0 µs` entity-pass cost for static props | **`~264 B/prop`** total (`168 B` world-owned `idClipModel` + `96 B` leaf link/pack; `5.25 MB` table @ 32k props) vs `~1.3+ KB` `idStaticEntity` (**~80% reduction**) | `0 B` growth on `contactInfo_t`/`trace_t`; MP, `WorldStore`, & save deterministic |

---

## 7. Merge-Conflict-Free File Ownership & Sequencing Matrix

| Hot File(s) in `rbdoom-j91m` | Primary Owner | Strict Sequencing / Coordination Rule |
| :--- | :--- | :--- |
| `neo/tools/compilers/aas/AASBuild_file.cpp`, `neo/tools/compilers/main.cpp`, `SysCmds_tests.cpp`, `Anim_Animator.cpp`, `Anim_Channel.cpp`, `RenderBackend_skincensus.cpp`, `RenderBackend_NVRHI.cpp` | **`WP-AD0`** | Land censuses, `clipCensus` commands, Win64 QPC fix, and hash scale + `ResizeIndex` first (with `#if !defined(DMAP)` in `Anim.cpp` and CMake reconfigure). |
| `neo/d3xp/gamesys/Event.h/.cpp`, `Class.h/.cpp` | **`WP-AD1`** | Completely isolated; port `ResetMapStats` (w/ latch), `CancelQueuedEvents`, `ClearEventList`, `ListEvents`, `Alloc`, `Save`/`Restore`, `idClass` copy ctor + `operator=`. |
| `neo/renderer/RenderCommon.h`, `RenderWorld_local.h`, `RenderWorld_defs.cpp`, `RenderWorld_load.cpp`, `RenderWorld_portals.cpp`, `tr_frontend_addlights.cpp`, `Passes/SsrRtPass_frontend.cpp` | **`WP-AD2`** | `WP-F1` adds `uint32 lastPoseVersion` on `idRenderEntityLocal`; `WP-AD2` adds `64 B` cull hot array, POD `uint32` area packs, and `AddWorldModelEntities`/`FreeDefs`/`R_SetEntityDefViewEntity` hooks. |
| `neo/renderer/tr_frontend_addmodels.cpp` | **`WP-F1` THEN `WP-AD2`** | **Strict order:** land `WP-F1`'s serial callback pre-pass FIRST, then layer `WP-AD2`'s dual-return `R_EntityDefDynamicModel` sync, `viewDef_t` `contactedLights`, `REGISTER_PARALLEL_JOB` two-lane batching, and group-serial `uint32 poseSortKey` Bucket B. |
| `neo/aas/AASFile.h/.cpp`, `AASFile_local.h`, `AASFile_optimize.cpp`, `AASFile_router.h/.cpp`, `AASFileManager.cpp`, `neo/idlib/hashing/FNV64.h` | **`WP-AD3` THEN `WP-AD7`** | `WP-AD3` ports all 52 walkers (39 game + 13 compiler w/ dual-rep + `FlattenReachabilities()`), updates `MemorySize()`, and keeps reach arrays immutable; `WP-AD7` adds `NormalizeToReloadedState()`, flat `.baas` v1 I/O (dropping `RVOF`/`RREV`), `FNV64.h`, and parsed-only `contentHash64`. |
| `neo/d3xp/ai/AAS_local.h`, `AAS_routing.cpp`, `AAS_router.h/.cpp`, `AAS_pathing.cpp`, `AAS_vis.cpp`, `neo/d3xp/Mover_binary.cpp`, `Game_local_world.cpp` | **`WP-AD3` → `WP-AD4` → `WP-AD6` → `WP-AD7`** | Sequential inside Lane 1D; `WP-AD6` registers its optional C2/ALT hook into `WP-AD4`'s standalone `LocalDetour` (zero cycle) and updates all 8 `AAS_vis.cpp` sites. |
| `neo/d3xp/Game_local.h/.cpp`, `Game_local_frame.cpp`, `Game_local_spawn.cpp`, `AI_crowd.cpp`, `AI_navigation.cpp`, `AI_combat.cpp`, `AI_locomotion.cpp`, `AI_pathing.cpp`, `Player_move.cpp`, `Physics_RigidBody.cpp` | **`WP-AD5` & `WP-AD6` → `WP-AD8` → `WP-AD9`** | `WP-AD5` adds `obsTrack[32768]`, filtered `Rest`/`Activate`/`SetOrigin` hooks, dynamic 64u prop grid, and `:1237` drain; `WP-AD6` adds 512-slot C3 memo + C1 N-gram; `WP-AD8` adds `LoadMap`/`MapClear`/`BindAndLinkStaticProps` skip-in-place rows; `WP-AD9` wires `idSinkXWorld` events at `:1238`. |
| `neo/d3xp/gamesys/MapGraphDirector.cpp`, `neo/framework/Prefetch.cpp`, `neo/libs/aasrouter*` | **`WP-AD7`** | Define `.baas` vs `.aas` `WorldDigest` precedence (`a > 0` `"cm"` guard + `headerCRC32`), `LocateFile` prefetch + remove `GetFileLength` probes, `RTG2`/`"stamp"` + `nlw5` (`iob <= 24`, `NL_FORMAT`). |
| `neo/cm/CollisionModel.h`, `CollisionModel_load.cpp`, `neo/d3xp/physics/Clip.h/.cpp`, `Clip_model.cpp` | **`WP-CQ6` THEN `WP-SL4` & `WP-AD8`** | `WP-CQ6` (`CMBF` v2) lands before `WP-SL4` (`CMSH`) and `WP-AD8` (world-owned `idClipModel` `id = row + 1`, widened `idClip` gather cap, `GetModelNumVertices`/`GetModelNumPolygons`). |
| `neo/tools/compilers/aas/AASBuild.cpp` | **`WP-SL6` & `WP-AD7` & `WP-AD8`** | `WP-SL6` (`SetExpandShare(true)`), `WP-AD7` (shared `WriteAASOutputs` at `:1369` & `:1455` + `NL_FORMAT`/`nlw5`), and `WP-AD8` (`>= 48u` CM bake w/ concave guard + `'PROP'` + `propBakeCRC`). |

---

## 8. Savegame & Binary Format Version Discipline

1. **Phases 0, 1, and 2 (`WP-AD0` through `WP-AD8`): ZERO `BUILD_NUMBER` savegame bumps.** All runtime hot tables, event heap saves, dynamic obstacle overlays, persistent prop grids, N-gram tables, exact-origin memos, map-key skip-in-place static-prop rows (`contactInfo_t` untouched!), and optional `.baas`/`.bcmodel` sidecars keep `SaveGame` / `InitFromSaveGame` streams bit-identical.
2. **Phase 2 (`WP-AD7`, `WP-AD8`, `WP-CQ6`, `WP-SL4`): ONE coordinated disk/asset cache wave.** `GLMB_VERSION 109` is already live; `.bcmodel` (`CMBF` v2 + `CMSH`), flat `.baas` (`BAAS` v1 + `SCC1`/`PROP` + `propBakeCRC`, dropping `RVOF`/`RREV`), and `.nlw5` (`RTG2` + `"stamp"`, `oob,farb <= 13`, `iob <= 24`) land together with full ASCII fallback (`cm_loadBinary 0`, `aas_loadBinary 0`).
3. **Phase 3 (`WP-AD9`): ZERO save fields added by `WP-AD9` itself.** Any `BUILD_NUMBER` (`1436 -> 1437`, `neo/framework/BuildVersion.h:70`) bump belongs strictly to the prerequisite SinkX physics switchover PR (`MP-G3`/`MP-G6`) when moveables persist SinkX world state.
