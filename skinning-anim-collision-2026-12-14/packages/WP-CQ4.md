# `WP-CQ4` — Snapshot Isolation for Parallel Collision & Game-Physics Preparation

**Track:** 2 (Collision Query Pipeline — Parallel Game/Physics Readiness)  
**Priority / Order:** **11th (After `WP-CQ1..CQ3` + `WP-CQ6` + `WP-F1` + `WP-SK1..SK3` foundations; prepares SinkX / multithreaded `idClip`)**  
**Primary Owners:** `neo/cm/CollisionModel_local.h`, `neo/cm/CollisionModel_trace.cpp`, `neo/cm/CollisionModel_translate.cpp`, `neo/cm/CollisionModel_rotate.cpp`, `neo/cm/CollisionModel_contents.cpp`, `neo/d3xp/physics/Clip.cpp`, `neo/renderer/tr_trace.cpp`

---

## 1. Objective

Make `idCollisionModelManager` and `idClip` read-only queries (`Translation`, `Rotation`, `Contents`, `Contacts`, `ModelTrace`) **thread-safe across parallel worker threads** without mutating shared collision geometry or calling unsafe main-thread renderer callbacks from workers.

- **Ordering Note with [`WP-CQ6`](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/packages/WP-CQ6.md):** Landing `WP-CQ6` (`CMBF` v2 / `CMBM` v2) **before** `WP-CQ4` strips `checkcount`, `side`, and `sideSet` from collision files and removes host-`sizeof` `polygonMemory`/`brushMemory` coupling on disk — so refactoring `cm_vertex_t`, `cm_edge_t`, `cm_polygon_t`, and `cm_brush_t` here (adding dense `checkIndex` / dropping shared scratch fields) requires **zero `.cm` or `.bcm` format bump**.

---

## 2. Core Isolation Architecture & Stage 2 Fixes

### 2.1 Per-Query Dense `checkIndex` + Compact Thread-Local Vertex/Edge Side Stamps
Today, collision narrowphase mutates global `cm->checkcount` and shared fields directly on loaded `cm_polygon_t`, `cm_brush_t`, `cm_vertex_t`, and `cm_edge_t` inside `idCollisionModelManagerLocal`.
- **Replace mutable shared stamps with per-worker/per-query context (`cmQueryContext_t`):**
  1. **Dense `checkIndex` on `cm_polygon_t` & `cm_brush_t`:** Assign sequential dense indices (`poly->checkIndex`, `brush->checkIndex`) per collision model at load time (`LoadMap` / `LoadModel`). Each worker holds its own compact flat stamp array (`uint32 checkCount` + `uint32* polyStamps`, `brushStamps`) rather than writing into shared `cm_polygon_t::checkcount` / `cm_brush_t::checkcount`.
  2. **12-Byte Per-Vertex/Edge Plucker Side Cache (`cmSideCacheEntry_t`):** Store `{ uint32 stamp; float side; uint32 sideSet; }` (**12 B** per indexed entry in worker scratch buffer, indexed by dense vertex/edge index) instead of writing `checkcount` / `side` / `sideSet` into shared CM edge/vertex arrays!
  3. **Exact Legacy Fallback:** Single-threaded main-thread callers use a pre-allocated main-thread `cmQueryContext_t` (zero per-query allocation!).

### 2.2 Explicit Blocker Audit & Removal (Stage 2 Verified Complete List)
All mutable global/shared state in collision paths must be migrated to stack / `cmQueryContext_t` / serial prepare:
1. **`neo/d3xp/physics/Clip.cpp:653`** (`trm` / temporary global / shared scratch state).
2. **`neo/d3xp/physics/Clip.cpp:1925`** & **`Clip.cpp:2022`** (shared global query counters / mutable `clipModel` state touched during queries).
3. **`neo/cm/CollisionModel_translate.cpp:972-976`** (shared global Plucker/translate scratch or trace working state).
4. **Shared `checkcount` / edge `side` / vertex `side` in `CollisionModel_*.cpp`** (migrated to `cmQueryContext_t`).
5. **`idClip::clipCount` / `idClipModel::touchCount`:** Replace shared mutable `touchCount` stamp inside `ClipModelsTouchingBounds` with per-worker `touchStamps` indexed by dense clipModel index, OR maintain `touchCount` strictly in single-threaded phase!

### 2.3 Serial-Prepare Snapshot Rule (`ModelTrace` & Dynamic Models)
- **Strict Boundary Before Parallel Physics/Collision Workers Run:**
  - Execute a deterministic serial pre-pass to gather collision snapshots for candidate dynamic/skinned render entities (resolving active `idAnimator` / `ModelCallback` poses and materializing or linking `def->dynamicModel` cleanly on main thread).
  - Inside parallel workers reading `tr_trace.cpp`: workers read strictly from immutable snapshot + mutex-guarded `WP-CQ3` `traceSkinCache_t` (**never** invoking `ModelCallback`, `CreateFrame`, `UpdateEntityDef`, or `InstantiateDynamicModel` inside a worker!).
  - **Null `dynamicModel` Snapshot Rule:** If a worker encounters **`def->dynamicModel == NULL`** (and pose/surface positions are not already resident in `traceSkinCache_t`), treat it cleanly as a **miss / defer-to-serial fallback** rather than trying to materialize `dynamicModel` inside the worker!

---

## 3. Verification & Rollback

- **Gate CQ4-A (TSan Multi-Worker Race Audit):** Run parallel trace stress harness (8+ worker threads firing concurrent `Translation`, `Rotation`, `Contents`, and `ModelTrace` queries against dense static + animated ragdoll maps) under ThreadSanitizer (`-fsanitize=thread`): assert **0 data races**.
- **Gate CQ4-B (Bit-Identical Determinism):** Compare randomized multi-thread query batch output against single-thread baseline query-by-query: **`0` bit differences** in `trace_t` (`fraction`, `endpos`, `endAxis`, `c.normal`, `c.dist`, `c.point`, `c.id`, `c.material`).
- **Rollback:** Execute `idClip` queries on single main-thread `cmQueryContext_t` (parallel fan-out switch `g_clipParallel 0`).

---

## 4. Not Verified

- Exact per-line internals of `CollisionModel_translate.cpp:972-976` and `Clip.cpp:653, 1925, 2022` beyond blocker identification from Stage 2 design & reviews (will be read cleanly right before `WP-CQ4` implementation!).
- Exact worker-pool contention behavior with SinkX task scheduler until SinkX M4/M5 integration.
