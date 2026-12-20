# `WP-F1` — Animation & Pose-Version Foundation

**Track:** 1 (Cross-System Infrastructure — Unlocks `WP-CQ3`, `WP-SK1.3`, `WP-SK2`)  
**Priority / Order:** **2nd (Right after `WP-U0` baseline)**  
**Primary Owners:** `neo/d3xp/anim/`, `neo/d3xp/Entity.cpp`, `neo/d3xp/AFEntity.cpp`, `neo/d3xp/Corpse.cpp`, `neo/renderer/RenderWorld_defs.cpp`, `neo/renderer/tr_frontend_addmodels.cpp`, `neo/renderer/tr_frontend_volumetricfog.cpp`, `neo/renderer/Passes/SsrRtPass.cpp`

---

## 1. Objective

Establish a single, atomic, cross-system **pose identity (`poseVersion`)** and fix three latent concurrency/staleness hazards in the frontend dynamic-model pipeline so that:
1. Repeating identical animation poses (idle actors, corpses, subviews, paused/distant AI, collision queries within the same frame) skips redundant CPU model instantiation (`MD5`/`glTF` bounds/mesh rebuilds), skips redundant `WP-CQ3` `traceSkinCache_t` skinning, skips redundant `SsrRtPass` joint hashing & RT skinning, and skips redundant `WP-SK2` GPU compute pre-skinning — with **zero visual or geometric drift**.
2. `R_AddModels` parallel frontend jobs execute with zero thread-safety bugs on `ModelCallback`, `R_ClearEntityDefDynamicModel`, `R_VolumetricFogCasterChanged`, and shared rig joints.

---

## 2. Core Data Contracts & Lifecycle

### 2.1 Monotonic `poseVersion` on `idAnimator` & `renderEntity_t`
- **Global atomic monotonic counter:**
  ```cpp
  static std::atomic<uint64> g_nextPoseVersion{ 1 }; // 0 reserved = unversioned / forced rebuild
  uint64 Anim_AllocPoseVersion(); // g_nextPoseVersion.fetch_add( 1, std::memory_order_relaxed ) (skipping 0 on wrap)
  ```
- **On `idAnimator`:**
  - `std::atomic<uint64> poseVersion` initialized to `0` (`std::memory_order_relaxed`).
  - **MUST NOT** be added to `ANIMATOR_SCHEMA`, `Save()`, `Restore()` byte streams, or `WriteRenderEntity` network snapshots (local-process cache invalidation key only!).
  - **Lifecycle transitions:**
    - `FreeData()`: store `0`.
    - `SetModel()`: **after** `SetupJoints()` finishes initializing the joint pose, allocate and store a fresh non-zero `Anim_AllocPoseVersion()` (`release`).
    - `Restore()`: after restoring joints from savegame, if `joints != NULL && numJoints > 0`, allocate fresh non-zero `Anim_AllocPoseVersion()`; else store `0`.
    - `CreateFrame()`: after writing/modifying joint transforms (or applying `AF`/ragdoll joint modifications / `SetJointPos` / `ClearJoint` / `ClearAllJoints` / `ForceUpdate` materialization), store a fresh non-zero `Anim_AllocPoseVersion()` (`memory_order_release`). **If `CreateFrame` legitimately skips work because pose is already current at the current game time and `lastTransformTime` matches, `poseVersion` stays unchanged!** (Verify `ForceUpdate()` forces recomputation in `CreateFrame`, bumping `poseVersion` when `CreateFrame` runs.)
    - `idEntity::Event_SpawnBind` ([Entity.cpp:5567](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/d3xp/Entity.cpp#L5567) family) / `Modify`: bump `poseVersion` when bind/ragdoll alters pose outside `CreateFrame`.
- **On `renderEntity_t` (Solving `xrayEntity` / `skeleton` Aliasing):**
  - Add **two** fields alongside `joints`:
    ```cpp
    const uint64* poseVersionPtr; // non-null for live idAnimator-backed renderEntity_t
    uint64        poseVersion;    // fallback scalar for non-animator / settled corpse entities (0 = unversioned)
    ```
  - Access strictly via helper:
    ```cpp
    ID_INLINE uint64 R_ReadEntityPoseVersion( const renderEntity_t* re ) {
        if( re == NULL ) { return 0; }
        if( re->poseVersionPtr != NULL ) { return reinterpret_cast<const std::atomic<uint64>*>( re->poseVersionPtr )->load( std::memory_order_acquire ); }
        return re->poseVersion;
    }
    ```
  - **Why pointer + scalar fallback:** When `idEntity::UpdateModel` copies `xrayEntity = renderEntity` or `idAFEntity_Gibbable::Present` copies `skeleton = renderEntity`, pointing both at `&animator.poseVersion` via `poseVersionPtr` prevents `def->parms = *re` from ever lowering or desynchronizing `poseVersion` across entity aliases!
  - **Required Sync Sites (Explicit List):**
    1. `idEntity::UpdateModel` ([Entity.cpp](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/d3xp/Entity.cpp#L2075-L2099)): sync `renderEntity.poseVersionPtr` / `poseVersion` **BEFORE** `xrayEntity = renderEntity`!
    2. `idEntity::Present` ([Entity.cpp](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/d3xp/Entity.cpp#L2320-L2335)) & `PresentTimed` ([Entity.cpp](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/d3xp/Entity.cpp#L1565-L1585)): sync `poseVersionPtr` / `poseVersion`.
    3. `idAFEntity_Gibbable::Present` ([AFEntity.cpp](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/d3xp/AFEntity.cpp#L1220-L1245)): sync `renderEntity.poseVersionPtr` / `poseVersion` **BEFORE** `skeleton = renderEntity`!
    4. `idAnimatedEntity::SetModel`, `idAnimatedEntity::Restore`, `idWeapon::SetModel`.
    5. `idCorpse::Build` ([Corpse.cpp:260-295](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/d3xp/Corpse.cpp#L260-L295)): **call `UpdateVisuals()` BEFORE setting `renderEntity.callback = NULL`** (and stamp final monotonic scalar `poseVersion = Anim_AllocPoseVersion()` with `poseVersionPtr = NULL` on the frozen corpse entity — fixes the bug where `Corpse.cpp:263-264` previously cleared `callback = NULL` before `UpdateVisuals()`!).

---

## 3. `UpdateEntityDef` & `R_FreeEntityDefDerivedData` (Safe Pose Caching)

### 3.1 `idRenderWorldLocal::UpdateEntityDef` ([RenderWorld.cpp](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/RenderWorld.cpp#L580-L625))
- **Bug Fixed:** Simply skipping `R_ClearEntityDefDynamicModel(def)` when `poseVersion` matches leaves `def->dynamicModelFrameCount == tr.frameCount` (and `def->callbackFrameCount == tr.frameCount`). Within the same `tr.frameCount`, if Entity A traced Actor B early in a tic (stamping `dynamicModelFrameCount`), and Actor B then received `PlayAnim`/`SetJointPos` (setting `ForceUpdate()` in animator without having run `CreateFrame` yet!) before calling `Present()` -> `UpdateEntityDef`, `poseVersion` still matches the pre-think pose, so Entity C tracing Actor B later in the same tic would receive a stale pose!
- **Exact Rule:**
  1. Compare ALL fields of `renderEntity_t` outside `shaderParms[MAX_ENTITY_SHADER_PARMS]` (`hModel`, `entityNum`, `bodyId`, `bounds`, `origin`, `axis`, `joints`, `numJoints`, `customSkin`, `customShader`, `referenceShader`, `referenceSound`, `callback`, `callbackData`, `gui[]`, `suppressSurfaceInViewID`, `suppressShadowInViewID`, `suppressShadowInLightID`, `allowSurfaceInViewID`, `weaponDepthHack`, `modelDepthHack`, `noSelfShadow`, `noShadow`, `noDynamicInteractions`, `timeGroup`, etc. — e.g., `memcmp` spans before and after `shaderParms[]`, excluding pointer comparison for `poseVersionPtr` if we compare `newPose` explicitly!) AND check **`newPose != 0 && newPose == def->lastBuiltPoseVersion`** (where `newPose = R_ReadEntityPoseVersion( re )`).
  2. When all non-`shaderParms` fields match AND `newPose == def->lastBuiltPoseVersion && newPose != 0`:
     - Set `keepCachedPose = true`: preserve `def->dynamicModel` / `def->cachedDynamicModel` AND skip `def->lastModifiedFrameNum` update / skip invalidating derived dynamic model geometry.
     - **HOWEVER, unconditionally reset `def->dynamicModelFrameCount = 0` AND `def->callbackFrameCount = 0`!** That ensures the next `R_EntityDefDynamicModel` / `R_EnsureEntityDefCallback` invokes `ModelCallback` if `ForceUpdate` / `callbackUpdate` is dirty!
  3. **Recompute `modelDepthHack` outside any `callbackFrameCount` guard**, so `modelDepthHack` / `weaponDepthHack` updates remain accurate even when cached pose is preserved.

### 3.2 `R_FreeEntityDefDerivedData` ([RenderWorld_defs.cpp:70-120](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/RenderWorld_defs.cpp#L70-L120))
- **Unconditionally at function top** (BEFORE any `if ( keepCachedDynamicModel )` branch or early exit):
  - Clear `def->lodDynamicModelValid`, `def->lodDynamicModelFrameCount`, `def->sharedJointsValid`, `def->sharedJointsPoseVersion`, `def->sharedJointsBuffer`, and `def->callbackFrameCount`.
  - When `!keepCachedDynamicModel`, notify `WP-SK2` retirement hook (push `entityUniqueId` for deferred slot release after `NUM_FRAME_DATA` frames).

---

## 4. Parallel Frontend & `R_AddModels` Thread-Safety Fixes

1. **Hoist `r_showSkel` CVar out of `CreateFrame`:** Move `static idCVar r_showSkel` out of `idAnimator::CreateFrame` (`Anim_Blend.cpp`) to file/namespace scope so multiple threads or early init never contend on block-static CVar construction.
2. **Thread-safe `UpdateRenderEntity` time lookup ([Entity.cpp:1905-1955](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/d3xp/Entity.cpp#L1905-L1955)):** Replace `SetTimeState` mutation inside `idEntity::UpdateRenderEntity` with direct read:
   `renderEntity != NULL ? GetTimeGroupTime( renderEntity->timeGroup ) : GetTimeGroupTime( timeGroup )`.
3. **Serial Callback Pre-Pass in `R_AddModels` ([tr_frontend_addmodels.cpp:75-250, 805-895](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/tr_frontend_addmodels.cpp#L75-L250)):**
   - Extract `R_EnsureEntityDefCallback( idRenderEntityLocal* def )` so entity callbacks (`idEntity::ModelCallback`, `CreateFrame`), any resulting `R_ClearEntityDefDynamicModel(def)`, AND `R_VolumetricFogCasterChanged(def)` ([tr_frontend_volumetricfog.cpp:1010-1055](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/tr_frontend_volumetricfog.cpp#L1010-L1055), which reads/writes main-thread globals!) run in a **serial pre-pass in `R_AddModels` BEFORE `frontEndJobList->Submit()`**!
   - **CRITICAL Ordering Rule:** Call `R_EnsureEntityDefCallback(def)` **ALWAYS BEFORE** dereferencing `def->parms.hModel` (so callbacks that initialize or swap `parms.hModel` complete prior to worker dispatch).
4. **Safe Shared Rig Joints (`sharedJointsInverted`):**
   - Store `sharesRigWithBase` **ONLY on `idRenderModelStatic`** (`Model_local.h:160`, NEVER on `idRenderModel` base interface — avoiding static-vtable pollution and respecting LOD hierarchy invariants).
   - Validate **bitwise equality** of `invertedDefaultPose` between sibling LOD model and base model at load / setup time (`memcmp( lodInv, baseInv, bytes ) == 0`) before setting `sharesRigWithBase = true`.
   - Compute `sharedJointsInverted` from the base model, stamp **`sharedJointsPoseVersion = poseVersion`**, and verify `sharedJointsPoseVersion == R_ReadEntityPoseVersion(&def->parms)` before sharing across LOD siblings (`ShadowAtlasPass` LOD1, `SsrRtPass` LOD1/2).

---

## 5. `SsrRtPass` Integration & `idSmallTempArray` Safety

### 5.1 `SsrRtPass` Animated Pose Check ([SsrRtPass.cpp:1947, 2241-2305](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/Passes/SsrRtPass.cpp#L2241-L2305))
- Preserve **`parms.callback == NULL`** check cleanly (`idRenderModel` entities without callbacks).
- Compare `curPoseVersion = R_ReadEntityPoseVersion(&def->parms)` against cached `entry->poseVersion`:
  - Fast-path skip ONLY when `curPoseVersion != 0 && curPoseVersion == entry->poseVersion && protoCount == 0`!
  - Whenever `curPoseVersion == 0`, `curPoseVersion != entry->poseVersion`, or **`protoCount > 0`**, run the exact **64-bit FNV-1a** (`14695981039346656037ull`) joint-matrix hash, AND **preserve `(uint64)tr.frameCount * 0x9E3779B97F4A7C15ull` perturbation when `protoCount > 0`** (so `r_ssrRtAnimProtoCount > 0` stress tests continue forcing per-frame re-skinning and BLAS refits!).

### 5.2 `idSmallTempArray<T, N>` ([RenderProgs` / renderer local utility](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/Passes/SsrRtPass.cpp))
- Delete copy/move constructors and assignment operators (`idSmallTempArray(const idSmallTempArray&) = delete; idSmallTempArray& operator=(const idSmallTempArray&) = delete;` and move deleted).
- Enforce `alignas( Max( alignof( T ), size_t( 16 ) ) )` on inline storage and `static_assert( std::is_trivial<T>::value, "trivial T required" )`.
- Add `const T* Ptr() const`.
- **Hoist `sibJointsStorage`** outside the entity/surface iteration loop in `SsrRtPass.cpp` (prevents repeated stack allocation / heap fallback churn).

---

## 6. Verification & Rollback

- **Gate F1-A (Same-Frame Trace Freshness):** Stress test within 1 `tr.frameCount`: spawn trace -> game `PlayAnim` / `SetJointPos` + `Present` -> second trace on same actor. Verify second trace observes the updated pose (not cached `dynamicModelFrameCount`).
- **Gate F1-B (TSan / Parallel Frontend + Volumetric Fog + `xrayEntity` + `Corpse`):** Run parallel frontend (`jobs_numJobs > 0`) on maps with volumetric fog casters, `idAFEntity_Gibbable`, `xrayEntity`, and settled corpses (`g_skinProfile 1`, `r_skinProfile 1`). Zero data races; corpses remain non-callback after `UpdateVisuals()`.
- **Gate F1-C (`SsrRtPass` & LODs):** Enable `r_ssrRt 1` + `r_shadowModelLodBias 1` + `r_ssrRtAnimProtoCount 1`: confirm zero stale LOD joints and per-frame RT stress updates still tick when `protoCount > 0`.
- **Rollback:** Disable `keepCachedPose` optimization / `sharedJointsInverted` via local constant or feature flag (`r_frontendPoseCache` / compile-time toggle if needed, default `1`); `poseVersionPtr` and serial callback pre-pass remain unconditionally safer than baseline.

---

## 7. Not Verified

- Actual frame-time savings of parallel frontend callback pre-pass & `keepCachedPose` under multi-AI combat maps (measured by `WP-U0` after implementation).
- Exact `Entity.cpp:5567` `Event_SpawnBind` body lines (line anchor verified; full surrounding method only sampled in pre-compaction context).
