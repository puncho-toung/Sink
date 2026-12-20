# Panel Reviewer 2: AD4, AD5, AD6, AD9 and cross-package coherence

**Reviewer:** Anthropic Claude Fable 5.2 (`-Effort max`, `-Mode readonly`, `-WorkDir "W:\NecroGame\claudespace"`)  
**Date:** 2026-12-19  
**Verdict: not ready to implement as written.** Nine blockers, several of them counterexamples to stated proofs. Paths are relative to `rbdoom-j91m\` at `8a550e64` (the AAS, AI and game files are clean in the working tree). Nothing was edited or created, and nothing was built or run, so every time and memory figure in the plan is unmeasured.

Not checked: the Consult-10 `SYNTHESIS.md` (outside the allowed read set), and scripts and defs under `base/`.

## 1. BLOCKERS

**B1. AD4 §2.2 rule 2 is wrong when the goal is inside the one-portal cluster.**
- A goal's portal cache starts in the goal's own cluster and stores the portal-to-goal time and reach selector taken from that cluster's area cache (`neo/d3xp/ai/AAS_routing.cpp:1187-1190`, `:1217`, `:1232-1243`).
- Counterexample: cluster C has one portal P and contains the goal; a block cuts P from the goal. Only `clusterRev[C]` bumps, so the portal cache stays "valid".
- Outside monsters still get a route (`:1492`). At P the stale selector sends them in (`:1413-1417`). Inside, `clusterCache` is NULL (`:1455`), so the "leads back" test at `:1508` is skipped and the answer is "go to P".
- Result: endless ping-pong between P and the first area inside C, and the goal is never reported unreachable. Stock's global `DeletePortalCache()` cannot do this.
- Flow fields fail the same way: rule 4 checks the cell's cluster, not the goal's.
- C2 gets a false negative: `dynClusterComp` is keyed on `portalRev`, so once it has been recomputed while the doorway was blocked, the unblock (no `portalRev` bump) leaves "C isolated" cached and reachable goals are rejected.

**B2. AD4 §2.3 scoped `GoalTable` voiding is unsound on unblock.**
- Today any change voids every slot (`neo/libs/aasrouter/rt_goaltable.h:20`, `:40`; `neo/d3xp/ai/AAS_router.cpp:241-244`).
- A cached "no route" cell, or a detour cell, does not touch the reopened edge, so it survives. The monster keeps "unreachable" or the long way round.
- Worse: a later route passing through that area hits `Need(n.edge != NONE)` (`rt_goaltable.h:65`), which throws. `Route` catches it and calls `SwitchOff` (`AAS_router.cpp:554-556`), which is the map-wide router kill the ruling forbids.
- Cycle-freedom holds for a second monster or a feeding baked path only if the detour plus tail is committed through `Fill`'s own loop: whole route, backwards, never overwriting (`rt_goaltable.h:61-66`). The plan does not say so; an overwrite of a cell that the tail revisits makes a cycle.
- A failed detour (512 cap) is not cached, so every follower repeats the miss and the 512 expansions every tic.
- The block scan must also void a slot whose goal is the blocked area.

**B3. AD4 §2.1 `areaDisableCount` breaks doors.**
- A locked door closes its area twice at spawn: `neo/d3xp/Mover.cpp:3817` → `:4671`, then `:3829` → `:4133`. Unlock releases once (`:4133`), so the count stays 1 and the door never reopens for AI.
- More unpaired closes: `Mover.cpp:4026` (`Show`), `:3697` (`Restore`), `:5620`.
- Stock is safe only because `DisableArea` is idempotent (`AAS_routing.cpp:564-567`). These callers set a state; they do not acquire and release.

**B4. AD3 and AD4 contradict each other on `reachHot[]`.**
- AD3 §2.1: "immutable", read-only accessors, "runtime TFL_INVALID overlay on idAASLocal".
- AD4 §2.1: dual-writes `TFL_INVALID` into the flat state and asserts on `reach->travelType`.
- AD7 hashes `reachHot` into `contentHash64`. Decide before AD3's accessors are written.

**B5. AD6 C2 indexes with negative cluster numbers.**
- Portal areas have `cluster < 0` (`neo/aas/AASFile.h:184`), and `RouteToGoalArea` handles them as source and goal (`AAS_routing.cpp:1400`, `:1403`, `:1432`, `:1467`).
- The hook at `:1362` sits before the reachable-flag guard (`:1379-1383`), so `clusterReachBits[c(a)]` and `dynClusterComp[c(a)]` read out of bounds.
- Semantics also differ: stock routes to a goal area that is itself shut; the router does not (`neo/d3xp/ai/AAS_router.h:62-63`). C2 must match stock or its verify fires.

**B6. AD6 C2 16-bit ids can wrap at the stated scale.**
- Nothing bounds SCC or component counts to 65,535 on a 330k–650k area map; every area without reaches in a profile is its own SCC.
- A wrapped `topoRank` gives `rank(a) > rank(b)` falsely, which rejects reachable pairs. `dynClusterComp` is `uint16` against 32-bit cluster indices.

**B7. AD5's fixed prop grid is smaller than the plan's own content.**
- `aiPropObstacles[4096]`, 16,384 nodes, 2,048 buckets, against 9,472 `func_static` on d740 (AD8 §1), 10,000 rows (AD8 §2.1) and 16k props (00-PLAN §6).
- Overflow behaviour is unspecified; dropped props are E-R77-3 again.

**B8. AD9's SinkX baseline does not exist.**
- `idSinkXWorld` is declared (`neo/sinkx/SinkX.h:29-77`) but defined nowhere; `neo/sinkx/CMakeLists.txt:21-31` lists nine sources and none implements it.
- `SX_EVENT_SLEEP` and `SX_EVENT_WAKE` appear only in the enum (`neo/sinkx/SinkX_records.h:168-169`). Nothing emits an event; `eventsDropped` (`:241`) is never written.
- `sxEvent_t` carries body handles, not `owner` (`:658-672`), and the API has no owner getter.
- Unspecified drop policy: `maxEventsPerBody` is 4 (`neo/sinkx/SinkX_det.cpp:1052`), `eventCap` 65,536 (`:1073`).

**B9. AD6 C3 rests on three source assumptions that are false.**
- `MarkMoved` returns at once when there is no spatial consumer (`neo/d3xp/EntityHot.h:249-252`).
- Its only caller is `ClearPVSAreas` (`neo/d3xp/Entity.cpp:2220`). Pushed riders are moved with raw physics calls and never marked (`neo/d3xp/physics/Push.cpp:147`, `:499`, `:1082-1108`; `Entity.cpp:4003-4011`). The table itself compensates by marking every `TH_PHYSICS` row at tic end (`neo/d3xp/EntityPasses.cpp:300-307`).
- There is no 32-byte `idEntityHot` to assert on, and no `idEntityHotTable`. The class is the whole table; its assert is `(sizeof & 63) == 0` (`EntityHot.h:208`).
- `PointInAreaBounds` does not exist. An AABB test is not `PointReachableAreaNum` (`neo/aas/AASFile_sample.cpp:310-376`: leaf, then traces, then growing bounds), and the default `ai_cacheAreaMoveDist 4.0` ships that approximation on.

## 2. MAJORS

**AD4**
- **Wall cache:** dropping `FlushWallCache()` is right for area changes (the code comment says so, `neo/d3xp/ai/AAS_pathing.cpp:1168-1170`). It is wrong once obstacles are real: `EdgeEndsAtEdge0Reach` tests `travelType == TFL_WALK` (`:68`, `:75`), so a blocked edge-0 reach changes the walls and the cache depends on build order.
- **Obstacle cost:** `SetObstacleState` is in-degree × out-degree line tests per touched area (`AAS_routing.cpp:743-766`). One area can have 2,571 reaches (`AASFile.h:89-90`), which is millions of tests for one settle, and it reads the cold start/end.
- **Giant clusters:** a `clusterRev` bump re-floods the whole cluster (`AAS_routing.cpp:1009`, `:1032-1125`). On om64k cluster 1 is 328k of 329k areas (AD7 §4), so each Tier-2B event under stock routing is a global re-flood, and AD5 lands before the router default flips.
- **Door-layer sets:** there is no table to pin a detour, so the per-ask fallback can oscillate. `plans/single-map/HANDOFF.md:296` records that such sets "can loop".
- **Dependency cycle:** AD4's `LocalDetour` uses C2 and the ALT table from AD6, which depends on AD4.

**AD5**
- **Line 988:** `Rest()` still runs at `neo/d3xp/physics/Physics_RigidBody.cpp:1014`, because `TestIfAtRest` returns true at `:298`. Only `noContact` bodies skip it, and those are projectiles (`neo/d3xp/Projectile.cpp:599`, `:3251`). The "~30%" figure has no source.
- **Unhooked changes:** `RestoreState` (`Physics_RigidBody.cpp:1246-1253`), the bound-to-master move (`:915-936`), `SetMaster` (`:1588-1612`). A bound crate is not pushable (`:1228`), so it classifies Tier 2B and then moves with no wake.
- **`Killed` → remove is wrong:** a moveable with `brokenModel` stays solid (`neo/d3xp/Moveable.cpp:375-403`).
- **`ai_blockedFailSafeNoEnemy`:** `BlockedFailSafe` is off unless the def sets `blockedRadius` (default -1, `neo/d3xp/ai/AI.h:350`, `AI.cpp:2988`). `AI_BLOCKED` is read by scripts only (`AI.cpp:1584`; no C++ reader), so "trigger local detour" has no consumer. Whether patrol or cutscene scripts read it is not established.
- **Restore:** live state is path-dependent (dwell, deadband, awake-but-registered, backlog), so Gate B3's "100% match" fails on any save taken mid-settle. Hooks also fire during `RestoreObjects` (`neo/d3xp/BrittleFracture.cpp:207` → `:968-971`; `Mover.cpp:3697`), before the reconstruction at `neo/d3xp/Game_local.cpp:2203`. §2.4 says "broken" barriers where it must mean intact ones.
- **Footprints and defaults:** a convex footprint for any solid static mesh seals arches and door frames. `ai_avoidStaticProps`, `ai_lightPropWalkthrough` and `ai_cacheAreaMoveDist 4.0` ship on with no 0→1 gate.
- **Neighbour grid:** iterating "active actors" drops dormant ones, and the planner then discards them too (`neo/d3xp/ai/AI_pathing.cpp:507-516`). It also changes the chain order the grid promises (`neo/d3xp/ai/AI_crowd.cpp:82-83`).

**AD6**
- **Force multiplier 1 is unfounded:** `idPVS` has no `CanSee`. AI PVS tests use the entity's cached bounds-based area set (`AI.cpp:2945-2947`, `Entity.cpp:2189-2221`). `neo/sound/snd_acoustics.cpp` never calls `PointInArea`; the sound lookups are on emitter origins inside the engine module (`neo/sound/snd_emitter.cpp:2463-2477`).
- **Shared target cache:** it has no key for flags or bounds scale, so flyers differ. The player's own cache keeps its last non-zero area (`neo/d3xp/Player.cpp:8291-8295`) where the live call returns 0.
- **C1 on outdoor maps:** cluster n-grams see no transitions when one cluster holds the map. `int16 exitPortal` is narrower than the 32-bit portal index.

**AD9 and cross-package**
- **Streaming residency:** `areas[]` is in neither the resident nor the streamed list, yet routing reads its flags, cluster and travel flags on every flood step.
- **Cold readers outside the guard list:**
  - `AAS_routing.cpp:291`: the lazy travel-time trigger needs every chunk.
  - `AAS_routing.cpp:753-761`: obstacle registration.
  - `AAS_routing.cpp:1686-1757`: `FindNearestGoal`, per relaxed edge.
  - `neo/aas/AASFile_router.cpp:216-270`: every router load.
  - `AAS_pathing.cpp:1025`, `:1272`: `edgeNum` in wall builds.
  - So AD3's "cold touched only on the chosen step" is false.
- **Invariant 6:** door state changes mutate the AAS mid-think and in `ServiceEvents` (`Game_local.cpp:4271`), after the drain point at `:4193`.
- **AD8 row mode:** with zero save bytes, a save made under one `g_staticPropRows` value and loaded under the other gives doubled or missing props, undetected.
- **Memory:** `obsTrack` is 64 B × 32,768 = 2.0 MB (`neo/d3xp/Game_local.h:82-83`), not "~1.0 MB [16384]". AD4's columns are about 20–41 MB per AAS at 2.9M–6M reaches, not 1.2 MB. A rev per flow cell adds 64 B per area (16 fields).

## 3. MINORS AND SIMPLIFICATIONS

- **Wrong line or name:** `Player.cpp:8304` is `GetAASLocation`; the setter is `:8263`.
- **"Legacy 1.07":** the only accepted version is "1.07" (`AASFile.h:41`, `neo/aas/AASFile.cpp:1376`), so legacy files cannot be told apart by version.
- **`aasVis_mode`:** the range ends at 7 (`neo/d3xp/ai/AAS_vis.cpp:54`); three switches need the new case.
- **Registry:** `aas_streamRadius` is missing.
- **Slot count:** "≤ 32 slots" is only the default of `aas_routerGoals`, which ranges 1..4096 (`AAS_router.cpp:62`).
- **Gate A1:** 300 obstacles never reach a `uint16` limit, and with at most 65,535 slots saturation cannot happen.
- **EO2:** the earlier ".aas 1.08 contentKey" ruling (`plans/engine-fixes-plan.md:1220-1226`) is replaced without a note.
- **One physics hook:** a single end-of-`Evaluate` check, plus the early return at `Physics_RigidBody.cpp:951`, covers every rest path.
- **Unused profile:** monsters use only two masks (`AI.cpp:304`, `neo/d3xp/ai/AI_events.cpp:2464-2468`), so C2's profile [1] has no caller.
- **SCC machinery:** keep SCC, `topoRank` and the bit matrix only if a count shows they reject pairs that weak components miss.
- **Base snapshots:** overlays only add `TFL_INVALID`, so base flags are `type & ~TFL_INVALID` and need no snapshot.
- **Lazy trigger:** `FindNearestGoal` does not use `areaTravelTimes` (`AAS_routing.cpp:1685-1687`), so AD3's trigger over-fires.

## 4. VERIFIED SOLID

- All six AD4 baseline defects are as stated:
  - polarity and the skip at `AAS_routing.cpp:746`;
  - handle shift at `:830` and the assert at `Game_local.cpp:5622`;
  - `byte disableCount` at `AASFile.h:115`;
  - global flushes at `AAS_routing.cpp:551-552`, `:578`, `:604`;
  - the router kill at `:1366` and `AAS_router.cpp:208-213`;
  - the mtime-only check at `AAS_router.cpp:311-315`.
- Nothing in the game calls `AddAASObstacle` today.
- The M5 fix is harmless: with `aas_routeOriginFree 1` the origin does not affect the choice.
- AD5's baseline: `AI_pathing.cpp:488-491` and `:533-541`; `AI.cpp:3825-3836` and `:2992`; unclamped `WallRepulsion` (`AI_crowd.cpp:777-790`).
- Physics and fracture state are restored before `Game_local.cpp:2203`; doors re-apply their own area state in `Restore`.
- AD6's call-site audit is exact (21 + 2 + 1 in `AI.cpp`, 10 in `AI_events.cpp`).
- Area travel flags are only AIR or WATER (`AASFile.cpp:1107`); router edge weights are at least 1 (`AASFile_router.cpp:246`).
- None of the proposed cvar names collides.
- The three ruling amendments are present and agree with `RULINGS.md`: `engine-fixes-plan.md:1883`, `:2125`, `:2191`; `HANDOFF.md:299-307`; `plans/map-graph/phase2c/01-DECISIONS.md:24`, `:60-71`.

## 5. RECOMMENDED PLAN AMENDMENTS

1. **Portal revisions (B1):** stamp portal caches and flow fields with `portalRev` and the goal cluster's `clusterRev`. Add a separate portal-graph rev, bumped on any change at a portal area or its reaches, and key C2 on it. Add a gate with the goal inside a dead-end cluster.
2. **Goal table (B2):**
   - Clear every slot on any unblock (or flag slots holding detour or "no route" cells).
   - Commit detours only through `Fill`'s loop.
   - Add a "use stock" cell for failed detours.
   - Handle a blocked goal area.
   - For door-layer sets, answer stock while anything is dynamically blocked.
3. **Area state (B3):** replace the area refcount with per-owner exact area lists, deduplicated, as obstacle slots already do for reaches.
4. **Flat reach (B4):** pick one: immutable `reachHot` plus a bitset test in the flood, or mutable `travelType` with the hash taken at load. Update AD3, AD4 and AD7 to match.
5. **C2 (B5, B6):** define the portal-area and cluster-0 cases against stock semantics. Use 32-bit ids, or a build-time count that disables the profile.
6. **Prop grid (B7):** size it at map load from the prop count; scale the bucket count.
7. **SinkX (B8):** restate AD9 as depending on the world facade being written. Require that sleep and wake are never dropped, or reconcile with `IsAsleep`. Add an owner lookup.
8. **C3 (B9):** drop `renderPortalArea` and `moveGen`. Use a same-tic memo validated by bitwise origin, keyed by AAS, flags and scale, with cross-tic reuse only for an unchanged origin.
9. **AD5 rules:**
   - Dwell from `GetRestStartTime()` in milliseconds.
   - Exclude bodies with a master.
   - Do not remove on `Killed`.
   - Mask `TFL_INVALID` in the wall build.
   - Scope Gate B3 to what can match.
10. **AD9 streaming:** list `areas[]` as resident. Compute travel times per cluster. Bake router edge weights so a load does not read cold data. Drop the Tier-2B pin.
11. **Budgets and wording:** correct the memory table for 32,768 entities and 64k maps. Reword Invariant 6 so door changes stay immediate.
12. **Sequencing and gates:** measure the re-flood and obstacle-registration cost on om64k before Tier 2B is enabled there. Ship the approximate defaults off, then flip.
