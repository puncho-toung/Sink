# WP-AD2 Verification & Benchmark Summary

- **Scope:** Sub-Phase B1 (`64 B` manually 64-B-aligned `renderEntityCullHot_t`, forward `uint32 areaEntities[]` with top-bit tombstone & order-preserving compaction, `64 B` `areaReference_t`, `SsrRtPass_frontend.cpp` offscreen-safe gather, `r_lightGatherGrid` port, E1/E2/E3 + decal + atomic `r_modelReloadGen` sync) + Sub-Phase B2.1 (`viewDef_t` `256 B` chunked `lightContactLists` side table keeping `sizeof(viewLight_t) == 1264`, 3-pass exact-order `preContactedLights`) + Sub-Phase B2.2 (Two-Lane `R_AddModelBatch` registered with `REGISTER_PARALLEL_JOB`).
- **Deferred:** Sub-Phase B2.3 (`r_poseBatchSort` / `R_RunPoseBatchJob`) remains cleanly deferred until sibling `WP-F1` (`R_RunViewEntityCallbacks`) merges.
- **Branch:** `aas-dod-ad2` (off `aas-dod-ad1` @ `b6248326`) in `W:\NecroGame\claudespace\rbdoom-ad0`
- **Modified files (12):** `RenderCommon.h`, `RenderWorld_local.h`, `RenderSystem_init.cpp`, `Model.cpp`, `Model_md5.cpp`, `RenderWorld.cpp`, `RenderWorld_defs.cpp`, `RenderWorld_load.cpp`, `RenderWorld_portals.cpp`, `tr_frontend_addlights.cpp`, `tr_frontend_addmodels.cpp`, `Passes/SsrRtPass_frontend.cpp`
- **Raw logs & CSVs:** `W:\sandbox\temp\ad2-gates\`

---

## Gate AD2-1 — Forward-Order, Counter, Compaction & Reload Parity (`r_areaEntityPack 1 r_areaEntityVerify 1`)

- `s2b0d400/cE0N0` + `testSpawnFill 8000` + `r_useEntityPortalCulling 1 & 2` + `r_lightGatherGrid 64` + runtime `0→1` toggle + retained-map reload (`FreeDefs()`): **`EXITCODE=0`, `0` verify mismatches**.
- `r77/om64k_strip_d200` (active AI/movers + 192 solid props) + `openmap/om32k_split_d740` (15,933 entities, `cullMode 1 & 2`): **`EXITCODE=0`, `0` verify mismatches**.
- Exact A/B scene invariants (`om32k_split_d740`, 240 measured frames): `draws = 1,336`, `tris = 189,228`, `viewEntities = 6,910`, `viewLights = 94`, `drawSurfs = 586`, `lightRefsWalked = 52,349` — **0.00% delta**.

---

## Gate AD2-2 — Measured Frontend Speedup

### 1. `r_frontendCensus` (`r_areaEntityPack 0` vs `1`, `r_areaEntityVerify 0`)

| Fixture | Metric | `r_areaEntityPack 0` | `r_areaEntityPack 1` | Speedup / Reduction |
|---|---|---:|---:|---:|
| `om32k_split_d740` (1s steady-state) | `areaView` | 2.987 ms/f | **2.059 ms/f** | **-31.1%** |
| `om32k_split_d740` (1s steady-state) | `lights` | 2.364 ms/f | **1.410 ms/f** | **-40.4%** |
| `om32k_split_d740` (1s steady-state) | `models` wall | 4.106 ms/f | **3.068 ms/f** | **-25.3%** |
| `om32k_split_d740` (1s steady-state) | `addSingleModelJobs` | 9,871.0 / f | **721.0 / f** | **13.7x fewer jobs** |
| `om32k_split_d740` (1s steady-state) | `sumJobMs` | 18.865 ms/f | **12.691 ms/f** | **-32.7% (-6.17 ms/f)** |
| `om32k_split_d740` (1s steady-state) | `vlScans` (`vlHits`) | 1,135,165 / f | **9,318 / f (9,318 hits)** | **121.8x fewer (0 misses)** |
| `om32k_split_d740` (1s steady-state) | `vlScanMs` | 7.231 ms/f | **0.694 ms/f** | **10.4x faster (-6.54 ms/f)** |
| `r77/om64k_strip_d200` (1s steady-state) | `addSingleModelJobs` | 2,177.0 / f | **353.0 / f** | **6.2x fewer jobs** |
| `r77/om64k_strip_d200` (1s steady-state) | `vlScans` / `vlScanMs` | 474,586 / 2.733 ms | **2,783 / 0.175 ms** | **170.5x fewer / 15.6x faster** |
| `r77/om64k_strip_d200` (1s steady-state) | `sumJobMs` | 5.691 ms/f | **3.228 ms/f** | **-43.3%** |

### 2. Release Wall-Clock A-B-B-A (`com_mapRowsLog`, `om32k_split_d740`, census `0`, 240 measured frames)

| Metric | `r_areaEntityPack 0` med | `r_areaEntityPack 1` med | Med Delta | Mean Delta |
|---|---:|---:|---:|---:|
| `usFindView` | 3,257.5 us | **2,215.0 us** | **-32.00%** | **-28.95%** |
| `usAddLights` | 2,186.5 us | **1,362.0 us** | **-37.71%** | **-37.92%** |
| `usRF` | 12,022.0 us | **9,758.5 us** | **-18.83%** | **-18.18%** |
| `usGameRF` | 13,471.0 us | **11,163.5 us** | **-17.13%** | **-16.43%** |
| `usFrameBusy` | 15,581.5 us | **13,303.0 us** | **-14.62%** | **-13.96%** |
| `draws` / `tris` / `viewEntities` / `lightRefsWalked` | 1,336 / 189,228 / 6,910 / 52,349 | identical | **0.00%** | **0.00%** |

---

## Default Flip & Fallback Smoke Check
- Flipped `r_areaEntityPack` default `"0" → "1"` in `neo/renderer/RenderSystem_init.cpp`.
- Verified default (`r_areaEntityPack 1`) and fallback (`r_areaEntityPack 0`) smoke runs both exit `0`.
