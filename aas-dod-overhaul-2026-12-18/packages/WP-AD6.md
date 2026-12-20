# WP-AD6: General AI Navigation Toolkit — Exact-Origin AAS Area Memo (`SE12.25`), 32-Bit Unreachable Rejection (`C2`) & History N-Grams (`C1`)

**Revision 3 (2026-12-19):** Post-Restructuring Sequential Audit (Claude Opus 5.5 + Gemini Neon double-check against `join-91m` @ `b6b8836d`). Incorporates earlier Fable 5.2 (`max`) blockers R2-B5/B6/B9 & amendments R2-A5/A8 plus post-split call-site map (`AI_navigation.cpp`/`AI_combat.cpp`/`Player_move.cpp`), removal of redundant `ai_cacheAreaMoveDist`, 512-slot (~22 KB) shared area hash cache (replacing thrashing 2.5 MiB `[MAX_GENTITIES][2]`), exact C2 directed edge rule & `!aas_runtimeFixes` portal-start guard, all 8 `AAS_vis.cpp` sites (fixing `aasVisModeNames[8]` OOB read and frame-1 color freeze), `24 B` exact `aiNgramEntry_t` (`uint16 avgDwellTics`), and C1/C3 lifecycle resets.

| Field | Value |
| :--- | :--- |
| **Phase / Lane** | Phase 1D-4 — General AI Toolkit (3 Clean, Independently Toggleable Modules) |
| **Dependencies** | `WP-AD4` (`areaStateRev`, `portalGraphRev`, blocking-only monotonicity); registers optional C2/ALT callback into `WP-AD4`'s `LocalDetour` (no cycle!) |
| **Target Files (`rbdoom-j91m`)** | `neo/d3xp/Player_move.cpp:1441-1537`, `neo/d3xp/Actor.cpp:2160`, `neo/d3xp/Game_local.cpp:1376, 1493, 2163, 2238`, `Game_local_frame.cpp:1237`, `neo/d3xp/ai/AI.h:788`, `AI.cpp:287` (0 call sites), `AI_navigation.cpp:230-256, 348-349, 585-919, 1279`, `AI_combat.cpp:580-808`, `AI_pathing.cpp:1352-1358`, `AI_events.cpp:522, 537, 2464-2468, 3070-3399`, `AAS.cpp:119, 313`, `AAS_local.h`, `AAS_routing.cpp:43-49, 569, 595, 746-782, 1362-1467, 1586`, `AAS_vis.cpp:54, 98, 313, 1004, 1125, 1327, 1557, 1630-1635`, **new** `neo/d3xp/ai/AI_tacticalNgram.h/.cpp` (re-run CMake configure for `neo/CMakeLists.txt:878` `file(GLOB)`!), `SysCvar.h:97-104/.cpp` |
| **Save / Wire Impact** | **Zero** (`ED4`, ephemeral / derived state only; cleared on `LoadMap`/`MapRestart`/`InitFromSaveGame`/`MapShutdown`) |
| **Proposed CVars** | `ai_cacheCurrentArea` (`0 -> 1`), `ai_cacheCurrentAreaVerify` (`0`), `aas_unreachableReject` (`0 -> 1`, `static` in `AAS_routing.cpp`), `aas_unreachableRejectVerify` (`0`, `static` in `AAS_routing.cpp`), `ai_tacticalNgram` (`0 -> 1`), `ai_tacticalNgramHalfLifeSec` (`60`), `ai_tacticalNgramVerify` (`0`) |

---

## 1. Module C3 — Exact-Origin Same-Tic & Unchanged-Origin AAS Area Memo (`SE12.25`, R2-B9 Rewrite)

### 1.1 Complete Post-Split Call-Site Map (`join-91m` @ `b6b8836d`)
`AI.cpp` (`travelFlags` at `:287`) and `AI_locomotion.cpp` now have **0** `PointReachableAreaNum` / `GetAASLocation` call sites. Wrapper `idAI::PointReachableAreaNum(pos, boundsScale)` lives at `AI_navigation.cpp:230-256` (internal AAS calls `:248, :252`, declared `AI.h:788`, hook placed after `!aas` return at `:236`):
- **Self, physics origin, scale `2.0` (13 sites):** `AI_navigation.cpp:588` (`MoveToEnemy`), `:669` (`MoveToEntity`), `:737` (`MoveOutOfRange`), `:801` (`MoveToAttackPosition`), `:863` (`MoveToPosition`), `:912` (`MoveToCover`), `:1279` (`GetMovePos`); `AI_combat.cpp:597` (`SetEnemyPosition`), `:689` (`UpdateEnemyPosition`); `AI_events.cpp:522` (`ClosestReachableEnemyOfEntity`), `:3250`, `:3305`, `:3358`.
- **Enemy or target (11 sites):**
  - Scale `1.0` (5 sites): `AI_combat.cpp:580`, `:583`, `:634`, `:686` (`UpdateEnemyPosition` — recomputed per minion!), `:782`.
  - Scale `2.0` (6 sites): `AI_navigation.cpp:585`, `:666`; `AI_events.cpp:537`, `:3297`, `:3348`, `:3399`.
- **Arbitrary points (7 sites):** `AI_navigation.cpp:348`, `:349` (`TravelDistance`), `:860`; `AI_combat.cpp:807`, `:808` (`FirstVisiblePointOnPath`); `AI_events.cpp:3126`, `:3249`.
- **Direct AAS calls (all match `boundsScale = 1.0f`, `size.z = 32.0f`):** `AI_pathing.cpp:1358` (`WALK | FLY`, bounds `:1353-1355`), `Actor.cpp:2160` (`WALK`), `Player_move.cpp:1467` (`InitAASLocation :1441`) and `:1504` (`SetAASLocation :1477`, keep-last-nonzero `:1505-1509`; `GetAASLocation :1518-1537`, `:1535` returns `0`).
- **`GetAASLocation` (3 sites):** `AI_combat.cpp:776` (`SetEnemy`), `AI_events.cpp:3070`, `:3343`.

### 1.2 Exact Bitwise-Origin Memo Design
*(Why `ai_cacheAreaMoveDist` was dropped in Revision 3: `PointReachableAreaNum` already calls `PointAreaNum(start)` first at `AASFile_sample.cpp:325-331` and returns immediately at `:330` if valid, so an approximate `PointAreaNum` check performs the exact same BSP walk as a miss and saves nothing!)*

1. **Per-AI 2-Slot Exact Memo (`aiAreaMemoSlot_t[2]` on `idAI`, `40 B`/slot = `80 B`/AI):**
   ```cpp
   // Proposed: neo/d3xp/ai/AI.h (40 B exact on x64; single game-thread ownership matching AAS.cpp:313 areaLookups++)
   struct aiAreaMemoSlot_t {
       const idAAS* aas;           // 8 B: AAS pointer guard
       idVec3       origin;        // 12 B: 3 contiguous floats, compared BITWISE via memcmp (safe for NaN; -0.0/+0.0 is benign miss)
       float        boundsScale;   // 4 B: 2.0f vs 1.0f (direct callers pass 1.0f)
       int          areaFlags;     // 4 B: AREA_REACHABLE_WALK vs WALK|FLY
       uint32       aasRev;        // 4 B: aas->GetAreaStateRevision() (never repeats across maps!)
       int          tic;           // 4 B: gameLocal.framenum
       int          areaNum;       // 4 B: cached result (0 is ALSO pure & reusable across tics under aasRev!)
   };
   compile_time_assert( sizeof( aiAreaMemoSlot_t ) == 40 );
   ```
   - **Hit rule (100% mathematically exact across same-tic AND cross-tic, including `areaNum == 0`):**
     - `PointReachableAreaNum` (`AASFile_sample.cpp:315-395`) reads ONLY immutable BSP nodes/planes + area `flags`/`contents` + area `travelFlags` (mutated solely at `AAS_routing.cpp:569, :595`, never reachabilities).
     - Therefore, matching `(slot.aas == aas && slot.areaFlags == areaFlags && slot.boundsScale == boundsScale && slot.aasRev == aas->GetAreaStateRevision())` AND **`memcmp(&slot.origin, &curOrigin, sizeof(idVec3)) == 0`** is **100% exact even across tics and even when `areaNum == 0`**!
     - Because `origin` is validated bitwise on every lookup, pushed riders (`Push.cpp`), teleports, `SetOrigin`, `Bind`/`Unbind`, and mover platforms are automatically coherent with zero missed invalidation hooks.
   - **Cross-map coherence (`aasList[i]` reuse at `Game_local.cpp:1376`, `AAS.cpp:119`):** `WP-AD4`'s `areaStateRev` MUST never reset to `1` on map reload (monotonic bump in `Init()`/`Keep`/`DisableArea :569`/`EnableArea :595`), AND clear `actorAreaMemo` in `LoadMap` (before `:1376`), `MapRestart` (`:1493`), and `MapShutdown` (`:2238`).
2. **Compact 512-Slot Shared Target-Actor Hash Cache (`512 × 44 B ≈ 22 KB` on `idGameLocal`):**
   - Replaces the thrashing 2.5 MiB `actorAreaMemo[MAX_GENTITIES][2]` (where scale 1.0 `AI_combat`, scale 2.0 `AI_navigation`/`AI_events`, and `aas48`/`aas96` fought over slot `[0]`!).
   - Direct-mapped 512-slot hash table keyed by `(entityNumber, aas, areaFlags, boundsScale)` storing `aiAreaMemoSlot_t` + `int entityNumber`: zero thrash across scales & AAS sizes, `~100×` smaller than `2.5 MiB`, and `O(512)` clear on map transitions!
   - **Note on `UpdateEnemyPosition` (`AI_combat.cpp:668`):** For walkers, `enemyEnt->GetFloorPos(64.0f, enemyPos)` clip trace still runs per minion; the memo eliminates the subsequent redundant `PointReachableAreaNum` BSP walks.
   - **Player cache alignment (`Player_move.cpp:1505-1509, 1535`):** `SetAASLocation` keeps the last non-zero area — do NOT substitute `GetAASLocation()` at sites expecting live `0`; share solely through the exact-keyed hash cache.

---

## 2. Module C2 — 32-Bit Instant Unreachable Rejection (`aas_unreachableReject`, R2-B5 & R2-B6)

### 2.1 32-Bit Data Structures (2 Real Profiles, Exact Directed Edge Rule)
- **Two actual game profiles (monsters only use 2 masks, `AI.cpp:287`, `AI_events.cpp:2464-2468`; other masks fall through to stock):**
  - Profile `0` (`walk`): `TFL_WALK | TFL_AIR`
  - Profile `1` (`fly`): `TFL_WALK | TFL_AIR | TFL_FLY`
- **Exact directed connection rule (CRITICAL — preserves dry→water goals!):**
  - Stock backwards flood (`AAS_routing.cpp:1018-1065`) starts at `goal` **without** checking `area[goal].travelFlags`, skips reachabilities with `(r.travelType & ~M) != 0` (`:1052`), and skips from-areas with `(area[from].travelFlags & ~M) != 0` (`:1062`).
  - Therefore, include directed reachability `r` (`u -> v`) in profile `M`'s static graph **iff `(r.travelType & ~M) == 0 && (area[u].travelFlags & ~M) == 0`** (do **NOT** test `area[v].travelFlags`!). This is mathematically exact for `weakCompId`, `sccId`, AND `topoRank` (dry→waterGoal preserved; waterGoal→dry rejected).
- **All IDs widened to `uint32` (fixes R2-B6 65,535 wrap on 330k–650k maps):**
  - `uint32* weakCompId[2];` (`numAreas`, `0` = unreachable/solid).
  - **Measured-gate SCC / `topoRank` / bitmatrix:** Compute `uint32* sccId[2]`, `uint32* topoRank[2]`, and dense `clusterReachBits[2]` (`numClusters <= 2048`) only if a census on `q21`/`d740`/`om64k` shows meaningful extra rejections beyond `weakCompId`.
  - **Dynamic Portal-Epoch Cache (`uint32* dynClusterComp[2]`):** Keyed on `WP-AD4`'s **`portalGraphRev`** (bumped at `AAS_routing.cpp:569, :595, :746-782`). Iterative BFS over cluster-portal graph (`< 3 µs`) on its **own dedicated scratch buffer** (never `areaUpdate[]`).
  - Optional 8-landmark cluster ALT table (`16 KB` @ 512 clusters) injected via optional callback into `WP-AD4`'s `LocalDetour`.

### 2.2 Hook Placement, Portal Areas (`cluster < 0`), Cluster-0 & Shut-Endpoint Rules
1. **Exact hook placement (`AAS_routing.cpp:1362`, right before router block `:1366-1373`):**
   - `!file` (`:1342`), `areaNum == goalAreaNum` (`:1347`), and bounds checks (`:1352-1361`) already precede `:1362` — do NOT duplicate them!
   - Define `aas_unreachableReject` and `aas_unreachableRejectVerify` as `static` CVars in `AAS_routing.cpp:43-49` (matching existing `aas_*` CVars).
   - **Note:** `FindNearestGoal` (`AAS_routing.cpp:1586`, called `AI_navigation.cpp:752, 817, 919`, `AAS_debug.cpp:428`) runs its own flood and is not covered by C2.
2. **Portal areas (`cluster < 0`), `cluster == 0`, & shut-endpoint semantics:**
   - Static `weakCompId[p]` works for ALL areas including `cluster < 0` and `cluster == 0`. Never index `clusterReachBits` or `dynClusterComp` with `c <= 0`.
   - For portal areas (`cluster < 0`), check `p.clusters[0]` and `p.clusters[1]` (`> 0`); bypass cluster-level checks if `cluster == 0`.
   - **Treat BOTH start and goal areas as open** in `dynClusterComp` so only intermediate shut portal areas cut a route (preserving stock routes into shut goals AND stock portal-start behavior), **AND bypass C2 on portal start areas (`cluster(areaNum) < 0`) when `!aas_runtimeFixes.GetBool()`** (`AAS_routing.cpp:1413` ignores `!portalCache->travelTimes[-clusterNum]` and returns `true` when `aas_runtimeFixes == 0`!).
   - Subset soundness: apply profile `p` iff `(travelFlags & ~M_p) == 0`.

---

## 3. Module C1 — History N-Grams for Tactical Area Awareness (`idAITacticalNgram`)

**Hard rule:** Strictly decoupled from shortest-path routing (`neo/d3xp/ai/AI_tacticalNgram.h/.cpp`; re-run CMake configure because `neo/CMakeLists.txt:878` uses `file(GLOB GAMED3XP_AI_SOURCES ...)` without `CONFIGURE_DEPENDS`). Never touches `idAASLocal`, `idAASRouter`, `idRoutingCache`, or `aasFlowField_t`.

- **Fixed-memory deterministic structures (`~48 KB` table / `~64 KB` total, 0 heap allocs/tic):**
  - `aiNgramTarget_t[16]` (16-visit ring + kiting loop detector for 2–6 region cycles).
  - `aiNgramEntry_t[2048]` (**`2048 × 24 B = 48 KB`**): `uint64 key` `(order << 60 | r_prev2 << 40 | r_prev1 << 20 | r_next)`, `uint32 weightQ16`, `uint32 lastUpdateTic`, **`int32 exitPortal`**, **`uint16 avgDwellTics`** (narrowed from `uint32`, clamped at 65,535 tics ≈ 18 min, eliminating 6 B tail padding!), `uint16 obsCount`. Enforce **`compile_time_assert( sizeof( aiNgramEntry_t ) == 24 )`**!
  - **Open-terrain fallback & 20-bit clamp:** Normally tracks `regionId = clusterId` (`> 0`). On single/few-cluster open-terrain maps (`numClusters <= 2`, e.g., `om64k` cluster 1), maps positions into virtual **2048u spatial cell IDs**. Explicitly mask/clamp cluster and virtual cell IDs into `0 .. (1u << 20) - 1` before shifting into `uint64 key` so negative/large coordinates can never corrupt adjacent bitfields!
  - Integer Q16.16 lazy half-life decay (`ai_tacticalNgramHalfLifeSec = 60`, deterministic lookup table, zero `powf`/`expf`) + Katz/Witten-Bell backoff + ascending `regionId` tie-breaking.
- **Tick site & lifecycle resets:**
  - Tick at **`Game_local_frame.cpp:1237`** (alongside `WP-AD5`, outside the `:1240` `ai_neighborGrid` gate, guarded by `ai_tacticalNgram.GetBool() && !common->IsClient()`).
  - Clear ephemeral `ED4` n-gram tables on `LoadMap`, `MapRestart` (`Game_local.cpp:1493`), `InitFromSaveGame` (`:2163`, so quickload never inherits pre-load kiting history), and `MapShutdown` (`:2238`).
- **6-method general toolkit API:** `PredictNextClusters`, `PredictTrajectory`, `DetectLoop`, `ScoreSearchCluster`, `AssignInterceptPortals`, `PredictExitFromSound`.
- **`aasVis_mode 8` (`"tactical-ngram"`, `#if !defined(ID_RETAIL)`) — ALL 8 `AAS_vis.cpp` sites:**
  1. `:54` — raise `aasVis_mode` CVar max from `7` to `8`.
  2. `:98` — **grow `aasVisModeNames[8]` to `[9]`** (fixing real OOB read at `:1557`!).
  3. `:313` — update help text `"1..7"` -> `"1..8"`.
  4. `:1004` — colour switch (add explicit `case 8:`).
  5. `:1125` — update `mode != 4 && mode != 7` filter.
  6. `:1327` — label switch: split `default:` (`:1350`, currently mode 7 problem labels) into explicit `case 7:` and `case 8:`.
  7. `:1557` — status line indexing `aasVisModeNames[mode]`.
  8. **`:1630-1635` — periodic refresh when `mode == 8`:** `ColorAreas()` normally only reruns on CVar change or `LiveHash()` door toggle (`:1619`); trigger `ColorAreas(); selectValid = false;` every 250 ms (or on n-gram update rev) when `mode == 8` so heatmap colors update live instead of freezing on frame 1!

---

## 4. Ordered Implementation Checklist

1. **C3:** Add `40 B` `aiAreaMemoSlot_t[2]` on `idAI` (`80 B/AI`) and 512-slot (~22 KB) direct-mapped shared target-actor hash cache on `idGameLocal`; wire `AI_navigation.cpp:236` + direct callers (`boundsScale = 1.0f`) with bitwise `memcmp` `origin`, monotonic `areaStateRev`, cross-tic `areaNum == 0` reuse, map-transition clears (`LoadMap`/`MapRestart`/`MapShutdown`), and `ai_cacheCurrentAreaVerify` (single-threaded game-thread assumption).
2. **C2:** Implement 32-bit iterative `SetupConnectivity()` (2 profiles: walk/fly) with exact directed edge rule `(r.travelType & ~M) == 0 && (area[u].travelFlags & ~M) == 0`, hook at `AAS_routing.cpp:1362` (before `:1366` router), treat both endpoints open in `portalGraphRev`-keyed dedicated-scratch `dynClusterComp`, bypass portal-start C2 when `!aas_runtimeFixes`, register optional C2/ALT callback into `WP-AD4`'s `LocalDetour`, and place `aas_unreachableReject*` `static` in `AAS_routing.cpp:43-49`.
3. **C1:** Add `AI_tacticalNgram.h/.cpp` (`24 B` exact `aiNgramEntry_t` with `uint16 avgDwellTics`, `int32 exitPortal`, 20-bit clamped 2048u open-terrain fallback), re-run CMake configure (`neo/CMakeLists.txt:878`), tick at `Game_local_frame.cpp:1237`, clear on `LoadMap`/`MapRestart`/`InitFromSaveGame`/`MapShutdown`, and update all **8** `AAS_vis.cpp` sites for `aasVis_mode 8`.

---

## 5. Verification & Acceptance Gates

- **Gate C3 (Exact-Origin Memo Parity):** Run `benchmark_combat` (166 imps, mixed walk/fly & scale 1.0/2.0) + mover-riding/push map + map reload/restart with `ai_cacheCurrentArea 1 ai_cacheCurrentAreaVerify 1`: **0 mismatches** (strictly bit-identical, including `areaNum == 0` hits), ~60–75% drop in `areaLookups`, measured `usPerceive + usMove` savings (noting `GetFloorPos(64)` at `AI_combat.cpp:668` remains).
- **Gate C2 (Zero False Negatives Incl. Water Goals, Portal Starts & Shut Goals):** Run `benchmark_combat` + sealed-door/dead-end-cluster + dry→water-goal map + queries starting/ending inside **portal areas (`cluster < 0`)** (with `aas_runtimeFixes 0` and `1`) and **shut goal areas** with `aas_unreachableReject 1 aas_unreachableRejectVerify 1`: **0 false negatives, 0 OOB accesses**.
- **Gate C1 (N-Gram Determinism, Vis Mode 8 & Open-Terrain Fallback):** Patrol loop `C1->C2->C3->C1` (3×) + single-cluster open-terrain loop + quickload reset + `aasVis_mode 8` live color refresh with `ai_tacticalNgram 1 ai_tacticalNgramVerify 1`: `DetectLoop` catches `cycleLen == 3`, `P > 0.7`, `RouteToGoalArea` digests **bit-identical** with `ai_tacticalNgram 0` vs `1`, 0 OOB reads in `AAS_vis.cpp`.
