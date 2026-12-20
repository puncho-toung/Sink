# `WP-CQ3` — Surface-Aware Render-Model Line Tracing & SIMD Position Skinning Cache

**Track:** 2 (Collision Query Pipeline) + Cross-System Consumer of `WP-F1` (`poseVersion`) & `WP-F2` (`BuildSurfaceSkinBounds`)  
**Priority / Order:** **6th (After `WP-F1`, `WP-F2`, `WP-CQ2` pass gates)**  
**Primary Owners:** `neo/renderer/tr_trace.cpp`, `neo/renderer/Model.h`, `neo/renderer/Model_local.h`, `neo/renderer/Model_md5.cpp`, `neo/renderer/Model_gltf.h`, `neo/renderer/Model_gltf.cpp`, `neo/renderer/RenderWorld.cpp`, `neo/idlib/geometry/DrawVert_intrinsics.h`

---

## 1. Objective

Accelerate `idRenderWorldLocal::ModelTrace` ([tr_trace.cpp:595-690](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/tr_trace.cpp#L595-L690)) without any visual or collision drift (`0` false misses):
1. **Per-surface ray-AABB early culling (`r_traceSurfaceCull 1`):** Cull surfaces whose posed local AABB (using `WP-F2` `surfaceSkinBounds`) misses the trace segment before skinning/tracing triangles.
2. **Thread-safe bounded position-only skinning cache (`r_traceSkinCache 1`, `r_traceSkinCacheMaxMB`):** Keyed by `(entity, model, poseVersion)` from `WP-F1`, skinning **positions only** via SIMD/scalar `TransformVerts` rather than calling full `InstantiateDynamicModel` (which skins normals/tangents/bounds/static vertex rebuilds for every hitscan/AI sight/ragdoll query!).

---

## 2. Core Design & Stage 2 + Binding Planner Resolutions

### 2.1 Virtual `TraceSurfaceBounds()` & Subclass Coverage
- Declare virtual `bool TraceSurfaceBounds( int surfaceNum, const struct renderEntity_s* ent, idBounds& outLocalBounds ) const` on `idRenderModel` ([Model.h](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/Model.h#L260-L364)) with default implementation in `idRenderModelStatic` returning `surfaces[surfaceNum].geometry->bounds` when valid.
- **Explicit Call Contract:** Always call `def->parms.hModel->TraceSurfaceBounds(...)` cleanly via virtual dispatch (**never** cast blindly to `idRenderModelStatic` on arbitrary `hModel`).
- **All Dynamic Model Subclasses Audited ([Model_local.h:46-594](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/Model_local.h#L46-L594), `Model_gltf.h`):**
  - `idRenderModelMD5`, `idRenderModelGLTF`: transform active per-surface joint sphere/bounds via `ent->joints` when `surfaceSkinBounds` is trusted (else return `false` / `TSB_UNTRUSTED` -> fallback safely to model trace / full surface).
  - Non-skeletal dynamic models (`idRenderModelMD3`, `idRenderModelLiquid`, `idRenderModelPrt`, `idRenderModelBeam`, `idRenderModelTrail`, `idRenderModelLightning`, `idRenderModelSprite`, plus game `BrittleFracture` / `SmokeParticles` instantiated geometry): return `false` (no static surface joint bounds — trace instantiated surfaces normally without assuming fixed joint topology).
- **Empty / Cleared `tri->bounds`:** Inside surface culling & tracing, skip surfaces with empty/cleared `tri->bounds` (`tri->bounds.IsCleared() || tri->numIndexes == 0`) instead of treating inverted `[+inf, -inf]` bounds as valid or shrinking rays!
- **Scale-Aware Conservative Ray Margin:** Pad local-space ray-vs-AABB intersection margin by **`margin = 1e-5f * maxAbsCoord( localStart, testedEnd )`** (plus `1e-4f` minimum floor) so distant actors or large entity offsets never miss grazing triangles due to float32 ULP error.

### 2.2 Bounded `traceSkinCache_t` Architecture (Thread-Safe + Leak-Proof)
- **Cache Entry:** `(entity/uniqueId, hModel, poseVersion, surfPositions[], numVertsTotal, lruNode, bytes, ownerPtr, refCount / pin)` — stores **only skinned `idVec3` positions** (12 B/vert instead of 32 B `idDrawVert` + `tangents` + `shadowIndexes`).
- **Mandatory Stage 2 Fixes:**
  1. **Mutex, `owner` Back-Pointer & MRU Pin:** Protect `traceSkinCache_t` hash/LRU list & `totalCachedBytes` (`r_traceSkinCacheMaxMB`, default `8` MiB) under a dedicated lightweight cache mutex (`idSysMutex`). Store an **`owner`** pointer back to the entity/world slot and **pin** the entry's MRU handle while `ModelTrace` holds its position pointer so concurrent queries or nested traces can never evict an in-use entry or drift `totalCachedBytes`!
  2. **Empty Surface Guard (`numVerts <= 0`):** Check `tri->numVerts <= 0` and return immediately BEFORE calling position skinning helpers (avoids zero-count SIMD/pointer edge cases).
  3. **Portable `#else` Scalar Path:** In `DrawVert_intrinsics.h` (or `tr_trace.cpp` position skinner), provide BOTH the x86 SSE2/AVX2 path (under `ID_WIN_X86_SSE2_INTRIN` / `#if` guard + `WP-SK3` `com_simdMode` gating!) AND the **`#else` portable scalar `idVec3` skinning path**!
  4. **Unconditional Cache Invalidation & `reloadModels` Purge:** Unconditionally invalidate an entity's `traceSkinCache_t` entries at entry to `InstantiateDynamicModel` whenever an entity rebuilds / mutates dynamic state, AND purge all matching model entries on **`reloadModels` when `purged` is set**.

### 2.3 Exact Zero-Weight Joint Load & Sign-Emulation Ownership (Replaces `WP-SK3.6`)
- **`WP-CQ3` exclusively owns the `DrawVert_intrinsics.h` bug fix** (removed from `WP-SK3.6` to prevent duplicate/conflicting edits):
  - Today [DrawVert_intrinsics.h:120-207](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/idlib/geometry/DrawVert_intrinsics.h#L120-L207) / CPU skinning must NEVER silently collapse `color[1..3]` onto `joints[0]` when assembling SIMD joint gathers! Load **genuine `joints[v.color[0..3]]`** across all 4 lanes (since `v.color2[k] == 0` contributes `0 * jointMat`, and per `WP-F2` unused `color[k]` indices are `0` / valid `< numJoints`!). When `v.color2[k] == 0` under `r_traceSkinZeroWeight 1`, validate `v.color[k] < numJoints` safely and produce exact zero weight contribution cleanly.
  - Use **non-suffix zero constants** cleanly for sign/float emulation in `DrawVert_intrinsics.h` (clean portable SSE/scalar compliance with strict warning flags, never relying on FTZ/DAZ).

### 2.4 `r_traceVerify` Single Model Resolution
- Under `r_traceVerify 1` (A/B exact-match verification comparing cached surface-culled trace vs uncached full `InstantiateDynamicModel` trace), **resolve `model` once per trace call** rather than invoking `InstantiateDynamicModel` twice (which skewed `poseVersion` / `dynamicModelFrameCount` and masked timing comparisons).

---

## 3. CVars & Controls

| Name | Flags | Default | Description |
|---|---|---|---|
| `r_traceSurfaceCull` | `CVAR_RENDERER \| CVAR_BOOL` | **`1`** | Enables `TraceSurfaceBounds` per-surface ray-AABB culling in `ModelTrace`. |
| `r_traceSkinCache` | `CVAR_RENDERER \| CVAR_BOOL` | **`1`** | Enables position-only `traceSkinCache_t` keyed by `WP-F1` `poseVersion`. |
| `r_traceSkinCacheMaxMB` | `CVAR_RENDERER \| CVAR_INTEGER` | **`8`** (`1..128`) | Hard byte cap on `traceSkinCache_t` LRU pool. |
| `r_traceSkinZeroWeight` | `CVAR_RENDERER \| CVAR_BOOL` | **`1`** | Enforces safe `joints[color[1..3]]` loading / zero-weight clamping & debug parity checks in `DrawVert_intrinsics.h`. |
| `r_traceVerify` | `CVAR_RENDERER \| CVAR_BOOL` | **`0`** | A/B verifies every trace result (`fraction`, `point`, `normal`, `c.joint`, `material`) against unculled baseline (`0` mismatches allowed). |

---

## 4. Verification & Rollback

- **Gate CQ3-A (Exact-Match Parity):** Combat/projectile/IK soak across MD5 + glTF + ragdoll + `Trail`/`Lightning`/`Liquid` models with `r_traceSurfaceCull 1`, `r_traceSkinCache 1`, `r_traceVerify 1`: assert **`0` trace mismatches**.
- **Gate CQ3-B (Memory & Eviction Stress):** Set `r_traceSkinCacheMaxMB 1` and fire rapid multi-actor traces + trigger `reloadModels`: assert zero deadlocks, zero use-after-free (ASan clean), `totalCachedBytes <= 1 MiB`.
- **Gate CQ3-C (Build Matrix):** Verify both `ID_WIN_X86_SSE2_INTRIN` enabled and `#else` scalar fallback paths compile & pass `r_traceVerify 1`.
- **Rollback:** Set `r_traceSurfaceCull 0` and `r_traceSkinCache 0`.

---

## 5. Not Verified

- Live multi-actor projectile census hit-rate on `work/unified-v2/rbdoom` (measured via `clipCensus` + `skinCensus` post-`WP-U0`).
- `Model_md5.cpp:505-575` & `DrawVert_intrinsics.h:120-207` live AVX2/SSE2 throughput numbers on Linux vs Windows (pending Gate CQ3-C & `WP-SK3`).
