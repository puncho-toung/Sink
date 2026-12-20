# `WP-U0` — Unified Telemetry, Census & Verification Framework (Phase 0 Gate)

**Track:** 0 (Shared Instrumentation & Go/No-Go Census Gate)  
**Priority / Order:** **1st (Ship & baseline BEFORE any optimization package)**  
**Combines:** `WP-CQ0` (`collision-queries-2026-12-14`) + `WP-SK0` (Skinning/Animation & Backend Telemetry)  
**Target Branch:** `work/unified-v2/rbdoom` (`UnifiedRenderer0.92`, base `daa03cbc`) — **Zero functional changes when telemetry CVars are `0`**

---

## 1. Purpose & Non-Negotiable Principles

Before changing a single hot loop across physics (`idClip`), animation (`idAnimator`), frontend (`R_AddModels` / `idRenderModelMD5` / `idRenderModelGLTF`), or GPU skinning (`RenderBackend_NVRHI` / `SsrRtPass` / `shaders/`), every cost claim must be measured against live workloads on the unified engine.

`WP-U0` delivers:
1. **Zero-allocation, `0`-overhead-when-disabled (`g_clipProfile 0`, `g_skinProfile 0`, `r_skinProfile 0`) telemetry counters** using raw `uint64` CPU ticks (`Sys_GetClockTicks()`) plus explicit lap counts and GPU timestamp queries (`SsrRtPass` + backend passes).
2. **Exact-match & lossless-quality test harnesses** (`clipTraceTest`, `clipSectorTest`, `r_traceVerify`, `cmVerifyBinary`, and skinning/RT parity assertions).
3. **Structured console census commands & compile/load baseline capture** (`clipCensus`, `skinCensus`, plus Baseline Run 1 capture of `dmap_phaseTimes` [`DP_CM_BUILD`, `DP_CM_WRITE`], `LoadCollisionModelFile` cold/warm load ms, and `<map>.cm` / `generated/<map>.bcm` disk footprint) to resolve every gated decision (`CR-1..CR-9`, `SK-1..SK-5`) and unlock `WP-CQ5`, `WP-F2.2` (`r_gltfMergeSkinnedSurfaces`), and `WP-SK2` (`r_skinCompute`).

---

## 2. CVars & Console Commands (Verified Conflict-Free)

| Name | Flags | Range / Default | File & Status | Description |
|---|---|---|---|---|
| `g_clipProfile` | `CVAR_GAME \| CVAR_INTEGER` | `0..2`, default **`0`** | [Clip.cpp:1008](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/d3xp/physics/Clip.cpp#L1008) (**PROMOTE** existing `CVAR_BOOL`) | **Do NOT add a second CVar.** Promote existing `g_clipProfile` to `INTEGER`: `0` = off, `1` = zero-alloc frame & rolling accumulators, `2` = verbose / dry-run cull & per-call breakdown. Update existing boolean read at [Clip.cpp:2377](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/d3xp/physics/Clip.cpp#L2377) to `GetInteger() > 0`. |
| `g_skinProfile` | `CVAR_GAME \| CVAR_INTEGER` | `0..2`, default **`0`** | `neo/d3xp/anim/Anim_Blend.cpp` (new) | `0` = off; `1` = zero-alloc `idAnimator::CreateFrame` & blend distribution (`backlerp == 0.0f` OR `backlerp >= 1.0f` single-frame %, joint counts, bone-matrix writes, `TraceModel`/collision skinning queries); `2` = detailed per-model breakdown. |
| `r_skinProfile` | `CVAR_RENDERER \| CVAR_INTEGER` | `0..2`, default **`0`** | `neo/renderer/RenderSystem_init.cpp` (new) | `0` = off; `1` = frontend instantiation (`instMd5`, `instGltf`, `poseVersion` hit rate, callback skips), backend skinned draws/indexes/unique-indexes/Set-0 `bindSkinnedCreated`/`jointOffsetCB` updates/`BP_*` CPU time, + `SsrRtPass` GPU timers; `2` = FNV-1a repeat-pose measurement (pre-`WP-F1` / pose-audit) + `backlerp`/vertex-weight distribution. |
| `clipCensus` | `CMD_FL_GAME` | `[reset \| N]` | [Clip.cpp](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/d3xp/physics/Clip.cpp) | Prints collision query census: query types (`Translation`, `Rotation`, `Contents`, `Contacts`, `Motion`), `cm->IsTraceModel()`, `PointContents`, dynamic vs static model splits, `ClipModel` bbox miss rate, sector visit histogram, `ModelTrace` hit/miss & surface cull rates, and **exact gross-vs-inclusive tick breakdown** (`ms`). |
| `skinCensus` | `CMD_FL_RENDERER` | `[reset \| N]` | `neo/renderer/RenderBackend.cpp` / `RenderSystem.cpp` | Prints animation (`g_skinProfile`) + frontend/backend/RT (`r_skinProfile`) snapshot: `CreateFrame` count & ticks, single-frame `backlerp == 0 || backlerp >= 1.0` ratio, `instMd5` vs `instGltf` count/ticks, repeat-pose ratio, skinned draw count & index/vertex volume across `BP_*` passes (MSAA Depth vs 1x Depth, `BP_REFRACT`, ShadowAtlas, GBuffer, Forward, Interactions, Ambient, SSR RT), Set-0 `bindSkinnedCreated`, and `SsrRtPass` animated vs static BLAS GPU timings. |

*(Every new symbol above was verified absent across `neo/` in pre-plan greps; only `g_clipProfile` already exists at [Clip.cpp:1008](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/d3xp/physics/Clip.cpp#L1008).)*

---

## 3. Core Engineering Specifications & Stage 2 Review Fixes

### 3.1 Timing Discipline: Raw `uint64` Ticks, Nesting Subtraction & Startup Warmup
1. **No floating-point accumulation in hot loops:** Accumulate `uint64` deltas from `Sys_GetClockTicks()` together with explicit `uint64` call/lap counts; convert ticks to milliseconds ONLY inside `clipCensus` / `skinCensus` print formatting via `( double )ticks * 1000.0 / clockTicksPerSecond`.
2. **Prevent nested double-counting:** Maintain a thread-local recursion stack (or explicit scope guard) in both `idClip` (`ticksQuery` vs nested child query inside `EntitiesInBounds` / recursive `Trace`) and renderer `InstantiateDynamicModel` / `R_AddModels` (`ticksInstantiate` vs child LOD/callback/callback-clear ticks) so parent exclusive vs inclusive totals never double-count nested scopes.
3. **Startup clock warmup & `win_cpu.cpp` fix:**
   - Warm `Sys_ClockTicksPerSecond()` once during engine/census initialization (`common->Init()` / first `Clip` init) so toggling `g_clipProfile 1` or `r_skinProfile 1` mid-map never incurs a lazy `Sys_Sleep(1000)` calibration stall on the first census read.
   - Fix `neo/sys/win32/win_cpu.cpp:58` tick-rate calculation/reporting discrepancy so Windows QPC / TSC tick conversion in `skinCensus` / `clipCensus` matches actual wall-clock milliseconds.

### 3.2 Disjoint Cull & Violation Bucketing (`idClip`)
- Inside `idClip` telemetry, classify every cull check cleanly into **disjoint** outcomes so tallies sum identically to query totals:
  - `cullPassed`: bounding volume intersected (query proceeds to narrowphase).
  - `cullActiveCulled`: bounding volume skipped query under `g_clipCull 1` (or sector cull).
  - `cullDryCulled`: under `g_clipCull 0 && g_clipCullVerify 0` (when `g_clipProfile >= 2`), would-have-culled shadow tally without skipping narrowphase.
  - `cullViolation`: verification mode (`g_clipCullVerify 1`) detected a bbox/sector cull that missed a genuine narrowphase hit (**must remain `0` for gate pass**).
- Never merge `cullDryCulled` into `cullActiveCulled` or `cullViolation`.

### 3.3 Renderer Frontend, Backend & `SsrRtPass` Instrumentation Fixes
1. **Split `instMd5` vs `instGltf` + Double-Buffered Backend Snapshot:**
   - Track MD5 (`idRenderModelMD5`, `DM_CONTINUOUS`) and glTF (`idRenderModelGLTF`, `DM_CACHED`) instantiation calls, vertex counts, and ticks in separate counters (`instMd5`, `instGltf`) so `WP-F1`, `WP-F2`, and `WP-CQ3` impacts per model pipeline are unambiguous.
   - Double-buffer backend counters across `NUM_FRAME_DATA = 3` ([precompiled.h:98](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/idlib/precompiled.h#L98)) via clean per-frame slot swap (`backendStats[drawListNum]` vs `publishedBackendStats`) read safely on console thread (`skinCensus`) with zero mutex contention or cross-thread torn reads.
2. **Backend Pass Coverage (`neo/renderer/RenderSystem.h:268-301` & `neo/renderer/RenderBackend.cpp`):**
   - Add **`BP_REFRACT`** to `enum backendPass_t` (currently 30 entries) and `backendPassNames[]` ([RenderBackend.cpp:158](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/RenderBackend.cpp#L158)). Call `MarkBackendPass( BP_REFRACT )` at entry to `DrawRefractPass` ([RenderBackend.cpp:12819](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/RenderBackend.cpp#L12819)).
   - Split depth-pass accounting explicitly between **MSAA Depth** (`FillDepthBufferFast` MSAA, [RenderBackend.cpp:12313](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/RenderBackend.cpp#L12313)) and **1x Depth** (`FillDepthBufferFast` 1x, [:12329](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/RenderBackend.cpp#L12329)).
   - Gate `MarkBackendPass(...)` execution on **`r_skinProfile.GetInteger() > 0 || com_concurrencyStats.GetBool()`** (today gated solely on `com_concurrencyStats`, leaving pass breakdown blind under `r_skinProfile` alone).
3. **Skinned Draw & Unique Vertex/Index Metrics (`RenderBackend_NVRHI.cpp:734-740, 884-890`):**
   - Record skinned draw calls (`skinnedDraws`), `skinIndexes`, and `uniqueSkinnedIndexes` (plus vertex count decoded from `surf->ambientCache`) **BEFORE `if ( shadowCounter )`** at [RenderBackend_NVRHI.cpp:884](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/NVRHI/RenderBackend_NVRHI.cpp#L884) so `ShadowAtlasPass` skinned draws are counted (not lost to the shadow branch!).
   - Report both total submitted `skinIndexes` across all passes and deduplicated per-frame `uniqueSkinnedIndexes` (keyed by unique `(ambientCache, indexCache)` or per-entity model surface) so `multipassFactor = skinIndexes / uniqueSkinnedIndexes` directly informs **`WP-SK2` (`r_skinCompute`)** go/no-go!
4. **`bindSkinnedCreated` Restricted to Set `i == 0`:**
   - Inside [RenderBackend_NVRHI.cpp:734-740](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/NVRHI/RenderBackend_NVRHI.cpp#L734-L740), when a binding layout is a skinned layout and `GetOrCreateBindingSet` creates/caches a binding set, increment `bindSkinnedCreated` **only when `i == 0`** (per-draw Set 0 where `t11`/`b3` live), NOT for shared Sets `1..4`.
5. **Pre-`WP-F1` Repeat-Pose Hash & `backlerp` Coverage:**
   - When `r_skinProfile.GetInteger() >= 2` (before `WP-F1` adds `poseVersion`, and as an audit mode afterward), compute a 64-bit **FNV-1a** hash (offset basis `14695981039346656037ull`, prime `1099511628211ull`) over finalized joint matrices per entity to log true **repeat-pose frame percentage** (validating `WP-F1`, `WP-CQ3`, and `WP-SK2` ROI).
   - Inside `g_skinProfile` / `r_skinProfile`, count `backlerp <= 0.0f || backlerp >= 1.0f` as single-frame copy candidates (previously `backlerp >= 1.0f` was missed in copy-path estimates) for `WP-SK3` ROI.
6. **`SsrRtPass` GPU Timers Always Armed Under `r_skinProfile > 0`:**
   - Enable `SsrRtPass` GPU timestamp zones whenever `r_skinProfile.GetInteger() > 0` (independent of HUD stats display flags).
   - **Split animated BLAS build/refit GPU timer from static BLAS GPU timer** (plus `ssr_rt_skin.cs` compute GPU time), giving isolated baseline ms for **`WP-SK1.3`** and **`WP-SK2`**.

---

## 4. Census-Gated Decision Thresholds

| Decision ID | Packages Unlocked / Tuned | Metric Reported by `WP-U0` | Action Rule |
|---|---|---|---|
| **`CR-1..CR-4`** | `WP-CQ1`, `WP-CQ2`, `WP-CQ3` | Baseline `Clip` ms/frame, sector visits/query, `ModelTrace` miss & surf-cull % | Must capture Baseline Run 1 BEFORE enabling culling/caching; Gate 0/1/4/5 require `cullViolation == 0` & `0` verify diffs. |
| **`CR-6`, `CR-8`** | `WP-CQ4`, `WP-CQ5` | `ModelTrace` vs static-geo share; multi-query contention | `WP-CQ4` proceeds on parallel collision need; `WP-CQ5` stays **gated on SinkX M5** + high narrowphase leaf % after `WP-CQ3`. |
| **`CR-9`** | `WP-CQ6` | `dmap_phaseTimes` (`DP_CM_BUILD`, `DP_CM_WRITE`), cold/warm `LoadCollisionModelFile` ms, `<map>.cm` & `generated/<map>.bcm` bytes | Captures Baseline Run 1 ASCII `.cm` compile/first-load/disk baseline prior to switching `cm_writeBinary 1` (`CMBF` v2). |
| **`SK-1`** | `WP-F1` | Repeat-pose % + `InstantiateDynamicModel` calls/frame & ms | Confirms `poseVersion` skip & parallel frontend budget. |
| **`SK-2`** | `WP-F2` | Cached v108 glTF loads & multi-material skinned glTF draw count | `GLMB_VERSION` bumped to `109`; `r_gltfMergeSkinnedSurfaces` stays `0` unless draw-count census justifies merging. |
| **`SK-3`** | `WP-SK1.1` / `WP-SK1.2` | `bindSkinnedCreated` (Set 0) & `CACHE_JOINT` MB/frame & VS time | Always justified (eliminates per-entity Set-0 churn + 256 B alignment waste); establishes `r_skinJointOffsetVersions` headroom. |
| **`SK-4`** | `WP-SK3` | `CreateFrame` ticks & `backlerp == 0 \|\| >= 1.0` single-frame % | Measures real Linux/Win64 gain of enabling SSE + AVX2/FMA vs dead `idSIMD_SSE` baseline. |
| **`SK-5`** | `WP-SK2` | `multipassFactor` (`skinIndexes / uniqueSkinnedIndexes`) + `SsrRtPass` skin/BLAS GPU ms | `r_skinCompute` stays **default `0`** until `WP-U0` proves `WP-SK1` multi-pass VS + RT skinning > compute pre-skin + `setGraphicsState`/unified-VB overhead. |

---

## 5. Verification Gates

- **Gate 0A (Zero Overhead Off):** With `g_clipProfile 0`, `g_skinProfile 0`, `r_skinProfile 0`, confirm zero heap allocations, identical visual output, and `<= 0.5%` frame-time noise vs `daa03cbc`.
- **Gate 0B (Self-Consistency):** Sum of disjoint cull buckets (`passed + activeCulled + dryCulled == totalChecks` when verify off; `violation == 0`), `BP_*` pass skinned draws sum cleanly to total backend skinned draws (including `ShadowAtlas` and `BP_REFRACT`), and toggling CVars mid-map triggers zero calibration stall or assert.
- **Gate 0C (Rollback):** Set `g_clipProfile 0`, `g_skinProfile 0`, `r_skinProfile 0`.

---

## 6. Not Verified

- Actual baseline ms numbers on target hardware/maps (pending build + run on `work/unified-v2/rbdoom`).
- Exact `win_cpu.cpp:58` QPC divisor behavior under live Windows execution (inspected visually; runtime verification happens at Gate 0B).
