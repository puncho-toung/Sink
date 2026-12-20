# WP-AD3: Immutable Flat CSR + Forward/Reverse SoA `idReachability` Layout (DoD #2)

**Revision 3 (2026-12-19):** Post-Restructuring Sequential Audit (Claude Opus 5.5 + Gemini Neon double-check against `join-91m` @ `b6b8836d`). Incorporates earlier Fable 5.2 (`max`) blockers R1-B4/R2-B4 & amendments R1-A6..A8/R2-A4 plus exact 52-walker census (39 game + 13 compiler), compiler linked-list dual-rep + `FlattenReachabilities()`, pre-AD4 `idAASLocal::reachDisableCount[]` for immutable active-obstacle parity, all 12 `RouteToGoalArea` callers, updated `idAASFileLocal::MemorySize()`, and exact eager/lazy `CalculateAreaTravelTimes` portal/saturation semantics.

| Field | Value |
| :--- | :--- |
| **Phase / Lane** | Phase 1D-1 — AAS Memory & Cache Foundation |
| **Dependencies** | `WP-AD0` (`aasLoadCensus` baseline) |
| **Target Files (`rbdoom-j91m`)** | `neo/aas/AASFile.h:93-96, 104-152`, `AASFile_local.h`, `AASFile.cpp:720-742, 855-874, 1094-1210, 1517-1569, 1601-1626`, `AASFile_optimize.cpp:160`, `AASFile_sample.cpp:158-199`, `AASFile_router.h/.cpp:48, 138-270`, `AASFile_vis.cpp`; `neo/d3xp/ai/AAS.h:54, 155`, `AAS.cpp:82, 155, 158, 261-276`, `AAS_local.h:163, 250, 288`, `AAS_routing.cpp:181-313, 743-783, 959-971, 1048-1105, 1419, 1514, 1666-1687`, `AAS_pathing.cpp` (8 walkers: `:66, 73, 106, 458, 1021, 1095, 1268, 1514`), `AAS_router.h:87`, `AAS_router.cpp:96, 293, 495, 512, 542-546, 559`, `AAS_debug.cpp`, `AAS_vis.cpp` (6 walkers), `AI_navigation.cpp:325, 372, 379`, `AI_combat.cpp:800, 831, 844-845`, `neo/d3xp/gamesys/SysCmds_tools.cpp:206-301`; compiler dual-rep: `neo/tools/compilers/aas/AASBuild_file.cpp:355-356`, `AASCluster.cpp:314-972`, `AASReach.cpp:84, 134-135, 2562, 2583`, `AASBuild.cpp:1336-1337, 1359, 1369, 1443, 1450, 1455`, `AASBuild_vis.cpp:142` |
| **Save / Wire Impact** | **Zero** (`0` `BUILD_NUMBER` bump; zero `idReachability*` serialized in save/net) |
| **Proposed CVars** | `aas_flatReach` (`0 -> 1`, `CVAR_SYSTEM \| CVAR_BOOL \| CVAR_INIT`), `aas_flatReachVerify` (`0`), `aas_routerLazyStock` (`1`) |

---

## 1. Problem & Verified Baseline (`join-91m` @ `b6b8836d`)

1. **Heap fragmentation & footprint:** `idReachability` (`AASFile.h:104-152`) has no vptr (`72 B` raw, `80 B` aligned, **117.3–117.5 B/reach** on Windows MSVC heap across millions of `new( TAG_AAS ) idReachability()` calls inside `ParseReachabilities` at `AASFile.cpp:1094-1210`; per-area counts are read at `:1103`). Six subclasses are 0-byte tag classes; only `idReachability_Special` (`:147`) adds `idDict dict`.
2. **Hot loop is the REVERSE flood (R1-A8):** `UpdateAreaRoutingCache` (`AAS_routing.cpp:1048-1096`) walks incoming reaches of `areaNum`. A single `fromArea`-sorted `reachHot[]` array would still suffer **random cache misses** during the reverse flood! Adding a dedicated **`toArea`-sorted `revReachHot[]` (`16 B`)** streams 4 incoming edges per 64-byte cache line sequentially.
3. **Exact 52 walker loops (39 game + 13 compiler + 3 assignment sites, R1-A7):** Leaving `areas[a].reach = rev_reach = NULL` silently turns any unported walker (including `SetObstacleState` `:743-783`, 8 loops in `AAS_pathing.cpp`, 6 in `AAS_vis.cpp`, text writer `AASFile.cpp:855-874`, and compiler walkers) into a silent no-op! Renaming the legacy list fields under flat mode forces compile-time verification of every runtime walker, while the AAS compiler keeps linked lists as its working form until `FlattenReachabilities()`.
4. **Lazy `CalculateAreaTravelTimes` is NOT a pure deferral (R1-B4):** It validates reach counts / `MAX_AREA_TRAVEL_TIMES` (`AAS_routing.cpp:240-258, 281-285`), resets `disableCount` (`:287`), builds `maxInReach`/`zeroAreaTravelTimes` (`:193-214, :260`), snapshots `aas_saturateTravelTime`, counts `travelSaturated` once, and writes `portal->maxAreaTravelTime` (`:302-306`, read at `:1255, :1532`). Also, **`SetupRouter()` runs AFTER `SetupRouting()`** (`AAS.cpp:155, :158`), so `areaTravelTimes[]` must always be deferred during `SetupRouting()` when `aas_routerLazyStock 1`, and **`FindNearestGoal` never reads `areaTravelTimes`** (`:1685-1687`).

---

## 2. Concrete Design & Data Structures

### 2.1 Strictly Immutable Flat Forward + Reverse SoA on `idAASFile` (R2-B4 & R1-A8)
**Hard contract (R2-B4):** `reachHot[]`, `revReachHot[]`, and `reachCold[]` on `idAASFile` are **100% immutable after load**. Runtime dynamic blocking NEVER mutates `travelType` on `idAASFile` — even **before `WP-AD4` lands**, `WP-AD3` adds `idAASLocal::reachDisableCount[]` + an effective-travel-type helper (preserving exact stock polarity until `WP-AD4` flips `aas_obstacleFix`) so Gate AAS-A's active-obstacle test passes without mutating `idAASFile`!

*(Keep `AASFile.h` free of heavy/std headers — rely on `precompiled.h`.)*

```cpp
// Proposed: neo/aas/AASFile.h (strictly immutable after Load; read-only inline accessors)
static constexpr uint32 AAS_REACH_NONE = 0xFFFFFFFFu;

struct aasReachHot_t {              // 16 B exact (4 per 64 B cache line) — sorted by fromAreaNum (I-ORDER-FWD)
    int32   travelType;             // 0..3   immutable base travel flags
    int32   toAreaNum;              // 4..7
    int32   fromAreaNum;            // 8..11
    uint16  travelTime;             // 12..13
    uint16  number;                 // 14..15 == reachId - areaReachOffset[fromAreaNum] (0..4095!)
};
compile_time_assert( sizeof( aasReachHot_t ) == 16 );

struct aasRevReachHot_t {           // 16 B exact (4 per 64 B cache line) — sorted by toAreaNum (I-ORDER-REV!)
    int32   fromAreaNum;            // 0..3   read sequentially by UpdateAreaRoutingCache (:1048)!
    int32   travelType;             // 4..7   immutable base travel flags
    uint32  reachId;                // 8..11  canonical forward index (for reachDisableCount / disabledReachBits & reachTravelTimeOffset)
    uint16  travelTime;             // 12..13
    uint16  number;                 // 14..15 ordinal in fromAreaNum (for routing cache selector)
};
compile_time_assert( sizeof( aasRevReachHot_t ) == 16 );

struct aasReachCold_t {             // 28 B exact — geometry fields (start, end, edgeNum)
    idVec3  start;                  // 0..11
    idVec3  end;                    // 12..23
    int32   edgeNum;                // 24..27
};
compile_time_assert( sizeof( aasReachCold_t ) == 28 );

struct aasReachSpecial_t {          // Sparse side table: 0 bytes when map has no TFL_SPECIAL reaches
    uint32  reachId;                // sorted ascending for O(log S) lookup
    idDict  dict;
};

// Protected flat columns on idAASFile (6 contiguous arrays):
idList<uint32, TAG_AAS>            areaReachOffset;  // [numAreas + 1]: forward [off[a], off[a+1])
idList<aasReachHot_t, TAG_AAS>     reachHot;         // [numReach]
idList<uint32, TAG_AAS>            revReachOffset;   // [numAreas + 1]: reverse [revOff[a], revOff[a+1])
idList<aasRevReachHot_t, TAG_AAS>  revReachHot;      // [numReach]: sequential 4-per-line reverse flood!
idList<aasReachCold_t, TAG_AAS>    reachCold;        // [numReach]
idList<aasReachSpecial_t, TAG_AAS> specialReaches;
```

- **RAM comparison (including `revReachHot` 16 B/reach!):**
  - Stock heap (`117.3 B/reach`): `265.1 MB` (2.26M) / `341.0 MB` (`om64k` 2.91M) / `703.8 MB` (6.0M).
  - Flat SoA (`16 B fwd + 16 B rev + 28 B cold` + offsets = `~65 B/reach`): `147.0 MB` (**`-118.1 MB`**) / `189.2 MB` (**`-151.8 MB`**) / `389.0 MB` (**`-314.8 MB`**), in **6** contiguous file arrays (~`10` total allocs including routing metadata) instead of `4.5M–12M` heap calls!
  - **Update `idAASFileLocal::MemorySize()` (`AASFile.cpp:1517-1569`):** Replace the linked-list `sizeof(idReachability_Walk)` walk (`:1532, :1563`) with the exact sum of flat `idList::Allocated()` sizes so `idAAS::FileBytes` and `aasLoadCensus` report real flat RAM.
- **Compiler Dual-Rep & `FlattenReachabilities()`:**
  - Keep legacy linked lists (`legacyReach`/`legacyRevReach`) as the **compiler working representation** across `AASReach.cpp:84, 134-135, 2562, 2583`, `AASCluster.cpp:314-972`, `AASBuild_file.cpp:355-356`, and `AASFile_optimize.cpp:160` (all 13 compiler loops).
  - Build flat arrays automatically on `Load()`, **AND** call `file->FlattenReachabilities()` right after `Optimize()` (`AASBuild.cpp:1337`, **before** `WriteVisOverlay` at `:1359`!), and in `BuildReachability()` both before `:1443` and after `cluster.Build` (`:1450`). `DeleteReachabilities()` (`AASFile.cpp:1601-1626`) clears BOTH legacy linked lists and flat arrays cleanly.
- **Port ALL 12 `RouteToGoalArea` Callers & Public `idAAS` Accessor (Drop Proxy Ring & Dead `aasPath_t::reachability`):**
  - Port all **12 `RouteToGoalArea` callers** across `AI_navigation.cpp:325, 372, 379`, `AI_combat.cpp:800, 831, 844-845`, `SysCmds_tools.cpp:206-301` (`:211-212, :241, :258`), `AAS_pathing.cpp`, and `AAS_vis.cpp` to `uint32 reachId` (`RouteToGoalAreaId` + public `idAAS` read-only reach accessor in `AAS.h:155`).
  - Initialize `uint32 recent[32]` in `SysCmds_tools.cpp:251` to `AAS_REACH_NONE`. Remove dead write-only `aasPath_t::reachability` (`AAS.h:54`) and drop the 64-slot proxy ring completely.
  - `GetAreaReachability(areaNum, ord)` MUST return `AAS_REACH_NONE` when `ord >= count` (preserving stock out-of-range guards at `AAS_routing.cpp:1419, :1514`!).

### 2.2 Split Eager/Lazy `CalculateAreaTravelTimes` (R1-A6, R1-B4)
Split `CalculateAreaTravelTimes()` (`AAS_routing.cpp:181-313`) cleanly into two phases:
1. **Eager phase (ALWAYS runs during `SetupRouting()` at load, BEFORE `SetupRouter()` at `AAS.cpp:155, :158`):**
   - Validates reach counts & `MAX_AREA_TRAVEL_TIMES` (so `Shutdown()` / `gameLocal.Error` at `:240-258, :281-285` NEVER fires mid-`Think` inside a `const` query!).
   - Populates `maxInReach`, `zeroAreaTravelTimes` (`:193-214, :260`), `reachTravelTimeOffset[numReach]` (`4 B` offsets), snapshots `aas_saturateTravelTime`, counts `travelSaturated` once, and runs the pair loop for reachable portal areas calling **`SetPortalMaxTravelTime` even when `maxt == 0`** (`:302-306`, read at `:1255, :1532`).
   - Always defers allocating `areaTravelTimes[]` (`0 B`) when `aas_routerLazyStock 1` (since `SetupRouter()` runs after `SetupRouting()`). `RoutingBytes()` reports allocated bytes only.
2. **Lazy fill phase (`EnsureAreaTravelTimes(areaNum)`):**
   - `mutable` lazy fill state on `idAASLocal`, triggered **ONLY** inside stock routing-cache builds (`GetAreaRoutingCache` / `UpdateAreaRoutingCache`, filling the handed-on area before `:1096`), **NEVER** inside `FindNearestGoal` (`:1685-1687` computes `AreaTravelTime` on the fly!).
   - Whole-file vs per-area fill granularity selected based on `WP-AD0`'s `aasLoadCensus` `calcTravelTimesUs` measurement.

### 2.3 Canonical Ordering & Parse Safety (`I-ORDER-FWD` & `I-ORDER-REV`)
- **`I-ORDER-FWD`:** During `ParseReachabilities` (`AASFile.cpp:1094-1210`), use geometric growth per area (`:1103`), **refuse `num > 0xFFFF`** (guarding `uint16 number`), and place text entry `j` (`0..num-1`) at `reachId = areaReachOffset[a] + (num - 1 - j)` with `number = (uint16)(num - 1 - j)`. `GetAreaReachability(a, ord)` becomes **`O(1)`** `ord < count ? areaReachOffset[a] + ord : AAS_REACH_NONE`.
- **`I-ORDER-REV`:** Build reverse CSR **after** the `:1194-1204` validation check: count in-degrees per `toAreaNum`, prefix-sum `revReachOffset[0..numAreas]`, set `cursor[u] = revReachOffset[u+1]`, loop `reachId = 0..numReach-1` filling `revReachHot[--cursor[toAreaNum]]` in strictly descending `reachId` order. Bit-identical `areaTravelTimes[]`, tie-breaks, and `AreaReachableGoal`!

---

## 3. Ordered Implementation Checklist

1. Add `aasReachHot_t`, `aasRevReachHot_t`, `aasReachCold_t`, `aasReachSpecial_t`, CSR arrays, `FlattenReachabilities()`, and immutable `const` accessors to `idAASFile` (`AASFile.h`, `AASFile_local.h`; keep `AASFile.h` free of heavy/std headers).
2. **Compile-time safety guard (R1-A7):** Rename legacy `aasArea_t::reach` / `rev_reach` to `legacyReach` / `legacyRevReach` (used ONLY by compiler working passes, `aas_flatReach 0`, or `aas_flatReachVerify 1`) so every one of the 39 game + 13 compiler walker loops is explicitly accounted for.
3. Update `ParseReachabilities` (`AASFile.cpp:1094-1210`) with geometric growth, `num > 0xFFFF` refusal, `I-ORDER-FWD`, and post-`:1194-1204` `I-ORDER-REV` (in `aas_flatReachVerify 1`, compare `number` only on reachable areas). Update `DeleteReachabilities` (`:1601-1626`), `~idAASFileLocal` (`:720-742`), `MemorySize()` (`:1517-1569`), and text `Write` (`:855-874`). Wire `FlattenReachabilities()` at `AASBuild.cpp:1337, 1443, 1450`.
4. Add pre-AD4 `idAASLocal::reachDisableCount[]` + effective-travel-type helper in `AAS_local.h`/`AAS_routing.cpp` (stock polarity until `WP-AD4`) so `SetObstacleState` (`:743-783`) never mutates `idAASFile`.
5. Port all 39 game walker loops (`AAS_routing.cpp`, all 8 in `AAS_pathing.cpp`, all 6 in `AAS_vis.cpp`, `AASFile_sample.cpp:158-199`, `AASFile_router.cpp:138-270`, `AAS_router.h:87`/`.cpp:96, 293, 495, 512, 542-546, 559` switching `edgeReach` to `std::vector<uint32> edgeReachId`, `AAS_debug.cpp`, `AASFile_vis.cpp`), plus all 12 `RouteToGoalArea` callers (`AI_navigation.cpp`, `AI_combat.cpp`, `SysCmds_tools.cpp:251` `recent[] = AAS_REACH_NONE`) and remove dead `aasPath_t::reachability`.
6. Split `CalculateAreaTravelTimes` into eager validation/saturation/portal-time pass + `mutable` routing-cache-only lazy fill (`aas_routerLazyStock`, reporting allocated bytes in `RoutingBytes()`).

---

## 4. Verification & Acceptance Gates

- **Gate AAS-A (Parity, Compiler, Obstacle & Memory Gate):**
  - Run `aas_flatReach 1 aas_flatReachVerify 1` on `d100`, `d400`, `q21`, `om32k_split_d370`, `om64k_split_hull_seeded`: **0 diffs** in forward/reverse edges, `areaTravelTimes[]`, `AreaReachableGoal`, `idAASRouterMap`, `aasRoute`, `GetWallQuads`, `FindNearestGoal`, **AND an active obstacle test case** (with zero writes to `idAASFile`, R1-A7).
  - Run **`runAAS` and `runReach`** on `d400` and `om32k_split_d370`: **byte-identical** `.aas*` and `.aasvis` outputs vs `b6b8836d`.
  - Verify `aasLoadCensus` and `idAASFileLocal::MemorySize()` confirm `-118` to `-152 MB` RAM saved (`265 -> 147 MB` @ 2.26M; `341 -> 189 MB` @ `om64k`), `6` flat reach arrays (`~10` total allocs), ASan/UBSan clean, and `areaTravelTimes == 0 B` when `aas_router 1` handles queries without stock cache fallback.
