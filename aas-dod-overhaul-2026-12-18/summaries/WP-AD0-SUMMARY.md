# WP-AD0 Phase 0 Verification & Baseline Telemetry Ledger

- **Worktree:** `W:\NecroGame\claudespace\rbdoom-ad0` (branch `aas-dod-ad0` off `b6b8836d`, uncommitted)
- **Build dir:** `W:\NecroGame\claudespace\build-win-ad0` (Release x64, DX12+Vulkan+SteamAudio, `RETAIL=OFF`)
- **Untouched baseline:** `W:\NecroGame\claudespace\build-win-j91m` (`b6b8836d`)
- **Raw logs:** `W:\sandbox\temp\ad0-gates\ledger\` (`fixA_s2b0d400.log`, `fixB_r77_strip.log`, `fixC_om32k_d740.log`, `fixD_om64k_hull.log`) and `W:\sandbox\temp\ad0-gates\ab\`

---

## Gate AD0-1 — Zero-Overhead Release A/B Parity (`j91m` vs `ad0`)

- **Fixture:** `devmap openmap/om32k_split_d740` (`15,933` entities, `293` active), off-post pose `setviewpos -12100 -12100 100 0`, 60 warmup frames discarded + 240 measured frames via `com_mapRowsLog`, all census CVars at default `0`.
- **Schedule:** A-B-B-A (`j91m_1`, `ad0_1`, `ad0_2`, `j91m_2`).
- **Note:** Initial A-B-B-A caught a `+3.46%` `usRF` regression from runtime `if (feCensus.active)` branches + RAII scope inside the 1.23M-iter/frame `R_AddSingleModel` loop. Specializing `R_AddSingleModel`, `R_AddSingleLight`, and `AddAreaViewEntities` with C++17 `template<bool FeCensus>` + `if constexpr` eliminated the regression completely.

| Metric | `j91m_1` med | `j91m_2` med | Baseline (A) med | `ad0_1` med | `ad0_2` med | WP-AD0 (B) med | Med Delta | Mean Delta | Verdict |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| `usFrameBusy` | 13,025.5 | 13,140.5 | 13,079.0 | 12,550.5 | 13,524.5 | 13,119.5 | **+0.31%** | **-0.73%** | PASS (`<= 1%`) |
| `usGameRF` | 11,005.0 | 11,144.5 | 11,085.0 | 10,614.0 | 11,529.5 | 11,146.0 | **+0.55%** | **-0.63%** | PASS |
| `usGame` | 1,179.0 | 1,165.5 | 1,170.0 | 1,159.5 | 1,162.5 | 1,160.0 | **-0.85%** | **-1.47%** | PASS |
| `usRF` | 9,811.5 | 9,942.5 | 9,889.5 | 9,435.5 | 10,306.5 | 9,936.5 | **+0.48%** | **-0.53%** | PASS |
| `usRB` | 1,800.0 | 1,790.0 | 1,792.5 | 1,798.0 | 1,796.5 | 1,797.5 | **+0.28%** | **-0.83%** | PASS |
| `usFindView` | 2,532.0 | 2,510.5 | 2,518.0 | 2,476.0 | 2,530.0 | 2,494.0 | **-0.95%** | **-1.51%** | PASS |
| `usAddLights` | 1,827.5 | 1,811.5 | 1,822.0 | 1,792.5 | 1,774.5 | 1,782.0 | **-2.20%** | **-1.91%** | PASS |
| Scene invariants | 1,336 draws / 189,228 tris / 6,910 viewEnts / 94 viewLights | identical | identical | identical | identical | identical | **0.00%** | **0.00%** | EXACT |

---

## Gate AD0-2 — `rbdmap` Byte-Identical `.aas*` Parity & `StoreFile` Speedup

Untouched `build-win-j91m\tools\compilers\Release\rbdmap.exe` vs `build-win-ad0\tools\compilers\Release\rbdmap.exe` (`-nogui +set dmap_phaseTimes 1 +set aas_routerBake 0`):

| Map / Hull | Output Size (bytes) | SHA-256 Parity | Baseline `StoreFile` | WP-AD0 `StoreFile` | Speedup |
|---|---:|---|---:|---:|---:|
| `s2b0d400/cE0N0.aas48` | 13,186,212 | **MATCH (100%)** | 60 ms | 59 ms | -1.7% (1.02x) |
| `s2b0d400/cE0N0.aas96` | 7,840,481 | **MATCH (100%)** | 67 ms | 50 ms | -25.4% (1.34x) |
| `om32k_split_d370.aas48` | 109,817,851 | **MATCH (100%)** | 993 ms | 626 ms | **-37.0% (1.59x)** |
| `om32k_split_d370.aas96` | 69,737,744 | **MATCH (100%)** | 1,049 ms | 641 ms | **-38.9% (1.64x)** |
| `om64k_split_hull.aas48` (`-playerFlood`) | 469,278,051 | **MATCH (100%)** `3BB8FCA7...141F139` | 17,794 ms | 7,401 ms | **-58.4% (2.40x)** |

---

## Gate AD0-3 — Phase 0 Baseline Telemetry Ledger

### 1. AAS Load, Routing & Teardown (`aasLoadCensus 1`)

| Fixture / Hull | Areas | Reachabilities | `parseTotalUs` | `parseReachUs` | `linkRevReachUs` | `finishAreasUs` | `calcTravelTimesUs` | `freeAasUs` | `reachHeapEst` | `travelTimesBytes` | `maxOut / maxIn` |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `s2b0d400/cE0N0.aas48` | 10,159 | 88,874 | 141.6 ms | 49.0 ms | 1.9 ms | 7.0 ms | 15.2 ms | 6.7 ms | 6.10 MB | 2.12 MB | 161 / 161 |
| `s2b0d400/cE0N0.aas96` | 10,042 | 26,078 | 86.9 ms | 15.0 ms | 0.4 ms | 3.2 ms | 3.8 ms | 2.4 ms | 1.79 MB | 0.25 MB | 15 / 15 |
| `r77/om64k_strip_d200.aas48` | 13,644 | 112,574 | 200.1 ms | 54.3 ms | 2.0 ms | 7.3 ms | 28.3 ms | 8.3 ms | 7.73 MB | 5.64 MB | 300 / 300 |
| `om64k_split_hull.aas48` | 329,896 | 2,908,077 | **4,942.9 ms** | 1,670.6 ms | 80.1 ms | 208.7 ms | **613.3 ms** | **223.2 ms** | **199.68 MB** | **99.84 MB** | **400 / 400** |
| `om64k_split_hull.aas96` | 330,415 | 917,738 | 3,035.6 ms | 544.4 ms | 19.9 ms | 110.6 ms | 114.6 ms | 104.3 ms | 63.02 MB | 8.89 MB | 16 / 17 |
| `om64k_split_hull.aas_guardian` | 328,818 | 918,515 | 3,057.0 ms | 548.3 ms | 21.0 ms | 108.1 ms | 111.6 ms | 101.4 ms | 63.07 MB | 8.77 MB | 16 / 16 |
| `om64k_split_hull.aas_mancubus` | 329,856 | 917,528 | 3,052.6 ms | 554.5 ms | 21.2 ms | 109.2 ms | 108.7 ms | 103.4 ms | 63.00 MB | 8.86 MB | 17 / 16 |
| `om64k_split_hull.aas_sabaoth` | 329,147 | 919,777 | 3,085.2 ms | 571.0 ms | 19.4 ms | 108.5 ms | 113.0 ms | 104.7 ms | 63.16 MB | 8.82 MB | 16 / 16 |
| `om64k_split_hull.aas_cyberdemon` | 329,779 | 918,716 | 3,042.6 ms | 543.5 ms | 20.5 ms | 107.2 ms | 109.9 ms | 100.1 ms | 63.08 MB | 8.90 MB | 16 / 16 |
| **`om64k_split_hull` ALL 6 HULLS** | **1,977,911** | **7,500,351** | **20,216.0 ms** | **4,432.2 ms** | **182.0 ms** | **752.3 ms** | **1,171.1 ms** | **737.1 ms** | **515.01 MB** | **144.08 MB** | — |

### 2. R2-A12 Synthetic Obstacle & Giant-Cluster Reflood (`aasObstacleProbe`)

| Fixture (`.aas48`) | Giant Cluster Reachable | Top-1 `in*out` | Probe 1 Center | Probe 1 Corner-1u Worst (`lineTests`) | Probe 2 `[walk]` (`filled`) | Probe 2 `[fly]` (`filled`) |
|---|---:|---:|---:|---:|---:|---:|
| `s2b0d400/cE0N0` | 10,102 | 25,921 (161x161) | 0.071 ms | 0.109 ms (25,921) | 3.722 ms (5,092) | 11.162 ms (10,102) |
| `r77/om64k_strip_d200` | 467 | 90,000 (300x300) | 0.285 ms | 0.381 ms (90,000) | 0.100 ms (236) | 0.062 ms (467) |
| `om64k_split_hull` | **328,968** | **160,000 (400x400)** | **0.394 ms** | **0.710 ms (160,000)** | **1,500.9 ms** (169,735) | **8,672.3 ms** (328,968) |

### 3. Renderer Frontend Traversal (`r_frontendCensus 1`, steady-state 1s windows)

| Fixture | `areaView` (ms/f, refs/f) | `lights` (ms/f, probes/f) | `models` wall (ms/f, jobs/f) | `sumJobMs/f` | `vlScans/f` | `vlScanMs/f` (% of `sumJobMs`) |
|---|---|---|---|---:|---:|---:|
| `s2b0d400/cE0N0` (pre-fill) | 0.049 ms, 542.5/f | 0.086 ms, 5,613.8/f | 0.321 ms, 316.6/f | 0.781 ms | 13,616/f | 0.071 ms (9.1%) |
| `s2b0d400/cE0N0` (post-`testSpawnFill 8000`) | 0.048 ms, 540.3/f | 0.085 ms, 5,590.3/f | 0.318 ms, 315.3/f | 0.761 ms | 13,559/f | 0.070 ms (9.2%) |
| `r77/om64k_strip_d200` (1s, 207f) | 0.680 ms, 9,816.0/f | 0.275 ms, 20,990.0/f | 0.879 ms, 2,177.3/f | 4.584 ms | 474,642/f | **2.383 ms (52.0%)** |
| `om32k_split_d740` (1s, 81f off-post) | **2.485 ms**, 22,754.0/f | **1.940 ms**, 52,349.0/f | **3.658 ms**, 9,871.0/f | **14.941 ms** | **1,135,165/f** | **5.631 ms (37.7%)** |
| `om32k_split_d740` (live, 12f) | **2.593 ms**, 24,650.2/f | **1.971 ms**, 56,711.4/f | **3.991 ms**, 10,693.6/f | **16.876 ms** | **1,229,762/f** | **6.210 ms (36.8%)** |

### 4. Event Queue (`g_eventCensus 1` / `listEvents`)

| Fixture | `sched` (walk steps, avg/call) | `cancel` | `zeroPend` (%) | Cancel walk steps (`removed`) | `qMax` |
|---|---:|---:|---:|---:|---:|
| `s2b0d400/cE0N0` | 224 (23,241; 103.8/call) | 256 | 255 (**99.6%**) | 51,895 (1) | 216 |
| `r77/om64k_strip_d200` | 779 (295,317; 379.1/call) | 530 | 529 (**99.8%**) | 394,309 (1) | 770 |
| `om32k_split_d740` | **4,139 (8,522,277; 2,059.0/call)** | **1,170** | **1,169 (99.9%)** | **4,757,829 (1)** | **4,130** |

### 5. Collision (`clipCensus`, `clipTraceTest`, `clipSectorTest`) & Skinning/Anim (`skinCensus`)

- **`clipTraceTest 2000 1` (`s2b0d400/cE0N0`):** digest `0x6b752f01`, second run equal (**PASS**).
- **`clipSectorTest 2000 1` (`s2b0d400/cE0N0`):** set digest `0xc745848e`, order digest `0x1ce40ca5`, second run equal, `0 missed, 0 wrong: PASS`, `pack parity 256 gathers: 0 diffs: PASS`.
- **`clipCensus`:**
  - `s2b0d400/cE0N0`: 184.2 queries/tic, `0.2706 ms/tic` (peak `0.7422 ms`).
  - `r77/om64k_strip_d200`: 38.0 queries/tic, `0.0460 ms/tic`.
  - `om32k_split_d740`: 154.1 queries/tic, `0.3519 ms/tic` (peak `0.5338 ms`).
- **`skinCensus` + `Animation CreateFrame` (`r_skinProfile 2`, `g_skinProfile 2`):**
  - `s2b0d400/cE0N0`: `381.20` avg skinned draws/f (last `696`, exact `passSkinDrawsSum == 696`), `3.56x` multipass factor, `95.04 KiB/f` joint buffer; `CreateFrame` `82.03% earlyCurrent`, `98.84% jointMod`.
  - `om32k_split_d740`: `92.69` avg skinned draws/f (last `282`, exact `passSkinDrawsSum == 282`), `2.42x` multipass factor; `CreateFrame` `80.89% earlyCurrent`, `98.03% jointMod`.
  - `r77/om64k_strip_d200`: `5.98` avg skinned draws/f (last `11`, exact `passSkinDrawsSum == 11`); `CreateFrame` `84.63% earlyCurrent`, `95.97% jointMod`.

---

## Downstream Package Go/No-Go Gate Summary (from Phase 0 Ledger)

| Package | Measured Baseline Driver | Gate Decision |
|---|---|---|
| **WP-AD1** (Event Queue Binary Min-Heap & `idClass` Intrusive Chain) | Gate `> 0.70` zero-pending or `> 50k steps/s` -> `om32k_split_d740`: **99.9%** zero-pending (`1,169/1,170`), **8.52M** schedule steps + **4.76M** cancel steps (`s2b0d400`: 99.6%, `r77`: 99.8%) | **STRONG GO** |
| **WP-AD2** (Renderer Front-End DoD) | Gate `areaView+lights > 0.40 ms` & `models/vlScan > 0.30 ms` -> `om32k_split_d740`: **4.43–4.56 ms/f** (`areaView 2.49 + lights 1.94`), **3.66–3.99 ms/f** `models` wall (`14.94–16.88 ms/f` `sumJobMs`, **5.63–6.21 ms/f** pure `vlScan` across `1.14M–1.23M` scans/f) | **STRONG GO** |
| **WP-AD3** (Immutable Flat CSR/SoA `idReachability` + Travel-Time Fill Granularity) | `om64k_split_hull` 6 hulls: **515.01 MB** `reachHeapBytesEst` (`7.50M` individual `new` allocs), **737.1 ms** `freeAasUs`, **1,171.1 ms** `calcTravelTimesUs` (`613.3 ms` `.aas48` alone; `144.08 MB` `travelTimesBytes`) | **STRONG GO** (strongly favors lazy / on-demand travel-time fill on 64k hulls) |
| **WP-AD4 / WP-AD5** (Obstacle Fixes & Tier-2B Settle Overlay on `om64k`) | `om64k_split_hull.aas48`: `probe1` center **0.394 ms** / corner-1u **0.710 ms** (`160k` line tests); `probe2` giant-cluster reflood **1,500.9 ms** `[walk]` / **8,672.3 ms** `[fly]` | **CONFIRMS** `om64k` requires `aas_router 1` + endpoint AABB pre-filter before enabling Tier-2B obstacles on giant-cluster maps |
| **WP-AD7** (Zero-Copy Binary `.baas` v1) | `om64k_split_hull` 6 hulls: **20.22 s** ASCII parse (`4.94 s` `.aas48` + `5 × ~3.05 s`) | **STRONG GO** |
