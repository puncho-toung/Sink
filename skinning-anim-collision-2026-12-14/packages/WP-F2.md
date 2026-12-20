# `WP-F2` — Skinned Model Bounds & glTF Caching Foundation

**Track:** 1B (Model Geometry & Binary Cache Foundation — Unlocks `WP-CQ3`, `WP-SK1`, `WP-SK2`)  
**Priority / Order:** **3rd (Directly enables `WP-CQ3` exact surface bounds & guarantees sorted glTF weights for `WP-SK1.2`/`WP-SK1.3`)**  
**Primary Owners:** `neo/renderer/Model_md5.cpp`, `neo/renderer/Model_gltf.h`, `neo/renderer/Model_gltf.cpp`, `neo/renderer/tr_trisurf.cpp`

---

## 1. Objective

1. Guarantee **strictly descending normalized 8-bit bone weights** (`w0 >= w1 >= w2 >= w3`, `w0 + w1 + w2 + w3 == 255` with non-zero weight invariant) and exact per-joint/per-surface conservative `surfaceSkinBounds` on BOTH `idRenderModelMD5` and `idRenderModelGLTF` — without altering visual geometry or vertex attributes.
2. Bump `.bgltf` binary model format (`GLMB_VERSION` **`108 -> 109`**) per Planner Decision **`SK-2 (a)`** so old `v108` binary caches with unsorted weights cannot corrupt `WP-SK1.2`'s 1-bone fast path or `WP-SK1.3` / `WP-SK2`.
3. Provide census-gated `r_gltfMergeSkinnedSurfaces` (default **`0`**) cleanly handling tangent validity across glTF primitives and chunking.

---

## 2. Weight Normalization & Binary Cache (`GLMB_VERSION 109`)

### 2.1 Single Weight-Sort Owner ([Model_gltf.cpp:1225-1315](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/Model_gltf.cpp#L1225-L1315))
- **Rule:** Perform the canonical `(color2[w0..w3], color[j0..j3])` descending sort in **exactly one owner site** in `Model_gltf.cpp` right **after `idMath::Ftob` quantization** ([Model_gltf.cpp:1302](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/Model_gltf.cpp#L1302)), AFTER duplicate-joint merging ([Model_gltf.cpp:1265-1284](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/Model_gltf.cpp#L1265-L1284)):
  - Sort the 4 `(weightByte, jointIndex)` lanes in strictly descending order of `weightByte` (`color2[0] >= color2[1] >= color2[2] >= color2[3]`).
  - Break ties cleanly by ascending joint index or preserve zeroed lanes with `color2[k] == 0`.
  - Guarantee exact byte sum `color2[0] + color2[1] + color2[2] + color2[3] == 255` (add rounding remainder to dominant lane `0`; if all 4 weights quantized to `0`, assign `(color[0] = 0, color2[0] = 255)` or flag cleanly).
  - Verify existing MD5 quantization ([Model_md5.cpp:373-398](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/Model_md5.cpp#L373-L398)) invariant: note MD5 stores weights sorted descending at source load, and check whether sub-`1/255` weights can leave nonzero `color[k]` when `color2[k] == 0` -> zero out `color[k]` whenever `color2[k] == 0` (exact safety match with `WP-CQ3` & `WP-SK1.2`, preventing `r_traceSkinZeroWeight` / shader false hits on dead zero-weight lanes).
  - Note binary compatibility: keep `idMD5Mesh::surfaceNum` on disk in `MD5B_VERSION = 106` ([Model_md5.cpp:864, 976](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/Model_md5.cpp)) unchanged.

### 2.2 Decision `SK-2 (a)` — `GLMB_VERSION` `108 -> 109` + Header State + `(b)` Defensive Guard
- **Primary Contract (`SK-2 (a)`):**
  1. Bump `GLMB_VERSION` in [Model_gltf.cpp:52](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/Model_gltf.cpp) from **`108`** to **`109`**.
  2. Reject any cached `.bgltf` file whose version `!= 109` cleanly inside `idRenderModelGLTF::LoadBinaryModel` so existing `v108` binary caches regenerate from source glTF with sorted weights, accurate `surfaceSkinBounds`, and fixed tangent state.
  3. Serialize `r_gltfMergeSkinnedSurfaces.GetBool()` (`bool` / `uint8` flag) inside the `v109` header in `WriteBinaryModel` ([Model_gltf.cpp:2293](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/Model_gltf.cpp#L2293)) and reject cache match on load if the persisted merge flag differs from `r_gltfMergeSkinnedSurfaces.GetBool()`.
- **Belt-and-Suspenders Defense (`SK-2 (b)` Fallback / Self-Audit):**
  - Inside `idRenderModelGLTF::LoadBinaryModel` ([Model_gltf.cpp:2268-2285](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/Model_gltf.cpp#L2268-L2285)), after clamping `tri->verts[v].color[k] < md5joints.Num()`, verify descending weight order & `sum == 255`; if any vertex violates invariants (e.g., hand-authored/corrupt binary), re-sort `(color2, color)` in place + normalize or mark the surface's `BuildSurfaceSkinBounds` result **`TSB_UNTRUSTED`**.

---

## 3. Per-Surface Tight Skinning Bounds (`BuildSurfaceSkinBounds`)

Shared helper invoked during load/binary-load on both `idRenderModelMD5` and `idRenderModelGLTF`:
- For each surface `s`:
  - Accumulate the set of active joint indices `{ j | vertex v has color2[k] > 0 && color[k] == j }` (ignoring lanes with `color2[k] == 0`!) and compute the tight rest-pose bounding sphere/box radius per active joint around that joint's bind-pose origin in `invertedDefaultPose` (matching MD5 `maxJointVertDist` refinement per surface).
  - **Edge case (`numMeshJoints == 0` or zero valid joints):** If a surface on a rigged container has `numMeshJoints == 0` (no bound joints / empty weights), populate a tight static rest-pose bounding box if rigid-root-bound OR mark **`TSB_UNTRUSTED`** so `WP-CQ3` falls back cleanly to whole-model bounds without indexing out of bounds.
  - Cache per-surface joint bitmask/index list + max radius (`surfaceSkinBounds_t`) on the static model archetype for `O(1)` per-surface world-bound projection inside `TraceSurfaceBounds()` (`WP-CQ3`).

---

## 4. glTF Tangent Preservation, Merging & Destructor Fixes

1. **Pre-Scan Tangent Validity & `GetGltfStagingGroup` Key ([Model_gltf.cpp:3795-3825](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/Model_gltf.cpp#L3795-L3825)):**
   - Pre-scan each primitive's `TANGENT` accessor / finite non-zero length validity (`primAllTangents`) **BEFORE** calling `GetGltfStagingGroup(...)`.
   - Key staging groups by **`( shader, generateNormals, hasTangents )`** — explicitly omitting `skinIndex` from the staging group key so compatible geometry groups deterministically while **never** merging a primitive with authored MikkTSpace tangents into one without tangents!
   - Preserve authored glTF `TANGENT` attributes across primitive chunking / splitting (`R_DeriveTangents` / `FinishSurfaces` skipped/scoped cleanly for surfaces that carry complete authored tangents, keeping bit-identical normal mapping).
2. **`r_gltfMergeSkinnedSurfaces` (`CVAR_RENDERER | CVAR_BOOL`, default `0`):**
   - When `1`, merges same-material rigged glTF primitives sharing `(shader, generateNormals, hasTangents)` during load, then recomputes unified `surfaceSkinBounds`.
   - Remains **default `0`** until `WP-U0` (`skinCensus`) demonstrates net benefit vs `WP-CQ3` per-surface trace culling (merging multiple limbs into one surface widens per-surface collision AABBs).
   - *Explicit Non-Claim:* Even with `r_gltfMergeSkinnedSurfaces 1`, skinned glTF models remain `DM_CACHED` with per-surface `0`-based `triIndex_t` buffers and **cannot** merge via `RB_JoinTouching` (`WP-SK2`).
3. **Destructor Cleanup (`Model_gltf.h` / `Model_gltf.cpp`):**
   - Declare and implement explicit `virtual ~idRenderModelGLTF()` to release any allocated skinning-bound / glTF staging resources deterministically on `PurgeModel`, `reloadModels`, and shutdown.

---

## 5. Verification & Rollback

- **Gate F2-A (Weight & Bound Parity):** Load every base & mod `.bgltf` and `.md5mesh` asset in the test suite: assert 100% of vertices satisfy `color2[0] >= color2[1] >= color2[2] >= color2[3]`, `sum == 255`, `color[k] == 0` whenever `color2[k] == 0` (or unused), and per-surface `TraceSurfaceBounds` strictly encloses 100% of CPU-skinned triangles (`0` violations under `r_traceVerify 1`).
- **Gate F2-B (v108 Cache Rejection & Merge Determinism):** Place an existing `v108` `.bgltf` cache on disk -> verify clean regeneration to `v109`. Toggle `r_gltfMergeSkinnedSurfaces 0 -> 1` -> verify cache rebuild instead of stale hit, and verify authored glTF tangents survive chunking unchanged.
- **Rollback:** Set `r_gltfMergeSkinnedSurfaces 0` (already default `0`). Revert `GLMB_VERSION` if rolling back binary cache changes alongside `WP-SK1.2`.

---

## 6. Not Verified

- Actual `.bgltf` vertex weight distribution on user/mod glTF assets in the workspace (verified via `Model_gltf.cpp` source inspection; live corpus scan happens at Gate F2-A).
- Whether any `.bgltf` asset relies on `MD5B_VERSION` sidecar behavior (only checked `Model_gltf.cpp:52, 1225-1315, 2255-2300, 3795-3825` & `Model_md5.cpp:864, 976`).
