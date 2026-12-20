# `WP-CQ1` — World-Space & Early-Out Bounds Culling + Exact-Match `Clip.h`

**Track:** 2 (Collision Query Pipeline — Static & Dynamic Clip Culling)  
**Priority / Order:** **4th (After `WP-U0` Baseline + `WP-F1`)**  
**Primary Owners:** `neo/d3xp/physics/Clip.h`, `neo/d3xp/physics/Clip.cpp`, `neo/cm/CollisionModel.h`, `neo/cm/CollisionModel_trace.cpp`

---

## 1. Objective & Design Basis

Eliminate expensive `idCollisionModelManager` narrowphase calls on broadphase clip candidates that cannot physically intersect the swept trace volume:
1. Build an exact world-space swept trace AABB and exact-match rotated-margin box test around `clipModel->GetBounds()` + `clipModel->GetOrigin()` + `clipModel->GetAxis()`.
2. Keep **zero false misses** (`cullViolation == 0`) verified both analytically against arbitrary 45° rotated queries (independently confirmed by both Neon and Carbon against Neon R1's 45° cube counterexample!) and empirically via `g_clipCullVerify 1` + `clipTraceTest`.

---

## 2. Exact Culling Mathematics & Guards (Stage 2 Confirmed)

### 2.1 Infinite-Line Rotated-Margin Slab Test (45° Counterexample Safe)
- Given swept query `(start, end, trm, trmAxis)` and candidate `idClipModel`:
  - Expand `trm` local bounds **`trmCache_t`** by **`1e-3f`** uniformly at cache build time (so float/SSE rounding on non-axial axes never shrinks below true support!).
  - Transform query bounds into candidate space cleanly using **`localAbsExtent + worldMargin`** (NOT raw half-extents of unrotated `trm` alone!): specifically, compute the candidate's rotated world OBB mapped bounds / separating slab test including infinite-line slab clipping on `[0, 1]` plus conservative **`1e-3f + scale-safe`** margin derived from `|axis|` columns (`|a_i| · trmHalfExtent` + `worldMargin`).
  - Both Neon and Carbon Stage 2 reviews verified this exact rotated-margin formulation cannot false-cull the 45°-rotated cube-on-cube grazing case identified in collision R1.

### 2.2 Stage 2 Fixes Applied
1. **Finite World Coordinate Guard (`< 131072.0f`):**
   - Bypass fast bounds culls and fall straight through to narrowphase whenever any input coordinate satisfies:
     `max(|lo|, |hi|, |start|, |end|) >= 131072.0f` (or non-finite `NaN` / `Inf`).
   - Prevents float32 overflow/catastrophic cancellation on out-of-world probes or `WORLD_SIZE` boundary objects.
2. **Out-of-Line `idClipModel::TraceBounds` in `Clip.cpp` (`mdl == NULL` Safe):**
   - Keep declaration in [Clip.h:400-443](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/d3xp/physics/Clip.h#L400-L443) clean and implement `idClipModel::TraceBounds` **out-of-line in `Clip.cpp`**.
   - Handle **`mdl == NULL`** safely (e.g., render-model-only `idClipModel` backed by `renderModelHandle` rather than `cmHandle_t`): fall back cleanly to `bounds` instead of dereferencing null `cmHandle` or failing to update `absBounds`.
   - Reset **`temporaryClipModel.traceModelIndex = -1`** on construction and re-use so temporary/pooled clip models never inherit stale trace-model cache indices!
3. **`g_clipCullVerify` Evaluates Candidates Once:**
   - Inside verification mode (`g_clipCullVerify 1`), evaluate each broadphase mesh/clipModel candidate **once** per query (recording cull decision without mutating or double-stepping stateful iteration/random/material state), then cross-check the narrowphase result against the cull decision cleanly so `cullViolation` never triggers spuriously or masks double-evaluation drift.
4. **Expanded `clipTraceTest` Suite:**
   - Include generators for:
     - 45°-rotated boxes, cylinders, dodecahedrons, and capsules against rotated clip models at grazing distances `[0, 1e-4, 1e-2]` units.
     - Zero-extent point rays (`trm == NULL`), collinear axial grazes, very long cross-map sweeps.
     - Out-of-world boundary queries (`>= 131072.0f`) and `mdl == NULL` render-model `idClipModel` instances.

---

## 3. CVars & Controls

| Name | Flags | Default | Description |
|---|---|---|---|
| `g_clipCull` | `CVAR_GAME \| CVAR_INTEGER` (`0..1`) | **`1`** (after Gate 4 pass; `0` during baseline) | Enables swept world/local bounds early-out culling in `idClip`. |
| `g_clipCullVerify` | `CVAR_GAME \| CVAR_BOOL` | **`0`** | Runs full narrowphase on culled candidates in disjoint verify mode (`WP-U0`), counting any missed hit as `cullViolation` and logging offending entity/trace. |
| `clipTraceTest` | `CMD_FL_GAME` | command | Runs deterministic synthetic + map-sampled exact-match stress harness covering all generators above. |

---

## 4. Verification & Rollback

- **Gate 4 (Updated per Stage 2 Review):**
  1. Run `clipTraceTest` -> **0 mismatches**, **0 finite-world bound panics**, **0 `mdl == NULL` nulls**.
  2. Run full active combat/ragdoll gameplay soak with `g_clipCull 1`, `g_clipCullVerify 1`, `g_clipProfile 2`: verify **`cullViolation == 0`** across >= 100k queries while disjoint `cullActiveCulled` / `cullDryCulled` tallies remain exact.
  3. Record post-`WP-CQ1` `clipCensus` delta against `WP-U0` baseline before unlocking `WP-CQ2`.
- **Rollback:** Runtime toggle `g_clipCull 0` immediately bypasses all `WP-CQ1` culling with zero reload.

---

## 5. Not Verified

- Measured `clipCensus` cull percentage across maps (pending `WP-U0` baseline + Gate 4 soak run).
