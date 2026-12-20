# WP-AD3 Verification & Gate AAS-A Telemetry Ledger

- **Worktree:** `W:\NecroGame\claudespace\rbdoom-ad0` (branch `aas-dod-ad3` off `436d4b81` / `aas-dod-ad2`, cleanly modified/uncommitted, 25 modified files, 0 untracked)
- **Build dir:** `W:\NecroGame\claudespace\build-win-ad0` (Release x64, `RBDoom3BFG`, `rbdmap`, `aasrouterbake`, `BUILD_EXIT_CODE=0`, 0 warnings in modified files)
- **Untouched baseline:** `W:\NecroGame\claudespace\build-win-j91m` (`b6b8836d`)
- **Backup executables:** `W:\sandbox\temp\ad3-gates\RBDoom3BFG_ad2.exe`, `W:\sandbox\temp\ad3-gates\rbdmap_ad2.exe`
- **Raw logs:** `W:\sandbox\temp\ad3-gates\run_verify\base\` and `W:\sandbox\temp\ad3-gates\rbdmap_*.log`
- **Default CVar state:** `aas_flatReach` = `"1"` (`CVAR_SYSTEM | CVAR_BOOL | CVAR_INIT | CVAR_NOCHEAT`), `aas_routerLazyStock` = `"1"`, `aas_flatReachVerify` = `"0"` (non-retail only)

---

## 1. Implementation Scope (25 Modified Files)

- **Builder A (12 files â€” `AASFile` flat CSR/SoA + Compiler):** `neo/aas/AASFile.h`, `AASFile_local.h`, `AASFile.cpp`, `AASFile_optimize.cpp`, `AASFile_sample.cpp`, `AASFile_router.h`, `AASFile_router.cpp`, `AASFile_vis.cpp`, `neo/tools/compilers/aas/AASBuild_file.cpp`, `AASCluster.cpp`, `AASReach.cpp`, `AASBuild.cpp`
  - Flat CSR arrays on `idAASFile`: `reachHot` (`16 B`), `reachCold` (`28 B`), `revReachHot` (`16 B`), `reachSpecial` (`aasReachSpecial_t`), `areaFirstReach`, `areaFirstRevReach`; `AAS_REACH_NONE = 0xFFFFFFFFu`.
  - Exact `I-ORDER-FWD` and post-validation `I-ORDER-REV` parity with stock `ParseAreas` / `LinkReversedReachability` / `Write`, `num > 0xFFFF` refusal, per-area `specialReaches` reversal, `Condense()`, `MemorySize()`, `DeleteReachabilities()`, `Clear()`, `legacyReach`/`legacyRevReach` rename (R1-A7), `FlattenReachabilities()` wired at all 4 `AASBuild.cpp` sites (`:1308, :1339, :1445, :1454`).
  - `idAASRouterMap` migrated to `reachId`; `AASVis_FillData` and `AreaReachableGoal` ported to flat CSR.
- **Builder B (13 files â€” Game/AI Walkers, Immutable Overlays, Lazy Travel Times & `aasFlatTest`):** `neo/d3xp/ai/AAS.h`, `AAS_local.h`, `AAS.cpp`, `AAS_routing.cpp`, `AAS_pathing.cpp`, `AAS_router.h`, `AAS_router.cpp`, `AAS_debug.cpp`, `AAS_vis.cpp`, `AI_navigation.cpp`, `AI_combat.cpp`, `neo/d3xp/gamesys/SysCmds_tools.cpp`, `SysCmds.cpp`
  - Removed dead `aasPath_t::reachability`; added `aasReachInfo_t`, `RouteToGoalAreaId`, `GetReachabilityInfo` across all 12 callers; migrated `idAASRouter` to `std::vector<uint32> edgeReachId`; ported all 39 game walkers.
  - Immutable `idAASFile`: runtime obstacle and invalidation bits moved to `idAASLocal::reachDisableCount[]` + `reachRuntimeInvalid[]` + `EffectiveReachTravelType()` (zero writes to `idAASFile`, exact stock `byte` polarity).
  - Split `CalculateAreaTravelTimes()` into eager validation + portal `SetPortalMaxTravelTime` (including `maxt == 0`) and per-area lazy fill under `aas_routerLazyStock 1` (`AreaTravelTimeNoStat` preserving `travelSaturated`, never allocating from `FindNearestGoal`, reporting `0 B` in `RoutingBytes()` / `aasLoadCensus` when unallocated).
  - Added `!ID_RETAIL` `aasFlatTest` parity harness covering `routerMap` (walk + fly), `wallQuads`, `findNearest`, `clusterCache` (16 floods), `routeSanity`, obstacle toggle/restore, and FNV-1a `immutableHash`.

---

## 2. Adversarial Code Reviews (Gemini Carbon High + Claude Fable 5.2 Max `ultrathink`)

- **Blockers:** **0** (both reviewers).
- **Actionable Majors & Minors Fixed Before Gate Verification:**
  - **Carbon M1 + Fable M2 (runtime `aas_flatReachVerify 1` toggle safety & honest test reporting):** Added `legacyReachBuilt` / `HasLegacyReach()`, gated all verify blocks (`AASFile_router.cpp`, `AASFile_sample.cpp`, `AAS_routing.cpp`), forced `keep = false` on same-map reload when verify is enabled without legacy data, made `aasFlatTest` report explicit `PARTIAL` / counts, and added fly flag-set (`TFL_WALK | TFL_FLY | TFL_AIR`) coverage. Verified via `m1_reload` test.
  - **Carbon M2 (shutdown obstacle ordering):** Moved `RemoveAllObstacles()` before `ShutdownRouting()` in `idAASLocal::Shutdown()` (`AAS.cpp`) and NULL-guarded `areaCacheIndex`/`portalCacheIndex` in `RemoveRoutingCacheUsingArea()`.
  - **Fable M1 (`FindNearestGoal` non-saturating float rounding):** Restored exact stock rounding (`t += ( targetDist - dist ) * 10;` in legacy; `( unsigned short )( ( float )t + ( targetDist - dist ) * 10 )` in flat/test copies) when `aas_saturateTravelTime 0`.
  - **Minors:** Refused duplicate `"areas"` block in `ParseAreas`, warned on failed lazy `Mem_Alloc`, removed unused `GetAreaReachabilityLegacy`, direct `curUpdate->areaTravelTimes[i]` read in `UpdateAreaRoutingCache`, `clusterCache` stock parity in `RouteToGoalAreaId`, flushed all `obsTouchedAreas` caches in `aasFlatTest`, fixed `aas_flatReachVerify` help text, and added `WP-AD7` ordering note on `FlattenReachabilities`.
  - **Fable M3 (note for user):** `aas_routerLazyStock 1` keeps load-time travel-time deferral even when `aas_router 0` per `WP-AD3.md`; both eager (`aas_routerLazyStock 0`: `678.1 ms` / `144.08 MB` across 6 `om64k` hulls) and lazy (`aas_routerLazyStock 1`: `46.65 ms` / `0.00 MB`) were measured below.

---

## 3. Gate AAS-A.1 â€” Runtime Parity (`aas_flatReach 1` + `aas_flatReachVerify 1` + `aasFlatTest`)

| Test / Fixture | Verdict | `routerMap` (walk+fly) | `wallQuads` | `findNearest` | `clusterCache` (16 floods) | `routeSanity` | `obstacle` | `immutableHash` |
|---|---|---:|---:|---:|---:|---:|---:|---|
| `verify_d100` (`s2b0d100/cE0N0`) | **PASS** | 2 checked, 0 diffs | 64 areas, 0 diffs | 32 queries, 0 diffs | 16 floods, 0 diffs | 32 pairs | 2 caches, 12 marked, 0 diffs | `0x15107ab314759a2f` **MATCH** |
| `verify_d400` (`s2b0d400/cE0N0`) | **PASS** | 2 checked, 0 diffs | 64 areas, 0 diffs | 32 queries, 0 diffs | 16 floods, 0 diffs | 32 pairs | 2 caches, 20 marked, 0 diffs | `0x4fee726eaed7c5a4` **MATCH** |
| `verify_q21` (`composed/s2b0q21lite_composed`) | **PASS** | 2 checked, 0 diffs | 64 areas, 0 diffs | 32 queries, 0 diffs | 16 floods, 0 diffs | 32 pairs | 2 caches, 8 marked, 0 diffs | `0x78001b82ffc0f213` **MATCH** |
| `verify_r77` (`r77/om64k_strip_d200`) | **PASS** | 2 checked, 0 diffs | 64 areas, 0 diffs | 32 queries, 0 diffs | 16 floods, 0 diffs | 32 pairs | 2 caches, 9 marked, 0 diffs | `0xbbc999a74ba72a12` **MATCH** |
| `verify_om32k` (`openmap/om32k_split_hull`) | **PASS** | 2 checked, 0 diffs | 64 areas, 0 diffs | 32 queries, 0 diffs | 16 floods, 0 diffs | 32 pairs | 2 caches, 60 marked, 0 diffs | `0x39b05fdbc96f3653` **MATCH** |
| `m1_reload` (`s2b0d400/cE0N0` runtime toggle + reload) | **PASS** | Toggle without legacy -> `PARTIAL` (no crash, hash `MATCH`); same-map `devmap` reload -> full `PASS` | â€” | â€” | â€” | â€” | â€” | **MATCH** |
| `route_flat0` vs `route_flat1` (`d400` + `r77`, `aas_saturateTravelTime 1` & `0`) | **PASS** | `ROUTE_PARITY_EXACT=True` (`42/42` lines identical) | â€” | â€” | â€” | â€” | â€” | â€” |
| `verify_om64k` (`openmap/om64k_split_hull`, 6 hulls) | **Load + RouterMap PASS** (600s timeout inside 32 giant-cluster floods) | Walk (`916,227` edges) & Fly (`2,908,068` edges) **0 diffs**; all 6 hulls passed `ParseAreas`, `AreaReachableGoal`, and `CalculateAreaTravelTimes` verify with **0 errors** | â€” | â€” | Timed out at 600s during 16x2 giant-cluster floods on 329k areas | â€” | â€” | â€” |

---

## 4. Lazy-Router Zero-Byte Proof (`aas_router 1` + `aas_routerLazyStock 1`)

| Fixture (`.aas48`) | Routes Run (`aasRoute`) | Router Asks Answered (`with route`) | `areaTravelTimes` Before | `areaTravelTimes` After |
|---|---|---:|---:|---:|
| `openmap/om32k_split_hull` | `4004 -> 54198` (163 hops), `54198 -> 76621` (124 hops) | **289 / 289** | `0 area travel times (0 KB)` | **`0 area travel times (0 KB)`** |
| `openmap/om64k_split_hull` | `1407 -> 71174` (181 hops), `71174 -> 195424` (163 hops) | **346 / 346** | `0 area travel times (0 KB)` | **`0 area travel times (0 KB)`** |

---

## 5. `om64k_split_hull` (All 6 Hulls) Telemetry vs Phase 0 Baseline (`WP-AD0`)

| Metric (6-Hull Total / `.aas48`) | Phase 0 Stock (`WP-AD0`) | `WP-AD3` Flat Eager (`aas_routerLazyStock 0`) | `WP-AD3` Flat Lazy (`aas_routerLazyStock 1`, default) | Improvement (Lazy vs Phase 0) |
|---|---:|---:|---:|---:|
| `parseTotalUs` (6 hulls) | 20,216.0 ms | 13,872.7 ms | **14,175.4 ms** | **-29.9% (`-6.04 s`)** |
| `parseTotalUs` (`.aas48`) | 4,942.9 ms | 3,339.6 ms | **3,323.9 ms** | **-32.8% (`-1.62 s`)** |
| `linkRevReachUs` (6 hulls) | 182.0 ms | 65.3 ms | **67.6 ms** | **-62.9% (2.69x faster)** |
| `calcTravelTimesUs` (6 hulls) | 1,171.1 ms | 678.1 ms (-42.1%, 1.73x) | **46.65 ms** | **-96.0% (25.1x faster)** |
| `calcTravelTimesUs` (`.aas48`) | 613.3 ms | 371.4 ms | **7.84 ms** | **-98.7% (78.2x faster)** |
| `travelTimesBytes` (6 hulls) | 144.08 MB | 144.08 MB | **0.00 MB (`0 B`)** | **-100.0% (`-144.08 MB`)** |
| `reachHeapBytesEst` (6 hulls) | 515.01 MB raw (~870+ MB MSVC heap) | 444.27 MB contiguous | **444.27 MB contiguous** | **-13.7% raw / ~-48% real heap** |
| `reachHeapBytesEst` (`.aas48`) | 199.68 MB raw (~341 MB MSVC heap) | 168.92 MB contiguous | **168.92 MB contiguous** | **-15.4% raw / -50.5% real heap** |
| `freeAasUs` (6 hulls) | 737.1 ms | **103.4 ms** | **109.0 ms** | **-85.2% to -86.0% (6.8xâ€“7.1x faster)** |
| `freeAasUs` (`.aas48`) | 223.2 ms | **31.1 ms** | **33.6 ms** | **-84.9% to -86.1% (6.6xâ€“7.2x faster)** |

---

## 6. Gate AAS-A.2 â€” Byte-Identical Compiler SHA-256 Parity (`build-win-j91m` vs `build-win-ad0`)

All **20 / 20** generated files matched byte-for-byte (`ALL_MATCH=True`), and `W:\NecroGame\NecroGameBuild\base\maps\` was verified clean (`0` remaining `ad3_*` files):

| Command / Artifact | Size (bytes) | SHA-256 (prefix) | Parity |
|---|---:|---|---|
| `rbdmap runAAS ad3_d400.aas48` | 13,186,212 | `7022C20243AB7C67` | **EXACT MATCH** |
| `rbdmap runAAS ad3_d400.aas48.aasvis` | 1,904,818 | `0727E811B47CB63A` | **EXACT MATCH** |
| `rbdmap runAAS ad3_d400.aas96` | 7,840,481 | `B548877C3210C814` | **EXACT MATCH** |
| `rbdmap runAAS ad3_d400.aas96.aasvis` | 1,915,254 | `98DD3BB911B0D56A` | **EXACT MATCH** |
| `rbdmap runAAS ad3_om32k.aas48` | 109,817,851 | `0B749AFB62FCEC41` | **EXACT MATCH** |
| `rbdmap runAAS ad3_om32k.aas48.aasvis` | 16,179,820 | `4D4B72D02AA91816` | **EXACT MATCH** |
| `rbdmap runAAS ad3_om32k.aas96` | 69,737,744 | `A76BAFB000523DE8` | **EXACT MATCH** |
| `rbdmap runAAS ad3_om32k.aas96.aasvis` | 16,422,436 | `65DAD7725CD21F10` | **EXACT MATCH** |
| `runReach ad3_d400.aas48` | 10,255,125 | `F461F54C5E2C9D16` | **EXACT MATCH** |
| `runReach ad3_d400.aas48.aasvis` | 958,307 | `DCD19220C24C0DD1` | **EXACT MATCH** |
| `runReach ad3_d400.aas96` | 7,501,731 | `64334C0BA9FE3D3B` | **EXACT MATCH** |
| `runReach ad3_d400.aas96.aasvis` | 960,956 | `5BFD68900DEA44A9` | **EXACT MATCH** |
| `runReach ad3_om32k.aas48` | 84,793,872 | `92C532E9B5F09D3E` | **EXACT MATCH** |
| `runReach ad3_om32k.aas48.aasvis` | 8,860,250 | `DBD3EB88FFFF97EA` | **EXACT MATCH** |
| `runReach ad3_om32k.aas96` | 66,675,835 | `9906DF3122906520` | **EXACT MATCH** |
| `runReach ad3_om32k.aas96.aasvis` | 8,933,123 | `5F15C046BDC4C480` | **EXACT MATCH** |
| `rbdmap routerMap ad3_d400.aas48.walk.rtg` | 703,125 | `6C0FB5A6499FE821` | **EXACT MATCH** |
| `rbdmap routerMap ad3_d400.aas48.fly.rtg` | 2,082,021 | `8F85CD6421F83D1D` | **EXACT MATCH** |
| `rbdmap routerMap ad3_d400.aas96.walk.rtg` | 711,519 | `EFF5A47B26BE313E` | **EXACT MATCH** |
| `rbdmap routerMap ad3_d400.aas96.fly.rtg` | 711,519 | `987A22B70BBCF7D3` | **EXACT MATCH** |

---

## 7. Post-Flip Default (`aas_flatReach` = `"1"`) vs Fallback (`0`) Smoke Verification

- Flipped `aas_flatReach` default `"0" -> "1"` in `neo/aas/AASFile.cpp:40` and rebuilt `RBDoom3BFG`, `rbdmap`, `aasrouterbake` (`BUILD_EXIT_CODE=0`, 0 warnings).
- **Default launch (no `+set aas_flatReach`):** `"aas_flatReach" is:"1" default:"1"`, `EXIT=0`.
  - `s2b0d400/cE0N0.aas48`: `reachHeapBytesEst=5.16 MB` (vs `6.10 MB`), `file size=8776 KB` (vs `9738 KB`), `calcTravelTimesUs=1.37 ms` / `travelTimesBytes=0.00 MB` at load (vs `15.09 ms` / `2.12 MB`), `freeAasUs=0.41 ms` (vs `6.75 ms`, **16.4x faster**).
  - `r77/om64k_strip_d200.aas48`: `reachHeapBytesEst=6.55 MB` (vs `7.73 MB`), `file size=12265 KB` (vs `13478 KB`), `calcTravelTimesUs=1.90 ms` / `0 area travel times (0 KB)` (vs `30.14 ms` / `5776 KB`), `freeAasUs=0.58 ms` (vs `8.85 ms`, **15.3x faster**).
- **Fallback launch (`+set aas_flatReach 0`):** `"aas_flatReach" is:"0" default:"1"`, `EXIT=0`.
- **Multi-hop `aasRoute` parity (`s2b0d400` + `r77`, `aas_saturateTravelTime 1` & `0`):** `ROUTE_PARITY_EXACT=True` (**42/42 lines identical**, including 17-hop routes arriving at area 500 with travel time `861`).
