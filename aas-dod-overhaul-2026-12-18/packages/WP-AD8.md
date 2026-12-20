# WP-AD8: Sharelocking (`WP-SL0`–`WP-SL6`) & Map-Key-Driven Static-Props-as-Rows (`idStaticPropTable`) Unified Integration

**Revision 3 (2026-12-19):** Post-Restructuring Sequential Audit (Claude Opus 5.5 + Gemini Carbon double-check against `join-91m` @ `b6b8836d`). Replaces the nonexistent `WP-CQ2` prop clip lane with **world-owned `idClipModel` (`entity = gameLocal.world`, `id = row + 1`)** — eliminating any `contactInfo_t` schema growth and `memset`/save hazards — enforces `MapInlineEligible` & skip-in-place (`WorldStore` ordinal safety), fixes split `LoadMap` / `MapClear` / `BindAndLinkStaticProps(world)` / `MapShutdown` lifecycle, widens `idClip` scratch gathers for 64k props, guards against `CollisionModel_translate.cpp:896` non-unit `modelscale` inversion, adds `GetModelNumVertices`/`GetModelNumPolygons`, applies the concave guard to `>= 48u`, and adds `propBakeCRC` in `WP-AD7` `baasHeader_t`.

| Field | Value |
| :--- | :--- |
| **Phase / Lane** | Phase 2B — Entity-Free Static Props Across AAS, Collision, Renderer & Editor Compile |
| **Dependencies** | `WP-CQ2` (live packed clip sectors), `WP-AD2` (Light Static Job Lane), `WP-AD5` (dynamic 64u prop grid & `ai_avoidStaticProps`), `WP-AD7` (normalized `.baas` `'PROP'` + `propBakeCRC` header slot), `WP-CQ6` (`CMBF` v2 `.bcmodel`), `WP-SL0`–`WP-SL6`, `WP-EC1`–`WP-EC3` |
| **Target Files (`rbdoom-j91m`)** | `neo/d3xp/Game_local.h`, `Game_local.cpp:563-595, 1098-1419, 1426-1545, 1710-1765, 1810-2180, 2195-2204, 2373-2375`, `Game_local_spawn.cpp:1429, 1460-1536, 1625-1734`, `Game_local_world.cpp:904, 931, 949`, `Game_interest.cpp:104-113`, `neo/idlib/MapInline.h:19-67`, `neo/d3xp/physics/Clip.h:40-41, 119-139`, `Clip_local.h:34-51, 108`, `Clip.cpp:750-2096, 1789-1860`, `Clip_model.cpp:36-37, 907-911, 1005, 1105-1114, 1148-1160`, `neo/cm/CollisionModel.h:128-135`, `CollisionModel_load.cpp:1554-1632, 1675-1681`, `CollisionModel_translate.cpp:896`, `neo/tools/compilers/aas/AASBuild.cpp:773-796, 892, 953-983, 1369+`, `neo/aas/AASFile.h/.cpp`, `neo/d3xp/ai/AAS.h/.cpp`, `AI_pathing.cpp:57-61, 412-545`, `AI_crowd.cpp`, `SysCvar.h/.cpp`, `base/def/func.def` |
| **Save / Wire Impact** | **Zero save schema bump** (`contactInfo_t`/`trace_t` untouched; map-key skip-in-place keeps host, clients, `WorldStore`, and saves 100% deterministic — `OD-5`) |
| **Proposed CVars** | `aas_propBakeMinRadius` (`48.0`), `g_staticPropRows` (SP-only `InitFromNewMap` debug override; save refused if active mode != map key!) |

---

## 1. Problem & Verified Baseline (`join-91m` @ `b6b8836d`)

1. **Brush sharelocks (`WP-SL1`–`WP-SL6`):** Stripped from `idMapFile::entities` after `SetFileNumbers`, expanded via `WP-SL2`'s double recipe across editor, `.proc` (`WP-SL5`), `.cm` (`WP-CQ6` `CMSH`), and AAS (`WP-SL6` `SetExpandShare(true)`).
2. **Source-verified constraints for solid static mesh props on `b6b8836d`:**
   - **No `WP-CQ2` static-prop clip lane exists (`Clip_local.h:34-51`):** `WP-CQ2` is live on `b6b8836d`, and `clipPackCold_t` stores only `idClipModel*` + `clipLink_t*`. Once an entity is skipped, collision must use linked `idClipModel`s.
   - **Joint-ID convention (`Clip.h:40-41`):** `JOINT_HANDLE_TO_CLIPMODEL_ID(id)` is `-1 - id` (negative), while **positive `id >= 1` maps cleanly to `INVALID_JOINT`** (`Projectile.cpp:959, 965, 3028`, `Script_Thread.cpp:1830-1854`, `Push.cpp:1345, 1540`). Meanwhile, world BSP `0` sets `c.id = 0`. *(Note: adding any non-zero-default field to `contactInfo_t` is unsafe because ~20 game-side `memset(&trace, 0, ...)` sites, `*results = tw.trace` partial copies, and `SaveGame.cpp:1237-1249` / `Event.cpp:1421-1461` touch `trace_t` directly — and `Event.cpp:1430-1435, 1455-1460` has a separate live bug writing `contents` twice and omitting `entityNum`!)*
   - **Multiplayer ordinals & `WorldStore` safety (`Game_interest.cpp:104-111`, `Game_local_spawn.cpp:1688, 1725-1734`, `WorldStore.cpp:208-219, 1423-1435`):** `Game_interest.cpp:104-111` checks headroom against `ENTITYNUM_FIRST_NON_REPLICATED`; ordinals are positional from `idMapFile::entities`. **MUST skip-in-place** (NEVER remove entries from `idMapFile::entities`!), or `WorldStore` map indices and `mapPatchEntities` break!
   - **Render visibility (`MapInline.h:19-67`, `Misc.cpp:1749-1753`):** `WP-AD8` has no renderer row lane; a skipped prop is rendered solely via dmap inlining in `.proc`, so **`MapInlineEligible` MUST stay a strict precondition** (note `MapInline.h:45` already allows `glb`/`gltf`/`lwo`/`ase`/`ma`/`obj` when inlined!).
   - **`modelscale` CM inversion trap (`CollisionModel_translate.cpp:896`):** `Entity.cpp:355-376` packs `scaleMat * rotMat` into `axis`, **but `CollisionModel_translate.cpp:896` computes `invModelAxis = modelAxis.Transpose()`** — inverting non-unit `modelscale` ($2\times$ renders at $2\times$ but collides at $0.5\times$)!
   - **Stale AAS detection (`MapFile.cpp:1620-1651`):** `idMapEntity::GetGeometryCRC` hashes primitives/terrain only — moving/swapping a model-only baked prop leaves `mapFile->GetGeometryCRC()` unchanged!

---

## 2. Concrete Design & Data Structures

### 2.1 World-Owned `idClipModel` (`id = row + 1`) & Deterministic Skip-In-Place `staticPropTable_t`
- **Zero-Schema-Change Collision Lane (Drops `contactInfo_t` edits completely!):**
  - Each row in `gameLocal.staticProps` owns **one world-owned `idClipModel`** (`entity = gameLocal.world`, **`id = row + 1 >= 1`**) linked into clip sectors!
  - All 6 hit-assignment sites (`Clip.cpp:1053-1054, 1163-1164, 1265-1266, 1409-1410, 1484-1485, 1600-1601`) automatically emit `c.entityNum = ENTITYNUM_WORLD` and `c.id = row + 1` (while world BSP `0` emits `c.id = 0`). Positive `c.id` maps to `INVALID_JOINT`, `(c.entityNum == ENTITYNUM_WORLD && c.id > 0) => row = c.id - 1`, and `GetTraceClipModels` (`Clip.cpp:842`) automatically treats world BSP + static props uniformly when `passEntity == gameLocal.world` — **zero changes needed in `contactInfo_t`, `trace_t`, or `Clip.cpp:1088..1632`**!
  - **Verified RAM cost:** `sizeof(idClipModel) == 168 B` (`Clip.h:119-139`) + `96 B` (1 leaf `clipLink_t` + `clipPackHot_t` + `clipPackCold_t`) = **`~264 B/prop`** (`5.25 MB` table @ 32k props) vs `~1.3+ KB` per `idStaticEntity` (**~80% reduction**, beating Gate AAS-D1's `<= 60%`).
  - Optional 3-line debug fix in `GetModelContactFeature` (`Clip.cpp:1798-1801`, debug-only via `DrawModelContactFeature :2129`): if `!clipModel && contact.entityNum == ENTITYNUM_WORLD && contact.id > 0`, resolve `gameLocal.staticProps.GetCMHandle(contact.id - 1)`.
- **Four Mandatory Lifecycle & Scale Guards (E1, E2, E5):**
  1. **Split Build / Link / Unlink / Destroy Lifecycle (Fixes `world == NULL` & `LocalMapRestart` dangling pointers!):**
     - `LoadMap()` (`Game_local.cpp:1306`, after `clip.Init()` `:1341`): build **unlinked** `staticPropTable_t` + `idClipModel`s (since `gameLocal.world == NULL` here).
     - `BindAndLinkStaticProps(world)`: call at **`Game_local_spawn.cpp:1636`** (after entity 0 `idWorldspawn` spawns at `:1632`) **AND** **`Game_local.cpp:1931`** (after `InitFromSaveGame` restores `world` at `:1930`)!
     - `MapClear()` (`Game_local.cpp:2195`): unlink all static-prop `idClipModel`s and clear `cm->entity = NULL` before `MapClear(false)` deletes `idWorldspawn` (`:2196-2203`, during `LocalMapRestart :1460`)!
     - `MapShutdown()` (`Game_local.cpp:2373`): unlink & destroy `staticPropTable_t` **BEFORE** `clip.Shutdown()` (`:2374`, preventing `Clip_model.cpp:1148-1160` leak warnings).
  2. **64k-Prop Gather Cap (E2):** Widen `idClip` internal `idScratchScope` gather capacity (`Clip.cpp:750, 799, 1021, 1123, 1228, 1338, 1563, 1662, 2095`) from `MAX_GENTITIES` (`32,768`) to `MAX_GENTITIES + gameLocal.staticProps.Num()`.
  3. **`RadiusPush` Optimization (E5):** Add `if ( ent == world ) { continue; }` at `Game_local_world.cpp:931` so explosions don't fire wasted `FastWorldTrace` raycasts at static-prop clip models before calling no-op `world->ApplyImpulse`.
  4. **`WP-AD5` Grid & `ListMapStatics` Parity:** Run `RegisterStaticPropRow()` (`WP-AD5`) across `InitFromNewMap`, `InitFromSaveGame`, and `LocalMapRestart`; extend `idGameLocal::ListMapStatics()` (`Game_local_spawn.cpp:1536`) with row counts/disqualification reasons.
- **Concrete Deterministic Storage, Eligibility & Save Parity (F5–F9, E3):**
  - **Storage (nothing new written to `.map`, `.proc`, or `.cm`):** Worldspawn key (`"staticPropRows" "1"`) + eligibility computed deterministically from `.map` epairs; `.proc` (dmap inlining) for render; per-model collision (`.cm`/`.bcmodel`); `.baas` `'PROP'` for AI. Host, clients, and `rbdmap` read the exact same files identically.
  - **Separate `MapStaticPropRowEligible` (leaving `MapStaticCanSkip` `Game_local_spawn.cpp:1460-1534` unchanged!):**
    - Requires **`MapInlineEligible`** (`idlib/MapInline.h:19-67`), `solid == 1`, zero target/script/`modelTarget` refs, and allowlists **`"aas_solid"`** (define in `base/def/func.def`/FGD, `OD-7`) and **`"aas_types"`** (`"noStaticRow"` works automatically via allowlist rejection; log explicit reason in `ListMapStatics`).
    - **Non-unit `modelscale` guard (E3):** Disqualify non-unit `modelscale` / `modelscale_vec` (`|s - 1| > 1e-4`) so `CollisionModel_translate.cpp:896`'s `Transpose()` never inverts collision scale (or build/cache a scaled `cm_model_t` per unique `(modelName, scaleVec)` and link with pure orthonormal `rotMat`).
  - **Skip-in-place & Save Parity:** Skip eligible props in-place before `Game_local_spawn.cpp:1688` (`ordinalSlot`) without mutating `idMapFile::entities`. Latch `staticPropRowsActive` (`mapKey`, overridden by `!IsMultiplayer() && g_staticPropRows >= 0` **only** in `InitFromNewMap :1710-1765`; forced to `mapKey` in `InitFromSaveGame :1810-2180`; preserved across `LocalMapRestart`; refuse `SaveGame` at `Game_local.cpp:595` whenever `staticPropRowsActive != mapKey`).

### 2.2 Two-Tier Compile-Time AAS Classification, `propBakeCRC` & `'PROP'` Section (`rbdmap`)
Inside `idAASBuild::AddBrushesForMapFile()` (`AASBuild.cpp:773-796, 892, 953-983`):
1. **Large / Structural Props (`radius >= aas_propBakeMinRadius [48.0f]` OR `"aas_solid" "1"`):**
   - Add a model-prop branch (since `AddBrushesForMapEntity` returns early at `:773-776` when there are no primitives) calling `collisionModelManager->LoadModel(modelName, false, cmHandle)` (tool-safe at `CollisionModel_load.cpp:1675-1681`; note `WP-CQ6 §4.5` at `WP-CQ6.md:116` gains this documented exception when `staticPropRows` is enabled).
   - **Add `GetModelNumVertices(cmHandle_t)` and `GetModelNumPolygons(cmHandle_t)`** to `CollisionModel.h:128` / `CollisionModel_load.cpp:1554` so `AASBuild` iterates vertices/polygons cleanly without tripping `Printf` OOB errors (`:1564, :1619`).
   - Transform using entity origin/rotation/`modelscale` (`AASBuild.cpp:778-796`) respecting `AASSolidListsType`, and **apply the concave/arch walkthrough guard to `>= 48u` too** (unless `"aas_solid" "1"` explicitly forces solid) so `>= 48u` archways/doorframes are never sealed!
2. **Staleness CRC (`propBakeCRC` coordinated with `WP-AD7`):**
   - Do **NOT** alter `idMapEntity::GetGeometryCRC` / `idMapFile::SetGeometryCRC` (`MapFile.cpp:1620, 2885`, which would invalidate world `.cm`, acoustics, and stock archive CRCs).
   - Compute `uint32 propBakeCRC = ComputeStaticPropAASCRC(mapFile)` over eligible/AAS-baked model props (model name, origin, axis, collision hash), store it in `WP-AD7` `baasHeader_t` offset `108` (`0` when `staticPropRows == 0`), and verify it right after `aasList[i]->Init(...)` at `Game_local.cpp:1376` (warning/refusing stale `.baas` when `.map` props moved without `runAAS`).
3. **Small / Medium Solid Props (`radius < 48.0f`):** Do NOT carve BSP. From the normalized AAS instance (`WP-AD7`), compute tight 2D floor hulls (`hullVerts2D`, `[minZ, maxZ]`, applying the concave arch guard), intersect expanded `absBounds` via `GetBoundsAreas_r`, and emit the **`'PROP'` section** into `.baas` v1 (`baasPropRecord_t[]`, `propHullVerts[]`, `areaPropOffset[]`, `areaPropIds[]`).
4. **Unified runtime AI awareness:**
   - Full planners (`GetObstacles`, `AI_pathing.cpp:57-61, 412-545`): carve **`MAX_PROP_OBSTACLE_SLOTS`** out of `MAX_OBSTACLES = 256` next to `MAX_WALL_OBSTACLE_SLOTS = 64` via `maxDynamic` (`:424`), querying `.baas` `'PROP'` CSR through `idAAS` (NOT `wallAreaQueue`!).
   - Flow followers (`WP-AD5`): ingest `< 48u` `'PROP'` rows on new map / load / restart via `RegisterStaticPropRow()` into the dynamically sized 64u grid (`aiPropGridCells[]`, `AIN_STATIC_PROP`).
5. **Editor Compile (`WP-EC1`–`WP-EC3`):** `rbdmap` writes `.cm` (`CMBF` v2 + `CMSH`), `.baas` (`'SCC1'` + `'PROP'`), and `.nlw5` (`"stamp"`) via atomic `.tmp` + rename inside Windows job object / POSIX process group.

---

## 3. Ordered Implementation Checklist

1. Add `staticPropTable_t` owning one world-owned `idClipModel` per row (`entity = gameLocal.world`, `id = row + 1`) with split lifecycle: build unlinked in `LoadMap` (after `clip.Init()` `:1341`), unlink in `MapClear()` (`:2195`), `BindAndLinkStaticProps(world)` at `Game_local_spawn.cpp:1636` & `Game_local.cpp:1931`, destroy before `clip.Shutdown()` (`:2374`). Widen `idClip` internal scratch gathers (`Clip.cpp:750..2095`), skip `ent == world` in `RadiusPush` (`Game_local_world.cpp:931`), and add optional 3-line debug lookup in `GetModelContactFeature` (`Clip.cpp:1798-1801`).
2. Implement separate `MapStaticPropRowEligible` (requiring `MapInlineEligible`, disqualifying non-unit `modelscale`, allowlisting `"aas_solid"`/`"aas_types"`, leaving `MapStaticCanSkip` unchanged), add `"aas_solid"` to `base/def/func.def`/FGD (`OD-7`), extend `ListMapStatics()` (`Game_local_spawn.cpp:1536`), and wire skip-in-place + `staticPropRowsActive` save-override refusal (`Game_local.cpp:595`).
3. Add `GetModelNumVertices` & `GetModelNumPolygons` to `CollisionModel.h:128` / `CollisionModel_load.cpp:1554`. Update `AASBuild.cpp:773-796, 892, 953-983` for `>= 48u` CM convex brush bake (with concave/arch guard; note `WP-CQ6 §4.5` exception) and emit `.baas` `'PROP'` + `propBakeCRC` (`baasHeader_t` offset `108`, verified after `Game_local.cpp:1376`).
4. Wire `.baas` `'PROP'` CSR into `GetObstacles()` via `maxDynamic` (`AI_pathing.cpp:57, 60, 424`) and `RegisterStaticPropRow()` (`WP-AD5` dynamic 64u grid), and wire `WP-EC1` `.tmp` + rename staging around `.baas`/`.nlw5`.
5. Measure `g_clipSectorAuto` (`Clip_model.cpp:36`, real base depth **`12` growing by `+2` to `16`** at `:1005, 1105-1114`) on 64k prop maps via `WP-AD0` `clipCensus` (`OD-4`).

---

## 4. Verification & Acceptance Gates

- **Gate AAS-D1 (Zero Joint Collision, Lifecycle, Memory & MP Parity):** On a map with 192+ solid props + `WP-SL1`–`SL6` prefabs + `LocalMapRestart` + quicksave/quickload + `MapShutdown`:
  - Shoot projectiles, run melee/script/push traces against static prop rows: **`c.entityNum == ENTITYNUM_WORLD`, `c.id == row + 1 >= 1`** (zero joint-ID misinterpretation in `Projectile.cpp`/`Push.cpp`/`Script_Thread.cpp`), `contactInfo_t`/`trace_t` unchanged, `~264 B/prop` total (`<= 60%` of `idStaticEntity` RAM), 0 dangling `world` pointers on `LocalMapRestart`, 0 `clip.Shutdown()` link-leak warnings, and `SaveGame` refused cleanly if SP override != map key.
  - Host + client join + `net_mapOrdinals 1`: **0 headroom refusals**, `WorldStore` & `mapPatchEntities` indices intact, identical client prediction traces, `clipTraceTest` + `g_clipSectorVerify 1` report **0 diffs**.
- **Gate AAS-D2 (192-Prop AI Soak & Stale Prop CRC):** R7.7 192-prop strip with `WP-AD5`'s `ai_avoidStaticProps 1` + `ai_flowField 1`: **0/64 stalled imps** (`>= 48u` carved into `.baas`; `< 48u` via `'PROP'` CSR + dynamic 64u grid; `>= 48u` and `< 48u` arches both passable); moving a baked model prop in `.map` without `runAAS` is caught by `propBakeCRC`.
- **Gate AAS-D3 (`WP-EC1` Cancel Safety):** Mid-compile Stop during `rbdmap` + `aasrouterbake` terminates cleanly via job object / process group and leaves prior valid `.baas`/`.nlw5` intact.
