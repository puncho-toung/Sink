# WP-AD2: Renderer Front-End DoD Columns, Forward `uint32 areaEntities[]`, `SsrRtPass`, Two-Lane Jobs, `contactedLights` & Group-Serial Bucket B Pose Sort (DoD #1 + #4)

**Revision 3 (2026-12-19):** Post-Restructuring Sequential Audit (Claude Opus 5.5 + Gemini Carbon double-check against `join-91m` @ `b6b8836d`). Incorporates earlier Fable 5.2 (`max`) blockers R1-B1/R1-B2 & amendments R1-A1..A4 plus compile-blocker fixes (`allowShadowInViewID` removal, `static_assert(sizeof(viewLight_t) == 1264)` side table on `viewDef_t`, `uint32 poseSortKey` avoiding `renderEntity_t` `memcmp` padding), exact `64 B` manually 64-B-aligned `renderEntityCullHot_t` (`uint32 flags`), `AddWorldModelEntities`/`FreeDefs`/`R_SetEntityDefViewEntity`/`REGISTER_PARALLEL_JOB` hooks, exact `cullMode >= 2` portal plane math, and `SsrRtPass_frontend.cpp` split sync.

| Field | Value |
| :--- | :--- |
| **Phase / Lane** | Phase 1B — Renderer Front End (Coordinate `tr_frontend_addmodels.cpp` strictly **after** `WP-F1`) |
| **Dependencies** | `WP-AD0` (`r_frontendCensus` gate); Sub-phase B2 (job batching + `contactedLights` + Bucket B pose sort) strictly after `WP-F1` |
| **Target Files (`rbdoom-j91m`)** | `neo/renderer/RenderCommon.h:147-158, 314-400, 464-469, 578`, `RenderWorld.h:142-162, 222-306`, `RenderWorld_local.h:36-45, 158-173, 375`, `RenderWorld_defs.cpp:104-117, 125-128, 137, 163-204, 1363-1390`, `RenderWorld_load.cpp:61-95, 633, 728, 954, 1770-1854, 1895-1910, 2290-2408`, `RenderWorld.cpp:581, 598, 610, 653-672, 1263, 1320, 1387, 1452, 2364-2369`, `RenderWorld_portals.cpp:113-135, 151, 204-206, 319-374`, `tr_frontend_addlights.cpp:1006, 1016, 1035-1118, 1179, 1211, 1214, 1219, 1239, 1258, 1270, 1292-1355, 1419`, `tr_frontend_addmodels.cpp:153, 180-182, 249, 833-916, 929, 2263, 2475-2490`, `Passes/SsrRtPass_frontend.cpp:1177, 1470, 1566-1661`, `ShadowCache.cpp:1603`, `RenderSystem_init.cpp:126, 185`, `Model.cpp:1775`, `Model_md5.cpp:1945`; game-side B2 key producers: `neo/d3xp/Entity.cpp:2086, 2098, 2422`, `Entity_network.cpp:956, 1082`, `Item.cpp:261, 265`, `BrittleFracture.cpp:224, 300`, `SmokeParticles.cpp:107`, `Anim_Animator.cpp:1385, 1414`, `gamesys/SaveGame.cpp:2240-2248` |
| **Save / Wire Impact** | **Zero** (transient renderer state; `ReadRenderEntity` zeroes `poseSortKey`) |
| **Proposed CVars** | `r_areaEntityPack` (`0 -> 1`), `r_areaEntityVerify` (`0`), `r_modelJobBatchSize` (`16`), `r_poseBatchSort` (`0 -> 1`, unconditional in Sub-phase B2 per settled `OD-3`) |

---

## 1. Problem & Verified Baseline (`join-91m` @ `b6b8836d`)

1. **Cold object sizes (verified):** `sizeof(idRenderEntityLocal) >= 936 B` (~15 cache lines, including `renderBloomStyle_t` and Join-92 motion-vector history); `sizeof(areaReference_t) == 56 B` (`RenderCommon.h:147-158`, growing to `64 B` with `int packSlot`).
2. **Exact stock area-list order (CRITICAL — R1-B1):** `AddEntityRefToArea` (`RenderWorld.cpp:2364-2369`) links at the **TAIL** (`"link to end of area list"`), and every area walker (`RenderWorld_portals.cpp:314`, `tr_frontend_addlights.cpp:1120-1132`, `Passes/SsrRtPass_frontend.cpp:1574-1661`) walks **head-to-tail (oldest-first FIFO)**! (Note: `SsrRtPass_frontend.cpp:1470` walks owner chain `edef->entityRefs` via `ownerNext`, not an area list.)
3. **Full 16-bit slot range (CRITICAL — R1-B2):** `MAX_RENDER_ENTITY_DEFS = 1 << 16` (`65536`, `RenderWorld_local.h:36-43`) uses ALL slots `0..65535` with NO reserved slot — `uint16` `0xFFFF` cannot be a tombstone!
4. **Four hot `area->entityRefs` walks & cold reads:**
   - **Walk 1 (`AddAreaViewEntities`, `RenderWorld_portals.cpp:310-379`):** `r_useEntityPortalCulling` defaults to `1` (`RenderSystem_init.cpp:185`); `== 1` tests all `ps->numPortalPlanes` planes (`:151`), while `>= 2` tests `j < ps->numPortalPlanes - 1` clipped with `ON_EPSILON = 0.1f` (`:204-206`). Writes `cullCountView` per culled entity (`:355-359`); `R_FreeEntityDefFadedDecals` early-outs on `decals != NULL` (`RenderWorld_defs.cpp:137`); reads `parms.modelDepthHack` (updated once per frame via `dynamicModelFrameCount == tr.frameCount` at `tr_frontend_addmodels.cpp:153`, with returns at `:180-182` and `:249`).
   - **Walk 2 (`r_lightGatherGrid`, default `0`, `RenderSystem_init.cpp:126`, `tr_frontend_addlights.cpp:1035-1118, 1292-1355`):** Quicksort at `:1093` deduplicates multi-cell candidates, and `gatherMismatch` (`:1094-1117`) is a parity error counter, not intentional divergence.
   - **Walk 3 (`R_AddSingleLight`, `tr_frontend_addlights.cpp:1120-1277`):** Up to 5 virtual calls on `idRenderModel*` (`IsDynamicModel`, `NumLods() == 0` at `:1158`, `ModelHasShadowCastingSurfaces` at `:1179, :1185`, `ModelHasInteractingSurfaces`), plus `R_CullEntityDistance` (`:1219`, `parms.cullShadow` at `RenderWorld.h:303`), `R_ShadowCacheEntityCacheable` (`:1258`), and `suppressShadowInViewID` / `suppressShadowInLightID` (`:1235-1239`, `ShadowCache.cpp:1603`; **`allowShadowInViewID` does NOT exist** in `RenderWorld.h:247-256`).
   - **Walk 4 (`Passes/SsrRtPass_frontend.cpp:1177, 1566-1661`, called `tr_frontend_main.cpp:1434`):** Walks `area->entityRefs` across connected areas specifically gathering **offscreen** reflection geometry — MUST NEVER reject non-visible defs!
5. **Remaining `R_AddModels` bottlenecks (`tr_frontend_addmodels.cpp`):**
   - 1 job per visible entity (`:2477-2480`, `REGISTER_PARALLEL_JOB` required by `ParallelJobList.cpp:1058`).
   - `:833-916`: linearly scans every light in `viewDef->viewLights` (skipping `vLight->scissorRect.IsEmpty()` at `:840`) taking every `INTERACTION_YES` light (`RenderCommon.h:464-469`). Note `RenderCommon.h:578` enforces **`static_assert( sizeof( viewLight_t ) == 1264 )`** on `_WIN64`!
   - Multiple render defs can share one `idAnimator` (`Entity.cpp:2098` `xrayEntity = renderEntity`), racing in parallel pose jobs unless grouped serially by `(callback, entityNum)`.

---

## 2. Concrete Design & Data Structures

### 2.1 Sub-Phase B1 — Exact `64 B` Manually 64-B-Aligned Cull Hot Row & Forward `uint32 areaEntities[]`

*(Allocate `cullHot` via `Mem_Alloc16` (`Heap.h:54`) with manual 64-B alignment — never rely on `idList` honoring `alignas(64)`. Never use non-trivial constructors inside `portalArea_t`, which is zero-allocated at `RenderWorld_load.cpp:633, 728, 954`! Size `cullHot` dynamically to `entityDefs.Num()`.)*

```cpp
// Proposed: neo/renderer/RenderWorld_local.h (TAG_RENDER, manual 64-B alignment)
static constexpr uint32 AREA_ENTITY_TOMBSTONE = 0x80000000u; // top bit = tombstoned; low 31 bits = def->index (0..65535)
static constexpr int16  VIEWID_COLD_FALLBACK  = INT16_MIN;   // -32768 sentinel -> read full int from def->parms

enum renderEntityHotFlags_t : uint32 {
    REHF_LIVE                    = 1u << 0,
    REHF_HAS_HMODEL              = 1u << 1, // parms.hModel != NULL (guards SsrRtPass :1588/:1610 after callback early return)
    REHF_STATIC_WORLD_MODEL      = 1u << 2, // cached hModel->IsStaticWorldModel()
    REHF_DYNAMIC_MODEL           = 1u << 3, // cached hModel->IsDynamicModel() != DM_STATIC
    REHF_HAS_LODS                = 1u << 4, // cached hModel->NumLods() > 0 (tr_frontend_addlights.cpp:1158)
    REHF_HAS_SHADOW_SURFS        = 1u << 5, // cached hModel->ModelHasShadowCastingSurfaces()
    REHF_HAS_INTERACTING_SURFS   = 1u << 6, // cached hModel->ModelHasInteractingSurfaces()
    REHF_NO_SHADOW               = 1u << 7, // parms.noShadow
    REHF_NO_DYN_INTERACTIONS     = 1u << 8, // parms.noDynamicInteractions
    REHF_WEAPON_DEPTH_HACK       = 1u << 9, // parms.weaponDepthHack
    REHF_MODEL_DEPTH_HACK        = 1u << 10,// parms.modelDepthHack != 0.0f
    REHF_HAS_DECALS              = 1u << 11,// entity->decals != NULL
    REHF_HAS_CALLBACK            = 1u << 12,// parms.callback != NULL
    REHF_CULL_SHADOW             = 1u << 13,// parms.cullShadow (RenderWorld.h:303)
    REHF_SHADOW_LIGHT_SUPPRESS   = 1u << 14,// parms.suppressShadowInLightID != 0 (gates rare cold read :1239 / ShadowCache:1603)
    REHF_SHADOW_CACHEABLE_STATIC = 1u << 15 // static shadow-cache eligibility mirror (tr_frontend_addlights.cpp:1258)
};

struct renderEntityCullHot_t {              // 64 B exact (1 cache line, 0 padding holes; ~4.0 MB max @ 65,536 defs)
    idBounds      globalBounds;             // 24 B [0..23]:  def->globalReferenceBounds
    float         maxVisDist;               //  4 B [24..27]: parms.maxVisDist
    float         minVisPixels;             //  4 B [28..31]: parms.minVisPixels
    float         modelDepthHack;           //  4 B [32..35]: synced in SyncEntityCullHot + R_EntityDefDynamicModel (:180-182, :249)
    uint32        flags;                    //  4 B [36..39]: renderEntityHotFlags_t (uses otherwise-dead 2-B hole at +0 B!)
    int16         suppressSurfaceInViewID;  //  2 B [40..41]: VIEWID_COLD_FALLBACK if outside [-32767, 32767]
    int16         allowSurfaceInViewID;     //  2 B [42..43]: VIEWID_COLD_FALLBACK if outside [-32767, 32767]
    int16         suppressShadowInViewID;   //  2 B [44..45]: VIEWID_COLD_FALLBACK if outside [-32767, 32767]
    uint16        numSurfaces;              //  2 B [46..47]: cached hModel->NumSurfaces()
    int           viewCount;                //  4 B [48..51]: mirrored via R_SetEntityDefViewEntity (RenderWorld_portals.cpp:113-135)
    int           cullCountView;            //  4 B [52..55]: RenderWorld_portals.cpp:355-359
    viewEntity_t* viewEntity;               //  8 B [56..63]: valid iff viewCount == tr.viewCount
};
compile_time_assert( sizeof( renderEntityCullHot_t ) == 64 );
```

- **POD `portalArea_t` dense array (`RenderWorld_load.cpp:633, 728, 954` zero-init safe!):**
  ```cpp
  struct portalAreaEntityPack_t {
      uint32*           entries;       // Mem_Alloc(cap * sizeof(uint32), TAG_RENDER), freed in FreeWorld (RenderWorld_load.cpp:61-95)
      areaReference_t** refs;          // parallel cold array for O(1) compaction (refs[w]->packSlot = w); untouched in hot walks!
      int               num;
      int               cap;
      int               live;
      uint32            packRevision;
  };
  ```
  - `areaReference_t` grows `56 -> 64 B` (`int packSlot` on `RenderCommon.h:147-158`, shared `areaReferenceAllocator` at `RenderWorld_local.h:375`).
  - **Append on `AddEntityRefToArea` and iterate FORWARDS (`0 .. num - 1`)** (R1-A1, R1-B1): matches stock tail-linked FIFO order **100% bit-for-bit** across `AddAreaViewEntities`, `R_AddSingleLight`, and `Passes/SsrRtPass_frontend.cpp:1574-1661`!
  - Tombstone `entries[ref->packSlot] |= AREA_ENTITY_TOMBSTONE` on unlink; compact in-place when `live * 2 < num && num >= 32` preserving relative order and updating `refs[w]->packSlot = w`.
- **CRITICAL World / Reload / View Dual-Write Hooks (E1, E2, E3):**
  - **E1 (`AddWorldModelEntities` & `R_ReCreateWorldReferences` bypass `UpdateEntityDef`!):** Both `AddWorldModelEntities()` (`RenderWorld_load.cpp:2290-2408`, creating `_area0.._areaN-1` directly at `:2311, :2315, :2393, :2396`) and `R_ReCreateWorldReferences()` (`RenderWorld_defs.cpp:1382-1385`) call `AddEntityRefToArea` directly — BOTH **must** grow `cullHot` and call `SyncEntityCullHot(def)`! Assert `def->index < cullHotCap && (cullHot[def->index].flags & REHF_LIVE)` in `AddEntityRefToArea`.
  - **E2 (Retained-map tombstones):** Same-map reloads/restarts call `FreeDefs()` (`RenderWorld_load.cpp:1770-1854`, retained branch `:1895-1910`) instead of `FreeWorld()`. Reset `area.entityPack.num = 0; live = 0; packRevision++;` across `0..numPortalAreas-1` at `FreeDefs()` (`:1798`) keeping allocated buffers; free `cullHot` / `cullPose` in `~idRenderWorldLocal()`.
  - **E3 (`R_SetEntityDefViewEntity`):** Dual-write `cullHot[def->index].viewCount` and `cullHot[def->index].viewEntity` inside `R_SetEntityDefViewEntity` (`RenderWorld_portals.cpp:113-135`, called at `:374` and `tr_frontend_addlights.cpp:1419`) so multi-area hits, `HotIsDirectlyVisible` (`tr_frontend_addlights.cpp:1179, 1211`), and B2's `contactedLights` builder stay 100% hot.
- **Exact Two-Stage Portal & Distance Cull Order (`RenderWorld_portals.cpp:319-373`):**
  - Order MUST remain strictly: **(0) `r_singleEntity` -> (1) `REHF_HAS_DECALS` fade -> (2) viewer-IDs -> (3) AABB portal pre-reject -> (4) exact `CullEntityByPortals` (`inverseBaseModelProject`) -> (5) distance cull** (never distance-cull before portal cull!).
  - Step (3) plane count & margin: test all `ps->numPortalPlanes` planes (epsilon `> 1e-2f`) when `cullMode == 1` (`:151`), and **`ps->numPortalPlanes - 1` planes with margin `> ON_EPSILON` (`0.25f`)** when `cullMode >= 2` (`:204-206`).
- **Cached `hModel` Flag Freshness (R1-A3):**
  - Bump global `uint32 r_modelReloadGen` inside both non-delegating `PurgeModel()` bodies alongside `ssrRtGeomGen++` (`Model.cpp:1775` and `Model_md5.cpp:1945`). Store a single `uint32 cullHotReloadGen` on `idRenderWorldLocal` checked once per view at the top of `FindViewLightsAndEntities()` (`0 B/row` overhead; re-syncs live defs on mismatch).
  - Sync at **both** returns of `R_EntityDefDynamicModel` (`tr_frontend_addmodels.cpp:180-182` and `:249`) updating **ONLY** parms/model flags + `modelDepthHack` + `numSurfaces` on that entity's own 64-B line (never touching per-view `viewCount`/`cullCountView`/`viewEntity` from parallel `R_AddSingleModel` jobs at `:929`!).
- **`SsrRtPass` (`Passes/SsrRtPass_frontend.cpp:1566-1661`):** Forward walk over connected areas' `area.entityPack`; **NEVER reject non-visible defs** (RT reflections specifically gather offscreen geometry); gate `parms.hModel == NULL` via `REHF_HAS_HMODEL` (or check at `:1610`).
- **`r_lightGatherGrid` (default `0`):** Port `:1316` & `:1338` to `area.entityPack` + `cullHot`; keep `:1093` quicksort; defer persistent grid bins until `r_lightGatherGrid` is re-measured.

### 2.2 Sub-Phase B2 — `contactedLights`, Two-Lane Job Batching & Group-Serial Bucket B Pose Sort (Strictly After `WP-F1`)

1. **`contactedLights` List (Respecting `static_assert(sizeof(viewLight_t) == 1264)` at `RenderCommon.h:578`!):**
   - **Do NOT add fields to `viewLight_t`!** During `R_AddSingleLight` (`tr_frontend_addlights.cpp:1214, 1270`), record per-light `INTERACTION_YES` entity indices into a **frame-allocated side table on `viewDef_t`** (unconstrained).
   - At the top of `R_AddModels` (serial merge, skipping `vLight->scissorRect.IsEmpty()` matching `tr_frontend_addmodels.cpp:840`), build each `vEntity`'s `contactedLights` slice (`viewEntity_t`, unconstrained) in exact `viewDef->viewLights` order via `O(1)` `cullHot[eIdx].viewEntity` lookup.
2. **Two-Lane Job Batching (`r_modelJobBatchSize`, default `16`):**
   - Heavy lane (1 entity/job): `REHF_STATIC_WORLD_MODEL`, `REHF_DYNAMIC_MODEL`, `REHF_HAS_CALLBACK`, or `numSurfaces >= 16`.
   - Light static lane (`r_modelJobBatchSize` entities/job): small `DM_STATIC` props (`numSurfaces < 16`, no callback), dispatched via `R_AddModelBatch` registered with **`REGISTER_PARALLEL_JOB`** (`ParallelJobList.cpp:1058`).
3. **Group-Serial Bucket B Pose Sort (`r_poseBatchSort`, `0 -> 1`, unconditional per settled `OD-3`, zero game headers in `neo/renderer`):**
   - Ships unconditionally in Sub-phase B2 after `WP-F1` lands (`OD-3`); `AnimCensus` measures before/after `CreateFrame` speedup.
   - **`renderEntity_t` layout & `memcmp` safety (`RenderWorld.h:142-162, 305`, `RenderWorld.cpp:581`):** `renderBloomStyle_t` is `52 B`, so `bloomStyle` ends at `8*m + 4`. Append **`uint32 poseSortKey`** (`((modelDefIdx + 1) << 16) | (primaryAnim & 0xFFFF)`, `0` = non-batchable) directly after `bloomStyle`: **0 padding holes, `+0 B` growth on `renderEntity_t`**, safe for `RenderWorld.cpp:581` `memcmp(re, &def->parms, sizeof(*re))`! Exclude `poseSortKey` from `cacheKeysMatch` (`RenderWorld.cpp:598`), zero in `ReadRenderEntity` (`SaveGame.cpp:2240-2248`), and clear `shell.poseSortKey = 0` in `idItem::Present` (`Item.cpp:265`, after `shell = renderEntity` at `:261`).
   - Separate B2 pose column (`8 B`/row: `{ int entityNum; uint32 poseSortKey; }`) allocated only when `r_poseBatchSort` is active.
   - Inside `WP-F1`'s `R_RunViewEntityCallbacks(viewDef)`:
     - Admit when `parms.callback != NULL && parms.poseSortKey != 0 && parms.entityNum > 0` (excluding `entityNum <= 0` at `Fx.cpp:202`, `Projectile.cpp:2875`, `SmokeParticles.cpp:94`, with zero game headers in `neo/renderer`!).
     - **Group by `(parms.callback, parms.entityNum)`** (so `xrayEntity = renderEntity` shares one group), sort groups by `poseSortKey`, and dispatch via `R_RunPoseBatchJob` (registered with **`REGISTER_PARALLEL_JOB`**) running **ALL defs in a group serially in view-entity order** inside one job (never drop duplicate defs, so both `WP-F1` per-def `lastPoseVersion` and `Anim_Animator.cpp:1414` `lastTransformTime == currentTime` work cleanly!).

---

## 3. Ordered Implementation Checklist

1. **Confirm `WP-AD0` `r_frontendCensus` gate** (`> 0.40 ms` cull/light or `> 0.30 ms` model jobs/scan).
2. Add `64 B` manually 64-B-aligned `renderEntityCullHot_t` (`uint32 flags`, `VIEWID_COLD_FALLBACK`, no `allowShadowInViewID`), `portalAreaEntityPack_t` (`uint32* entries` + `areaReference_t** refs`), `areaReference_t::packSlot` (`56 -> 64 B`), and `cullHotReloadGen` in `RenderWorld_local.h` / `RenderCommon.h`; free cleanly in `FreeWorld` (`RenderWorld_load.cpp:61-95`) and `~idRenderWorldLocal()`; reset pack counts in `FreeDefs()` (`RenderWorld_load.cpp:1798`).
3. Implement `SyncEntityCullHot` across `AddEntityDef`, `UpdateEntityDef`, `AddWorldModelEntities` (`RenderWorld_load.cpp:2290-2408`), `R_CreateEntityRefs`, `R_ReCreateWorldReferences` (`RenderWorld_defs.cpp:1382-1385`), decal add/free (`RenderWorld_defs.cpp:104-128`, `RenderWorld.cpp:1263, 1320, 1387, 1452`), `FreeEntityDef`, `R_SetEntityDefViewEntity` (`RenderWorld_portals.cpp:113-135`), and both returns of `R_EntityDefDynamicModel` (`tr_frontend_addmodels.cpp:180-182, 249`), plus `r_modelReloadGen++` at `Model.cpp:1775` and `Model_md5.cpp:1945`.
4. Implement forward-iterating `areaEntities[]` in `AddAreaViewEntities` (exact 6-step order + `cullMode == 1` vs `>= 2` plane count), `R_AddSingleLight` (using `REHF_SHADOW_LIGHT_SUPPRESS` / `REHF_CULL_SHADOW` / `REHF_SHADOW_CACHEABLE_STATIC`), `r_lightGatherGrid` (`:1316, :1338`), and `Passes/SsrRtPass_frontend.cpp:1566-1661` (never rejecting non-visible defs), with `r_areaEntityPack` + `r_areaEntityVerify`.
5. *(After `WP-F1` merges)* Add `contactedLights` via `viewDef_t` side table (keeping `sizeof(viewLight_t) == 1264`), `REGISTER_PARALLEL_JOB` Heavy/Light `R_AddModelBatch` (`r_modelJobBatchSize`), and `uint32 poseSortKey` (`+0 B` on `renderEntity_t`) + group-serial `R_RunPoseBatchJob` (`r_poseBatchSort 0 -> 1`, unconditional per `OD-3`).

---

## 4. Verification & Acceptance Gates

- **Gate AD2-1 (Forward-Order, Counter & Compaction Parity):** Run stock campaign + `testSpawnFill` (16k entities + entity index `65535` boundary + mover-churn unlink/compaction + retained-map reload) + `om32k_split_d740` with `r_areaEntityPack 1 r_areaEntityVerify 1`: **0 mismatches** in `viewEntitys` order, `shadowOnlyViewEntities` order (`F-FRONTEND-ND`), `contactedLights` set/order, `SsrRtPass` gather, and `tr.pc.c_cullDistEntities` / `c_cullPixelEntities` / `c_lightRefsWalked` counters.
- **Gate AD2-2 (Measured Frontend Speedup):** `r_frontendCensus` confirms 0 virtual calls on culled light probes, `10×–20×` drop in `addSingleModelJobs`, elimination of `vEntityViewLightScans` misses.
- **Gate AD2-3 (Bucket B Group-Serial Pose Gate):** Test an entity with active `xrayEntity` (`Entity.cpp:2098`) + `idItem` shell (`Item.cpp:265`) + 166 monsters under `r_poseBatchSort 1`: Windows verify-mode + bit-identical `idAnimator::joints` check vs `r_poseBatchSort 0` (plus TSan on Linux; MSVC lacks TSan).
