# `WP-CQ5` — Optional Meshlet BVH & 4-Wide SIMD Narrowphase (Research Track)

**Track:** 2 / Research (Deferred Optimization)  
**Priority / Order:** **12th (Last — STRICTLY GATED on SinkX M5, `WP-CQ3`, `WP-CQ4`, AND `WP-U0` Leaf Census)**  
**Primary Owners:** `neo/cm/`, `neo/renderer/tr_trace.cpp`

---

## 1. Go / No-Go Prerequisites (Non-Negotiable Gates)

`WP-CQ5` MUST **NOT** be started or merged into the default frame path unless ALL of the following hold:
1. **`SinkX` M5 ("Scale") landed:** Per [plans/sinkx/00-PLAN.md:415](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/sinkx/00-PLAN.md#L415), 4-wide BVH/tree primitives and scale SIMD conventions are established in SinkX **M5** (NOT M0–M4!).
2. **`WP-CQ1..CQ4`, `WP-CQ6`, `WP-F1`, `WP-F2`, and `WP-SK1..SK3` verified green.**
3. **`WP-U0` (`clipCensus`) post-`WP-CQ3` proves collision narrowphase triangle/polygon leaf work remains a material bottleneck** (not already eliminated by `WP-CQ1` + `WP-CQ2` + `WP-CQ3`!).

---

## 2. Design Constraints & Stage 2 Fixes (If Activated)

If `WP-U0` census justifies 4-wide meshlet BVH + SIMD narrowphase:
1. **Meshlet / 4-Wide Static BVH:**
   - Partition high-triangle static collision models and dense surface meshes (`> 64` tris) into cache-friendly 4-wide AABB child clusters (`QBVH` / 4-wide SOA node aligned to 16/32 B for SSE2/AVX2).
   - Intersect 4 child boxes simultaneously per traversal step (`WP-SK3` `com_simdMode`-aware SSE2/AVX2).
   - **Disk Storage Hook ([`WP-CQ6`](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/packages/WP-CQ6.md)):** Persist pre-built 4-wide BVH payloads directly inside the optional `CMBF_SEC_MESHLET_BVH` entry of `WP-CQ6`'s `CMBF` v2 section directory in `<map>.cm` (zero extra sidecar file needed).
2. **Exact-Match Determinism (Mandatory Stage 2 Fixes):**
   - **Ascending `uint32` Primitive-ID Sort & Dedupe:** Because 4-wide BVH traversal and leaf clustering visit triangles in spatial order rather than `0..N-1` load order, tie-breaking on equal-`fraction` overlapping triangles (`epsilon` ties) CAN diverge from legacy linear scan unless canonicalized! Collect candidate/hit primitive IDs cleanly (or sort leaf primitive ranges **ascending by `uint32` `primID` and deduplicate**) BEFORE resolving/tie-breaking final `trace_t` — guaranteeing **100% bit-identical tie-breaking** with baseline `ModelTrace` / `idCollisionModelManager`.
   - **No Bounds Shrinking Below `trmBounds` / Surface Bounds:** Never tighten BVH leaf or internal node AABBs below `WP-CQ1`'s expanded `trmBounds` + `WP-CQ3`'s scale-aware `surfaceBounds` conservative margins (`1e-5f * maxAbsCoord` + `1e-3f`), preventing any SIMD slab float-rounding miss!

---

## 3. Controls & Rollback

- CVar `r_traceMeshletBvh` (`CVAR_RENDERER | CVAR_BOOL`, default `0`) / `cm_simdBvh` (`CVAR_BOOL`, default `0`).
- **Gate CQ5:** Pass `clipTraceTest`, `r_traceVerify 1` (`0` diffs against scalar linear scan), and `WP-U0` net positive ms delta (build + query memory vs saved leaf ms).
- **Rollback:** Toggle CVars to `0`.

---

## 4. Not Verified

- Whether any shipping Doom 3 / RBDoom map exhibits high narrowphase triangle leaf cost *after* `WP-CQ1..CQ3` + `WP-F2` surface culling reduces candidates (unknown until `WP-U0` census runs post-`WP-CQ3`).
- Interaction with SinkX M5 data layout (deferred until SinkX reaches M5 per [plans/sinkx/00-PLAN.md:415](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/sinkx/00-PLAN.md#L415)).
