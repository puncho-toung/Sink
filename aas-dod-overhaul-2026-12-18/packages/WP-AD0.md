# WP-AD0: Phase 0 Telemetry Censuses, Anim/Skin `WP-U0` Port & `AASBuild_file.cpp` 64k Hash Scale Fix

**Revision 3 (2026-12-19):** Post-Restructuring Sequential Audit (Claude Opus 5.5 + Gemini Neon double-check against `join-91m` @ `b6b8836d`, post-commits `3e694af0`, `bff69cb4`, `b6b8836d`). Incorporates earlier Fable 5.2 (`max`) amendments R1-A14 and R2-A12 plus split-file census porting, missing `clipCensus` command registration, thread-safe frontend census accumulation, `rbdmap` link safety (`#if !defined(DMAP)` + `AASFile.cpp` CVar definition), and Win64 QPC fix.

| Field | Value |
| :--- | :--- |
| **Phase / Lane** | Phase 0 — Measurement Gate & Compiler Hygiene (**Ship 1st**) |
| **Dependencies** | None |
| **Target Files (`rbdoom-j91m`)** | `neo/renderer/RenderCommon.h:1555, 1643, 1980`, `RenderWorld_portals.cpp:310`, `tr_frontend_addlights.cpp:428, 1120, 1281, 1365`, `tr_frontend_addmodels.cpp:769, 837-916, 2263, 2449, 2475, 2479`, `RenderSystem.h:268-301`, `RenderSystem_init.cpp:260, 759`, `RenderBackend.h`, `RenderBackend.cpp:534, 854, 1370, 1414-1415`, new `RenderBackend_skincensus.cpp`, `RenderBackend_NVRHI.cpp:684, 1376`, `RenderBackend_NVRHI_Caches.cpp:735`, `Passes/SsrRtPass.h:248-254`, `SsrRtPass.cpp`, `SsrRtPass_scene.cpp:1255, 1790`, `Model_md5.cpp:1556`, `Model_gltf_anim.cpp:1467`; `neo/d3xp/anim/Anim.cpp:1242`, `Anim_Animator.cpp:1385`, `Anim_Channel.cpp:877`, new `AnimCensus.h`; `neo/d3xp/gamesys/Event.cpp:515, 578, 646`, `SysCvar.cpp`, `SysCmds.cpp:2173-2177`, `SysCmds_local.h:94`, `SysCmds_tests.cpp:1090+`; `neo/aas/AASFile.cpp:720, 1094, 1141, 1319, 1351, 1497`, `AASFile_router.cpp:111, 154`; `neo/d3xp/ai/AAS_routing.cpp:181`; `neo/tools/compilers/aas/AASBuild_file.cpp:34-58, 92-118, 556-563`, `neo/tools/compilers/main.cpp:628` |
| **Save / Wire Impact** | **Zero** (`0` `BUILD_NUMBER` bump, `0` `.aas` output diff) |
| **Proposed CVars / Cmds** | `r_frontendCensus`, `g_eventCensus`, `aasLoadCensus` (all default `0`, zero alloc when `0`); register `clipCensus`, `clipTraceTest`, `clipSectorTest`; port `g_clipProfile`, `r_skinProfile`, `g_skinProfile` / `AnimCensus` |

---

## 1. Problem & Verified Baseline (`join-91m` @ `b6b8836d`)

1. **Stale renderer numbers:** The quoted R5 frontend timings (`10–27 ms` on `om32k_split_d740`) predate Join-92 Track F7 (`surfLights`), `SsrRtPass`, `join-91`, and commit `3e694af0` (which further changed renderer timings and added `BINDING_LAYOUT_GLASS_PBR_SKINNED`). Re-measuring live `join-91m` (`b6b8836d`, clean working tree) is mandatory before rewriting renderer hot paths (`WP-AD2`).
2. **Unmeasured event schedule/cancel cost:** `Event.cpp` already tracks `eventsAllocated` / `eventsHighWater` (`Event.cpp:287-290`), and `ServiceEvents` was measured small (`27.8 µs/tic` @ 300 AI), but `Schedule()` walk depth and `~idClass()` `CancelEvents()` full-queue scan cost (`Class.cpp:374`) have never been measured.
3. **`WP-U0` partial state on `b6b8836d`:**
   - **Collision methods live, console commands MISSING:** `idClip` telemetry methods already exist (`Clip.cpp:310` `g_clipProfile`, `:1936` `PrintCensus`, `:2073` `ResetCensus`, `Clip_selftest.cpp:377, :742`, `Clip_model.cpp:39`), **but** the console commands `clipCensus`, `clipTraceTest`, and `clipSectorTest` are **NOT registered** on `b6b8836d`. Port handlers to `SysCmds_tests.cpp` (after `:1090`), prototypes to `SysCmds_local.h:94`, and command registrations to `SysCmds.cpp:2173-2177` (`clipCensus` outside `#if !defined(ID_RETAIL)`, test commands inside).
   - **Still missing anim + skin census (`1b4fb431` on `origin/cacked_skinning`):** `neo/d3xp/anim/AnimCensus.h` and `skinCensus` (`r_skinProfile` / `g_skinProfile`) must be ported cleanly onto the post-split translation units (**do NOT blind-cherry-pick all of `1b4fb431`**; `tr_trace.cpp:595-743` is already live and must be dropped from the port!).
   - **Build traps when porting `1b4fb431`:**
     - `tools/compilers/CMakeLists.txt:47-49` compiles `Anim.cpp` into `rbdmap` **without** `Anim_Animator.cpp` or `Anim_Channel.cpp` -> **MUST wrap `AnimCensus` hooks in `Anim.cpp:1242` with `#if !defined( DMAP )`**.
     - `neo/CMakeLists.txt:518, 536, 881` and `tools/compilers/CMakeLists.txt:24, 27` use `file(GLOB)` **without `CONFIGURE_DEPENDS`** -> adding `AnimCensus.h` / `RenderBackend_skincensus.cpp` requires a **mandatory CMake reconfigure**.
     - `neo/tools/compilers/main.cpp:628` still contains the live 1-line Win64 QPC bug (`li.QuadPart`); port the 1-line fix here so compiler timings are accurate on Windows.
4. **Live quadratic compiler trap in `AASBuild_file.cpp:34-58`:**
   - `VERTEX_HASH_BOXSIZE (1<<6)` (`VERTEX_HASH_SIZE = 4,096`) and `EDGE_HASH_SIZE (1<<14)` (`16,384`) create 250–500 item chains on 64k maps.
   - `aas_vertexShift` (`:92-103`) is dead code (never read by `HashVec` `:111-118`); `SetupHash()` runs **before** `SetSizeEstimate()` (`:556-563`), so no brush/face size hint exists yet; `idHashIndex` reallocates every 1,024 adds (`idlib/containers/HashIndex.cpp:97-128`) unless granularity/capacity is raised.
5. **Unmeasured `om64k` obstacle & giant-cluster re-flood costs (R2-A12):** On `om64k`, an air area over `8192²` Voronoi terrain can reach `2,571` reaches (`AASFile.h:89-94`, cap `4096`), making stock `SetObstacleState` (`in × out` line tests) potentially millions of tests per settle, and cluster `1` holds 328k of 329k areas. Measuring both via a synthetic probe in Phase 0 gates `WP-AD4`/`WP-AD5` Tier-2B on `om64k` and informs whole-file vs per-area `CalculateAreaTravelTimes` fill in `WP-AD3`.

---

## 2. Concrete Design & Data Structures

### 2.1 Zero-Alloc Census Structs (Thread-Safe Where Parallelized)

- **Parallel job safety (`frontendCensus_t`):** `R_AddSingleLight` (`tr_frontend_addlights.cpp:1281, :1365`) and `R_AddSingleModel` (`tr_frontend_addmodels.cpp:2263, :2479`) execute as parallel jobs! Accumulate counters into local per-job/per-thread structs and fold into `frontendCensus_t` atomically on job exit (using compare-and-swap for `addSingleModelMaxJobTicks`). Declare `extern idCVar r_frontendCensus;` in `RenderCommon.h:1980`.
- **`aasLoadCensus` link safety:** Define `idCVar aasLoadCensus` in **`neo/aas/AASFile.cpp`** (with `extern` declarations in `AAS_routing.cpp` and `AASFile_router.cpp`), **NOT** in `SysCvar.cpp` (which is not linked into `rbdmap`).

```cpp
// Proposed: neo/renderer/RenderCommon.h (logged once/sec when r_frontendCensus 1; atomic fold from parallel jobs)
struct frontendCensus_t {
    uint64 areaEntityRefsVisited;
    uint64 areaEntitiesCulledPortal;
    uint64 areaEntitiesCulledDist;
    uint64 areaEntitiesPassed;
    uint64 addAreaViewTicks;
    uint64 lightAreaEntityProbes;
    uint64 lightTableHits;
    uint64 lightDynamicChecks;
    uint64 lightBoundsHits;
    uint64 addLightsTicks;
    uint64 vEntityViewLightScans;
    uint64 vEntityViewLightHits;
    uint64 addSingleModelJobs;
    uint64 addSingleModelSub1usCount;
    uint64 addSingleModelMaxJobTicks;   // updated via atomic CAS
    uint64 addModelsTicks;
};

// Proposed: neo/d3xp/gamesys/Event.cpp (printed via listEvents / once/sec when g_eventCensus 1)
struct eventCensus_t {
    uint64 scheduleCalls;
    uint64 scheduleWalkSteps;
    uint64 cancelCallsTotal;
    uint64 cancelCallsZeroPending;      // object had 0 events in either queue!
    uint64 cancelWalkSteps;
    uint64 cancelEventsRemoved;
    uint64 serviceDispatched;
    uint32 queueDepthSlowCur;
    uint32 queueDepthFastCur;
    uint32 queueDepthMax;
};

// Proposed: neo/aas/AASFile.cpp + neo/d3xp/ai/AAS_routing.cpp (printed at Load/Free/probe when aasLoadCensus 1)
struct aasLoadCensus_t {
    uint64 parseTotalUs;
    uint64 parseReachUs;
    uint64 linkRevReachUs;
    uint64 finishAreasUs;
    uint64 calcTravelTimesUs;
    uint64 routerMapBuildUs;
    uint64 freeAasUs;
    uint64 obstacleRegisterUs;          // R2-A12: synthetic Tier-2B probe on om64k high-degree areas
    uint64 giantClusterRefloodUs;       // R2-A12: single cluster-1 cache rebuild timing on om64k
    uint64 numAreas;
    uint64 numReach;
    uint64 reachHeapBytesEst;
    uint64 travelTimesBytes;
};
```

### 2.2 Split-File `WP-U0` Anim & Skin Port Specification
- **Anim census:** Hook `Anim_Animator.cpp:1385`, `Anim_Channel.cpp:877`, `Anim.cpp:1242` (wrapped in `#if !defined( DMAP )` for `rbdmap`!), and add `AnimCensus.h` (helper for `Anim_Channel`).
- **Skin census:**
  - **DROP `tr_trace.cpp`** (already live at `:595-743`).
  - **ADD `Passes/SsrRtPass.h:248-254`** (`SSR_RT_ZONE_BLAS_STATIC`, `SSR_RT_ZONE_BLAS_ANIM`).
  - Place skin census implementation in a new `RenderBackend_skincensus.cpp` (keeps `RenderBackend.cpp` under 3,000 lines); wire hooks in `Model_md5.cpp:1556`, `Model_gltf_anim.cpp:1467`, `RenderSystem.h`, `RenderBackend.h`, `RenderBackend.cpp:534, 854`, `RenderBackend_NVRHI.cpp:684` AND **`:1376` (`GL_BlockingSwapBuffers` -> `SkinProfilePublishCompletedFrame`)**, `RenderBackend_NVRHI_Caches.cpp:735`, `SsrRtPass.cpp`, `SsrRtPass_scene.cpp:1255, 1790`, `tr_frontend_addmodels.cpp`, and `RenderSystem_init.cpp:260, 759`.
  - Add **`BINDING_LAYOUT_GLASS_PBR_SKINNED`** (`RenderCommon.h:1643`, added in `3e694af0`) and **`BINDING_LAYOUT_POST_PROCESS_INGAME_SKINNED`** (`RenderCommon.h:1555`) to `R_IsSkinnedBindingLayout`.
  - Omit `BP_REFRACT` (`RenderSystem.h:268-301`); for MSAA depth (`RenderBackend.cpp:1370, 1414-1415`), keep the 5-line `SkinProfileRecordDepthMsaa` at `:1415` (or explicitly zero/drop the sub-split so CPU and GPU columns agree).

### 2.3 `AASBuild_file.cpp:34-58, 556-563` 64k Hash Scale Fix
- Raise `VERTEX_HASH_BOXSIZE` from `(1<<6)` to `(1<<8)` (`256 × 256 = 65,536` spatial buckets; `VERTEX_HASH_SIZE = VERTEX_HASH_BOXSIZE * VERTEX_HASH_BOXSIZE`).
- Raise `EDGE_HASH_SIZE` from `(1<<14)` to `(1<<19)` (`524,288` buckets).
- Inside `SetupHash()` (before `SetSizeEstimate()` at `:556-563`), set `aas_vertexHash.SetGranularity( 65536 )` and `aas_edgeHash.SetGranularity( 131072 )` as fallback, **AND** immediately after `SetSizeEstimate()` (`:563`), call `aas_vertexHash.ResizeIndex( file->vertices.NumAllocated() )` and `aas_edgeHash.ResizeIndex( file->edges.NumAllocated() )`.
- Verified safe: changing bucket counts cannot alter vertex welding or edge numbering (epsilon-close vertices in adjacent 4-unit cells never share a bucket at either size, and edge matching is exact). Leave dead `aas_vertexShift` (`:92-103`) untouched with zero behavior change.

---

## 3. Ordered Implementation Checklist

1. **Register missing `WP-U0` collision console commands:** Port `clipCensus`, `clipTraceTest`, and `clipSectorTest` handlers to `SysCmds_tests.cpp` (after `:1090`), prototypes to `SysCmds_local.h:94`, and registrations to `SysCmds.cpp:2173-2177` (`clipCensus` outside `#if !defined(ID_RETAIL)`, test commands inside).
2. **Port ONLY the missing anim + skin census from `1b4fb431` onto split `b6b8836d` files** per §2.2 (with `#if !defined(DMAP)` in `Anim.cpp`, new `RenderBackend_skincensus.cpp`, `GL_BlockingSwapBuffers` at `RenderBackend_NVRHI.cpp:1376`, `GLASS_PBR_SKINNED`/`POST_PROCESS_INGAME_SKINNED` layouts, `SsrRtPass.h:248-254`, dropping `tr_trace.cpp`), **re-run CMake configure** (`file(GLOB)` without `CONFIGURE_DEPENDS`), and port the 1-line Win64 QPC fix in `neo/tools/compilers/main.cpp:628`. Verify clean build of both game and `rbdmap` on Windows & Linux.
3. **Add `r_frontendCensus` (`CVAR_RENDERER | CVAR_BOOL`, default `0`, `extern` in `RenderCommon.h:1980`):** instrument `AddAreaViewEntities` (`RenderWorld_portals.cpp:310`), `R_AddSingleLight` (`tr_frontend_addlights.cpp:428, 1120, 1281, 1365`), `R_AddSingleModel` (`tr_frontend_addmodels.cpp:769, 837-916, 2263, 2479`), and `R_AddModels` (`:2449, 2475`) using per-job/per-thread accumulators folded atomically + CAS for max ticks.
4. **Add `g_eventCensus` (`CVAR_GAME | CVAR_BOOL`, default `0`):** instrument `idEvent::Schedule` (`Event.cpp:515`), `idEvent::CancelEvents` (`Event.cpp:578`), and `idEvent::ServiceEvents` (`Event.cpp:646`).
5. **Add `aasLoadCensus` (`CVAR_SYSTEM | CVAR_BOOL`, default `0`, defined in `AASFile.cpp`, NOT `SysCvar.cpp`):** instrument `Load` (`AASFile.cpp:1351`), `ParseReachabilities` (`:1094`), `LinkReversedReachability` (`:1141`), `FinishAreas` (`:1319`, called `:1497`), `~idAASFileLocal` (`:720`), `CalculateAreaTravelTimes` (`AAS_routing.cpp:181`), `idAASRouterMap::Build` (`AASFile_router.cpp:111, 154`), plus a synthetic diagnostic command measuring `SetObstacleState` line-test count/time and a single cluster-1 stock re-flood on `om64k`.
6. **Apply `AASBuild_file.cpp:34-58, 563` hash scale + `ResizeIndex` + `SetGranularity` fix:** recompile `d400`, `om32k_split_d370`, and `om64k_split_hull_seeded` and confirm SHA-256 byte-identity of all compiled `.aas*` sizes.
7. **Capture Phase 0 baseline ledger** (quiet machine, discarded warm-up, window in front, kept baseline exe, A/B order) across stock campaign, `benchmark_combat` (166 imps), `testSpawnFill` (8k–16k entities), 500-speaker map, `q21` (40k), `om32k_split_d370`/`d740` (80k), and `om64k_split_hull_seeded` (330k).

---

## 4. Go/No-Go Numeric Gates

- **`WP-AD1` (Event Heap):** Proceed if `cancelCallsZeroPending / cancelCallsTotal > 0.70` OR `scheduleWalkSteps + cancelWalkSteps > 50,000 / sec` under `testSpawnFill` / 500-speaker / combat churn.
- **`WP-AD2` (Renderer Front End):** Proceed with cull hot row + `areaEntities[]` if `addAreaViewTicks + addLightsTicks > 0.40 ms` on 8k–16k scenes; proceed with job batching + `contactedLights` if `addModelsTicks` overhead + `837-916` scan `> 0.30 ms`; Bucket B pose sort ships unconditionally in `WP-AD2` Sub-phase B2 (per settled `OD-3`), with `AnimCensus` capturing before/after `CreateFrame` timings.
- **`WP-AD3` (Travel-Time Fill Granularity):** Use `calcTravelTimesUs` from `aasLoadCensus` to choose whole-file vs per-area lazy fill.
- **`WP-AD4` / `WP-AD5` (Tier-2B on `om64k`):** Use `obstacleRegisterUs` and `giantClusterRefloodUs` to decide whether `om64k` requires `aas_router 1` (plus endpoint AABB pre-filter in `SetObstacleState`) before enabling Tier-2B obstacles on giant-cluster maps.

---

## 5. Verification & Acceptance Gates

- **Gate AD0-1 (Zero-Overhead Parity):** With all census CVars at `0`, Release frame/tic times match baseline `b6b8836d` within noise (`<= 1%`), `0` extra allocations, both game and `rbdmap` link cleanly on Windows & Linux.
- **Gate AD0-2 (`AASBuild_file.cpp` Output Parity):** SHA-256 of **all** compiled `.aas*` sizes on `d400` and `om32k_split_d370` is **byte-identical** before and after the hash fix, with measured speedup in `StoreFile` including `om64k_split_hull_seeded` timing.
- **Gate AD0-3 (Baseline Ledger Complete):** Raw CSV/console dumps archived for `r_frontendCensus`, `g_eventCensus`, `aasLoadCensus`, `clipCensus` (`g_clipProfile`), `skinCensus` (`r_skinProfile`, `g_skinProfile`), and `AnimCensus`.
