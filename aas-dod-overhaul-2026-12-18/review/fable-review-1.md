# Panel Review 1: DoD core, binary AAS and sharelock integration

**Reviewer:** Anthropic Claude Fable 5.2 (`-Effort max`, `-Mode readonly`, `-WorkDir "W:\NecroGame\claudespace"`)  
**Date:** 2026-12-19  
**Verdict:** not ready to implement as written. Six points must change first, and the 00-PLAN claim "all 10 packages code-verified" does not hold for the packages in my scope.

Scope and limits: read-only, nothing built or run, no file written (so no plan file either). Paths are relative to `rbdoom-j91m/neo/`. The tree has 47 uncommitted files; the only one in scope is `renderer/RenderCommon.h` (+1 line at :1555, below every cited range).

## 1. BLOCKERS

**B1 (AD2). The area-list order is inverted.**
- `AddEntityRefToArea` links at the tail ("link to end of area list", `renderer/RenderWorld.cpp:2364-2369`), and every walker goes head to tail (`RenderWorld_portals.cpp:314`, `tr_frontend_addlights.cpp:1120-1132`, `Passes/SsrRtPass.cpp:2055`).
- Stock order is oldest first. The plan's "append and iterate backwards matches LIFO prepend 100% bit-for-bit" reverses `viewEntitys`, `shadowOnlyViewEntities` and the SSR instance order.
- Fix: iterate forwards.

**B2 (AD2). `uint16` with tombstone `0xFFFF` collides with a valid index.**
- `MAX_RENDER_ENTITY_DEFS = 1 << 16` and the comment says every slot 0 to cap-1 is usable, with no reserved slot (`renderer/RenderWorld_local.h:36-43`).
- Index 65535 would read as a tombstone.

**B3 (AD1). The tree's own queue walkers destroy heap events.**
- `idEvent::ResetMapStats` frees every slot with `eventdef != NULL && !eventNode.InList()` (`d3xp/gamesys/Event.cpp:1044-1047`).
- It runs at `d3xp/Game_local.cpp:1310` and at `:2228`, right after `idEvent::Restore` (`:2188`).
- With `eventNode` unmaintained in heap mode, every restored event is freed while the heap still names its slot. The next `ServiceEvents` dereferences a NULL `eventdef` (`Event.cpp:677-678`).
- `CancelQueuedEvents` (`Event.cpp:1010-1022`, called at `Game_local.cpp:2328`) drains through `EventQueue.Next()` while owners are still alive. In heap mode it does nothing; ported naively it leaves stale `firstScheduledEvent` heads.
- Step 9 of the plan names only `ClearEventList` and a `ListEvents_f` that does not exist (it is `idEvent::ListEvents`, `:1064`).

**B4 (AD3). Lazy `CalculateAreaTravelTimes` is not a pure deferral.**
- It can call `Shutdown()` and `gameLocal.Error` (`d3xp/ai/AAS_routing.cpp:240-258`, `:281-285`). Deferred, that fires inside a `const` route query mid-Think.
- It also resets `reach->disableCount` (`:287`), builds `maxInReach` and `zeroAreaTravelTimes` (`:193-214`, `:260`), and writes portal `maxAreaTravelTime` (`:302-306`, read at `:1255`, `:1532`).
- A 200–320 MB fill inside a const query breaks RULINGS invariant 6 and the tic budget.
- `FindNearestGoal` is listed as a trigger but never reads the table; it computes `AreaTravelTime` on the fly (`:1685-1687`). Triggering there forces the stall at first combat for nothing.

**B5 (AD7). `.baas` v1 chunks have no global IDs for shared geometry.**
- The layout lists `globalAreaIds[]` only; faces, edges, vertices and both index tables are "local".
- A face is one record shared by two areas (`aas/AASFile.h:166-173`; `tools/compilers/aas/AASBuild_file.cpp:247-257`, `:302-319`). Edges are shared through `GetEdge` (`:169-233`), and `idReachability::edgeNum` is a global edge index (`AASFile.h:112`).
- Scatter-load therefore either duplicates shared records or renumbers them. That breaks `edgeNum`, the wall-edge stamps and the byte-identical `aasDumpText` gate.
- The plan's own pitfall says one cluster holds 328k of 329k areas on `om64k`, so cluster chunking buys nothing in phase 2A.

**B6 (AD7). `.baas` and `contentHash64` cannot come from compiler memory.**
- Reach order: the compiler prepends at creation (`tools/compilers/aas/AASReach.cpp:134-135`), `Write` emits list order (`aas/AASFile.cpp:855-871`), and load prepends again (`:1129-1130`). Loaded order is the reverse of compile order.
- The existing router bake reloads the written file for this reason (`tools/compilers/aas/AASBuild.cpp:2102-2116`). `BuildFlatReachFromLists()` "at the end of `Optimize()`" would emit the reverse of I-ORDER-FWD.
- Floats: text uses `%1.10f` with trailing zeros stripped (`framework/File.cpp:339-345`; planes and vertices at `aas/AASFile.cpp:805-814`). Components below about 1e-3 keep fewer than 9 significant digits, so compiler floats differ from reloaded floats.
- Step 1 ("identical hash on ASCII load and compiler output") cannot pass on organic terrain.

## 2. MAJORS

**AD0**
- **`WP-U0` is partly merged already.** `clipCensus` and `clipTraceTest` are on HEAD through `4a3aba53` (`d3xp/physics/Clip.cpp:36-38`, `:3159`, `:3275`). Only the anim and skin census are missing (`d3xp/anim/AnimCensus.h` does not exist).
- **The cherry-pick is not "trivial drift".** `1b4fb431` sits on `origin/cacked_skinning` (merge-base `6e60ebd5`). 12 of its 19 files fail a strict per-file `git apply --check`, a stricter test than a three-way cherry-pick. Two of them (`RenderBackend.cpp`, `RenderBackend_NVRHI.cpp`) are dirty in the tree.

**AD1**
- **`g_eventHeap` is a live `CVAR_GAME` bool.** Flipping it mid-map strands events in the other structure. Latch it where both are empty (`Event.cpp:618-639`, `:886-935`).
- **`Restore` must not zero the heap counts.** Stock admits pre-existing owned slots (`Event.cpp:1226`, `:1352`) and appends after them (`:1346`, `:1409`).
- **Time bases differ per queue.** Fast is `gameLocal.time + delay` (`:529`), slow is `gameLocal.slow.time + delay` (`:554`). Service compares `gameLocal.time` (`:669`) and `gameLocal.fast.time` (`:790`).

**AD2**
- **The 64-byte hot struct cannot run the default cull.** `r_useEntityPortalCulling` defaults to 1 (`renderer/RenderSystem_init.cpp:191`) and reads `inverseBaseModelProject` (`RenderWorld_portals.cpp:146-157`).
- **The light probe reads more cold fields:** `localReferenceBounds` and `modelRenderMatrix` (`tr_frontend_addlights.cpp:1158`, `:1203`), `cullShadow` (`:1219`), and the two shadow-suppress IDs (`:1235-1239`). `cullCountView` is written per culled entity (`RenderWorld_portals.cpp:355-359`).
- **`SsrRtPass` needs the whole def.** It reads `xrayIndex`, `entityFlags`, `callback`, a `dynamic_cast`, and for accepted instances all of `parms` plus the owner chain (`SsrRtPass.cpp:2068-2141`, `:1951`).
- **Stale mirror.** `parms.modelDepthHack` is rewritten every view inside model jobs (`tr_frontend_addmodels.cpp:225-247`) and feeds the distance cull (`RenderWorld_portals.cpp:294`) and SSR (`SsrRtPass.cpp:2069`). It is not among the `SyncEntityCullHot` sites.
- **Cached model flags go stale** when a callback sets `hModel` (`tr_frontend_addmodels.cpp:111-122`) or a model reloads in place.
- **`REHF_HAS_LODS` is defined wrong.** The plan says `NumLods() > 1`; the code tests `NumLods() == 0` (`tr_frontend_addlights.cpp:1158`).
- **The quicksort cannot be dropped by the layout change.** It exists because candidates come from several grid cells (`tr_frontend_addlights.cpp:1062-1093`). `r_lightGatherGrid` defaults to 0 (`RenderSystem_init.cpp:132`), so that path is off by default. Grid on and off are not bit-identical by design (`:1094-1117`).
- **The contacted-light list is misspecified.** `R_AddSingleModel` takes every `INTERACTION_YES` light, static ones included (`tr_frontend_addmodels.cpp:838-857`). The byte array has no `INTERACTION_EMPTY` state (`RenderCommon.h:464-469`).
- **Bucket B crosses the renderer/game boundary.** The renderer sees only `parms.callback`, not `idDeclModelDef` or `idMD5Anim`. Four callback kinds exist (`Entity.cpp:2088`, `BrittleFracture.cpp:224`, `SmokeParticles.cpp:107`, `Item.cpp:265`).
- **Two defs can share one animator** (WP-F1 §2.1: `xrayEntity = renderEntity`). Two jobs would then race on `lastTransformTime` and `joints` (`d3xp/anim/Anim_Blend.cpp:5376-5387`, `:5520`).

**AD3**
- **The port list misses a mutating walker.** `SetObstacleState` writes `travelType` and `disableCount` through `rev_reach` (`AAS_routing.cpp:743-783`). With `reach = rev_reach = NULL`, every unported loop is a silent no-op.
- **There are about 30 walkers.** Eight are in `AAS_pathing.cpp` (66, 73, 106, 458, 1021, 1095, 1268, 1514) and six in `AAS_vis.cpp`; the text writer (`aas/AASFile.cpp:855-871`) is another.
- **"Exact count known from block header :1084" is false.** Counts are per area (`aas/AASFile.cpp:1103`, called at `:1185`); `:1084` is the end of `ParseFaces`.
- **The hot loop is the reverse flood** (`AAS_routing.cpp:1048`). `reachHot[]` sorted by from-area is hit at random there, so "4 reaches per line" does not apply. The 80-byte `aasArea_t` is also touched per edge (`:1059-1068`).

**AD7**
- **`WorldDigest` does read AAS headers.** It opens `.cm` and every `aas_types` extension and takes the third token (`d3xp/gamesys/MapGraphDirector.cpp:1251-1282`); it never reads `.proc`.
- **`.baas` is a separate file name**, unlike CQ6, which keeps `<map>.cm`. With `aas_writeText 0` the digest gets `0xffffffff` (`:1265`), and host and client digests differ.
- **12 bits is one short.** The sentinel is `(1 << oob) - 1` (`libs/aasrouter/nl_ask.h:104`) and ordinal 4095 is legal (`aas/AASFile.h:93-94`; `libs/aasrouterbake/src/rd_native.h:44`).
- **More 8-bit spots than listed:** `nl_ask.h:126`, `:129`, `:144`, `:163`, and the writer `libs/aasrouterbake/src/nl_pack.h:194`. The runtime and bake copies of `nl_ask.h` differ. `.nlw4` is hard-coded at `d3xp/ai/AAS_router.cpp:260`.
- **`contentHash64` should not cover derived data.** Centres come from `FinishAreas` (`aas/AASFile.cpp:1319`) and depend on `aas_runtimeFixes`.
- **"~2 ms" is optimistic.** FNV-1a is byte-serial; by my estimate about 120 MB at `om64k` takes roughly 0.1 s.

**AD8**
- **`c.id = -(propId + 1)` is the joint encoding.** `JOINT_HANDLE_TO_CLIPMODEL_ID(id)` is `-1 - id` (`d3xp/physics/Clip.h:40-41`). Readers include `Projectile.cpp:959`, `:3028`, `script/Script_Thread.cpp:1830-1835` and `physics/Push.cpp:1345`.
- **`g_staticPropRows` is per machine.** The existing skip is a map key with an SP-only override (`Game_local.cpp:6809-6813`). Rows change collision, so peers must agree.
- **"0 `net_mapOrdinals`" is false.** Slots are positional (`Game_local.cpp:6856`) and a map is refused by total entity count (`d3xp/Game_interest.cpp:104-113`).
- **Eligibility contradicts itself.** The allowlist (`Game_local.cpp:6637`) rejects `aas_solid` and `aas_types`, and `MapInlineEligible` (`:6661`) excludes the "non-inlined props" route.
- **The clip lane is unspecified for two cases.** World traces are skipped when the pass entity is the world (`Clip.cpp:2302`). `GetModelContactFeature` maps "no clip model" to handle 0 (`:3012-3015`), so a prop's `modelFeature` would index the world model.

## 3. MINORS & SIMPLIFICATIONS

- **Proxy ring:** only three external sites need a pointer (`AI.cpp:1953`, `:5565`, `SysCmds.cpp:2320`). Return a reach ID and drop the ring and the dead `aasPath_t::reachability`.
- **AD1 memory:** two heaps are 512 KB, plus about 24 B per `idEvent`. Drop `scheduleSeq` and `heapQueueId` from `idEvent`.
- **AD1 hardening:** assert `MAX_EVENTS < 0xFFFF`, and give `idClass` a copy constructor that does not copy the chain head (it has no constructor today, `Class.h:278-286`).
- **AD1 wrong claim:** stock has no `object != NULL` guard (`Event.cpp:533`, `:731`).
- **AD0 hash:** `aas_vertexShift` is dead code (`AASBuild_file.cpp:92-103`, never read by `HashVec` `:111-118`). The index chain still reallocates every 1024 adds (`idlib/containers/HashIndex.cpp:97-128`), and `SetupHash` runs before `SetSizeEstimate` (`:556-563`), so no hint exists yet.
- **AD2 sizes:** `sizeof(idRenderEntityLocal)` is at least 936 B by hand count, not ~808 (the bloom struct, `RenderWorld.h:142`, was read only to :156). `areaReference_t` is 56 B, not 48.
- **AD2 allocation:** `alignas(64)` is not honoured by `idList` (`idlib/containers/List.h:52-66`). `portalArea_t` is allocated cleared without constructors (`RenderWorld_load.cpp:633`). `TAG_RENDER_WORLD` does not exist.
- **Path and line errata:**
  - `MapGraphDirector.cpp` is in `d3xp/gamesys/`, and `Prefetch.cpp` is in `framework/`.
  - `ServiceEvents` is at `Event.cpp:646`; `class idEvent` is at `Event.h:101-152`.
  - `ParseReachabilities` is at `AASFile.cpp:1094`.
  - `RenderWorld.cpp:1244` is not the allocation.
  - `CancelEvents` sites: `Player.cpp` 1, `Item.cpp` 1, `Script_Thread.cpp` 2.

## 4. VERIFIED SOLID

- **AD0:** the constants are as stated (`AASBuild_file.cpp:34-36`, `:57-58`). Changing them cannot change welding or numbering: epsilon-close vertices in adjacent 4-unit cells never share a bucket at either size, and the edge match is exact.
- **CVar names:** all 18 I grepped are free.
- **AD1:** FIFO at equal times (`Event.cpp:536`, `:558`); unconditional cancel (`Class.cpp:374`); no worker-thread event posting in `d3xp`; no `memset(this)`.
- **AD2:** five virtual calls (`tr_frontend_addlights.cpp:1157-1185`); 64 KB state per light (`:1016`); one job per entity (`tr_frontend_addmodels.cpp:2477-2480`). Light jobs write no entity state (`:1273-1276`, `:1416-1420`).
- **`CreateFrame` and `BlendAnim`:** no shared mutable state apart from debug prints (`Anim_Blend.cpp:5389`, `:2485`).
- **AD3:** 72-byte layout (`AASFile.h:104-119`); both ordering proofs (`AASFile.cpp:1129-1130`, `:1147-1154`); `aasPath_t::reachability` is write-only; the 64-slot ring covers the 32-hop check.
- **AD7:** mtime-only staleness (`AAS_router.cpp:311-315`); the 8-bit cap (`nl_ask.h:101`); the stamp binds `.nld4` through `Fnv(lists)` (`rt_doors.h:133`, `:223`); CQ6 puts the CRC at offset 12 (`WP-CQ6.md:108`).
- **AD8:** `MapStaticCanSkip` lines (`Game_local.cpp:6628-6702`); world-entity hits are benign in player and monster physics (`Physics_Player.cpp:305`, `Physics_Monster.cpp:80`).

## 5. Recommended Plan Amendments

1. **AD2:** iterate `areaEntities[]` forwards. Use `uint32` slots with a top-bit tombstone.
2. **AD2:** make the portal cull two-stage: reject by AABB from the hot row, then run the exact test from the def.
3. **AD2:** add `cullCountView`, `cullShadow` and the shadow-suppress IDs to the reserved bytes. Sync `modelDepthHack` in `R_EntityDefDynamicModel`. Add a model-generation stamp for the cached flags.
4. **AD2:** list every YES light in view order. Have the game supply a pose sort key and a "pure pose" flag, and dedupe Bucket B by `entityNum`.
5. **AD1:** replace the `InList()` test with `heapPos < 0`. Port `CancelQueuedEvents`, `ResetMapStats`, `ListEvents` and the `Alloc` message. Latch the cvar, and do not zero counts in `Restore`.
6. **AD3:** split `CalculateAreaTravelTimes` into an eager part (checks, counts, zeros) and a fill. Trigger the fill only from the routing caches, never from `FindNearestGoal`. Let the AD0 census decide whole-file or per-area fill.
7. **AD3:** rename the list fields under flat mode so unported walkers fail to compile. State where `TFL_INVALID` and disable counts live, and add an obstacle case to Gate AAS-A.
8. **AD3:** add a reverse-ordered hot record for the flood.
9. **AD7:** build `.baas`, the hash, `SCC1` and `PROP` from the reloaded text instance, as `WriteRouterFiles` does.
10. **AD7:** make v1 flat global tables with per-section CRC; leave chunking to AD9.
11. **AD7:** hash only parsed values, and put `runtimeFixes` and the settings hash in the stamp as fields. Use 13-bit ordinals or cap degree at 4095. Define the digest's file precedence.
12. **AD8:** carry the prop row in a field that is not `c.id`. Drive rows from a map key, and strip row props from the map entity list on every peer if "zero ordinals" is required.
13. **AD8:** add `aas_solid` and `aas_types` to the allowlist.
14. **AD0:** cherry-pick only the anim and skin census, in a clean worktree.
