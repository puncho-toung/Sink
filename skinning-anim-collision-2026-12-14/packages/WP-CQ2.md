# `WP-CQ2` — Flat Spatial Index on Static Clip Sectors

**Track:** 2 (Collision Query Pipeline — Broadphase Spatial Partitioning)  
**Priority / Order:** **5th (After `WP-CQ1` Gate 4 passes)**  
**Primary Owners:** `neo/d3xp/physics/Clip.h`, `neo/d3xp/physics/Clip.cpp`

---

## 1. Objective

Replace recursive BSP `clipSector_t` tree traversal on every `ClipModelsTouchingBounds` / `Translation` / `Rotation` / `Contents` / `Contacts` query with a **dense flat 2D/3D cell spatial index** over static `clipSectors` — cutting pointer-chasing cache misses and redundant sector node visits while remaining 100% deterministic and exact-match identical to legacy `clipSectors` traversal.

---

## 2. Architecture & Stage 2 Fixes

### 2.1 Dense Flat Cell Index Over `clipSectors`
- At `idClip::Init()` / sector build time (`CreateClipSectors_r`), compute the world XY (or bounded 3D) coarse uniform grid covering the map's static clip sectors.
- Store for each flat cell:
  - Contiguous slice `(firstSectorIdx, numSectors)` into a dense flat array mapping directly to non-empty `clipSector_t*` leaves / spanning sector lists (plus an oversized-bounds list if any dynamic clipModel spans excessive cells).
- During `ClipModelsTouchingBounds` / query setup:
  - Clamp query AABB `(bounds[0], bounds[1])` to active world grid extents (bypassing flat grid and falling back to full sector traversal if coordinates fail the `WP-CQ1` `< 131072.0f` finite bound guard).
  - Step integer grid range `[minCell..maxCell]` directly, visiting each unique `clipSector_t` once (`clipCount` stamp deduplication) in deterministic order.
- Maintain legacy `clipSector_t` links intact so editor/debug draw, `WP-CQ4` thread-local stamp tables, and instant rollback (`g_clipSectorGrid 0` or compile/runtime toggle) remain lossless.

### 2.2 Stage 2 Review Fixes (Mandatory)
1. **`Shutdown()` NULL Guard:** Guard **`clipSectors != NULL`** inside `idClip::Shutdown()` (and any cleanup/reset path) before freeing or reading flat-index side tables — prevents NULL dereferences on main-menu/ded-server exit when no map loaded `clipSectors`.
2. **Clean Helper Wrapping & `:1066` Warning Fix:** Encapsulate flat-grid vs tree-walk comparison inside a scoped helper cleanly without variable-shadowing or unused-branch compiler warnings at `Clip.cpp:1066` under `g_clipSectorVerify 1`.
3. **No 256 KB Stack Buffer:** Allocate the **`256 KB` `g_clipSectorVerify` comparison scratch buffer** from explicit persistent/heap storage (member/unique allocation initialized on verify enable, freed cleanly on shutdown) — **NEVER** allocate `256 KB` on the call stack!
4. **Safe `clipSectorTest` Cleanup:** Spawn test/probe clip models in `clipSectorTest` with **`persistantThroughSave = false`** (or explicit transient cleanup on test exit) so running the command never leaks objects across savegames or map reloads.

---

## 3. CVars & Commands

| Name | Flags | Default | Description |
|---|---|---|---|
| `g_clipSectorGrid` | `CVAR_GAME \| CVAR_INTEGER` (`0..1`) | **`1`** (after Gate CQ2 pass) | Enables flat spatial grid lookup over `clipSectors`. |
| `g_clipSectorVerify` | `CVAR_GAME \| CVAR_BOOL` | **`0`** | Compares flat-grid touched clipModel set against legacy recursive `clipSector_t` walk per query (`0` diffs allowed). |
| `clipSectorTest` | `CMD_FL_GAME` | command | Deterministic sweep across grid boundaries, negative coords, out-of-world probes, large overlapping entities, and shutdown/restart transitions (`persistantThroughSave = false`). |

---

## 4. Verification & Rollback

- **Gate CQ2-A:** Clean build with zero warnings at `Clip.cpp:1066`; `clipSectorTest` reports `0` differences; `Shutdown()` passes ASan/UBSan from main menu (never loaded map) AND after map load/unload.
- **Gate CQ2-B:** Full map gameplay soak with `g_clipSectorVerify 1`, `g_clipProfile 2`: assert **0 diffs** between flat-grid and recursive BSP results, and confirm net sector-visit / query CPU tick reduction in `clipCensus`.
- **Rollback:** Set `g_clipSectorGrid 0` (immediate runtime fallback to recursive `clipSector_t`).

---

## 5. Not Verified

- Grid cell size sweet spot across large open maps vs tight interiors (tuned against `WP-U0` `clipCensus` sector histograms).
- Static stack-depth impact on Win64/Linux before the 256 KB buffer fix (identified in Stage 2 review; explicitly fixed in spec above).
