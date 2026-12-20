# `WP-SL5` — Drawing placed copies with no entity

**Track:** 6 (Sharelocked Prefabs; drafted as cluster F), renderer
**Priority / Order:** after `WP-SL3` (it reads the `sharePlaces` block and the chunk models `WP-SL3` writes) and after
`WP-SL0`'s run-time measurements S0-6/S0-7, which can overturn the choice below. The instanced drawing step (2.6) is a
later, separately measured part.
**Primary Owners:** `neo/renderer/RenderWorld_load.cpp`, `neo/renderer/RenderWorld_local.h`, `neo/renderer/Model.cpp`
(the area model's surface list; not read), `neo/renderer/tr_trisurf.cpp` (static blocks, unchanged code).

Line numbers are join-91m's (`5d1c353f`); re-verify on the plan's target branch.

---

## 1. Purpose

Draw every shared copy with no game entity, no save state and no network state, from one compiled chunk model and
one record a copy, so that the shipped map files hold the chunk once.

## 2. Design

### 2.1 How the world is drawn today (read)

- Every portal area's model `_area<N>` becomes one render-entity definition made by the render world itself, not by the
  game: `RenderWorld_load.cpp:2213` loop over areas, `:2226` `idRenderEntityLocal* def = new( TAG_RENDER_ENTITY ) idRenderEntityLocal;`,
  `:2241` `def->parms.hModel = renderModelManager->FindModel( va( "_area%i", i ) );`, placed at the area's chunk origin
  (`:2296` `def->parms.origin = chunk.origin;`), linked to its one area (`:2311` `AddEntityRefToArea( def, area );`).
- Definitions share one list and one cap with the game's: `RenderWorld_local.h:40` `const int RENDER_ENTITY_BITS = 16;`,
  `:43` `const int MAX_RENDER_ENTITY_DEFS = 1 << RENDER_ENTITY_BITS;`, sized by the comment at `:38`: "a full table of
  entities with two definitions each only just fits, and one with three does not". At the cap the load stops:
  `:2221` `if( index == -1 && entityDefs.Num() >= MAX_RENDER_ENTITY_DEFS )` / `:2223` `common->Error( ... "no free entity definition for area %i of %i" ...`.
- A map restart that keeps the map frees the definitions and makes the area ones again (`:1819` `FreeDefs();`,
  `:1821` `AddWorldModelEntities();`); the models stay loaded.
- Per frame, each definition the portal flood reaches gets a frame-allocated view entity (`RenderWorld_portals.cpp:119`
  `viewEntity_t* vModel = ( viewEntity_t* )R_ClearedFrameAlloc( sizeof( *vModel ), FRAME_ALLOC_VIEW_ENTITY );`) and one
  job (`tr_frontend_addmodels.cpp:2207` `tr.frontEndJobList->AddJob( ( jobRun_t )R_AddSingleModel, vEntity );`), which
  walks every light of the view (`:717` `for( viewLight_t* vLight = viewDef->viewLights; vLight != NULL; vLight = vLight->next )`),
  tests a whole static multi-surface non-world model against the occlusion buffer once (`:965`
  `if( !model->IsStaticWorldModel() &&`, `:1016` `if( !R_MocTestBox( ...`), then makes its surfaces' draw surfaces.
- Each visible light allocates a byte per definition of the world every frame (`tr_frontend_addlights.cpp:1016`
  `vLight->entityInteractionState = ( byte* )R_ClearedFrameAlloc( light->world->entityDefs.Num() * sizeof( vLight->entityInteractionState[0] ), FRAME_ALLOC_INTERACTION_STATE );`),
  and the interaction table is entities x lights (`RenderWorld.cpp:2434` `interactionTableWidth = entityDefs.Num() + 100;`,
  `:2436` the dense bytes; above `r_interactionTableMaxMB` it goes sparse, `:2438`; a dense table above `INT_MAX` bytes
  is an error, `:2444`-`:2446`).
- Area models upload their surfaces in shared static blocks for joined draws (`tr_trisurf.cpp:3560`
  `r_staticAreaBlocks`, `:3597`-`:3599` `R_CreateStaticBuffersForAreaModel`); a block holds at most 65,536 vertices (its
  comment, `:3591`).
- The light-grid ray bake treats area-model surfaces as "world" for its back-face rule
  (`RenderWorld_lightgrid_rays.cpp:1509` `const bool worldModel = parms.hModel->IsStaticWorldModel();`), and takes every
  static definition into its scene (`:1482`, `:1491`).

### 2.2 The two candidates

**(A) One shared model a chunk, a world-owned definition a copy.** At load, after the area definitions, one
`idRenderEntityLocal` per shared record: `hModel` = the chunk model, origin and axis from the record, linked to its
area(s) as `AddWorldModelEntities` links area models.

**(B) Copies stamped into their area's model at load.** After the area models are loaded and before their static
buffers and definitions are made, each shared record appends to its one area's model (`WP-SL3` 2.2) the chunk model's
surfaces transformed into that area's chunk-origin space: position `R v + t - chunkOrigin`, normal and tangent `R n`.
No definition is added; the copy is part of `_area<N>`.

| | (A) definition a copy | (B) stamped into area surfaces |
|---|---|---|
| video memory | chunk once: town building about 0.4-1 MB per 400 copies saved vs (B) (estimate: about 1,000 vertices x 32 B a copy) | as all-unique: every copy's vertices and indices |
| bytes on disk (`.proc`) | chunk once + records (`WP-SL3` 2.6) | the same as (A) |
| `.bproc` cache | chunk once + records | the same: stamping happens after the cache is read, never written into it |
| front end per visible copy | one view entity, one job, a loop over the view's lights, one occlusion box test, its draw surfaces; no draw joining across copies (Carbon's estimate 0.5-1.5 ms per 1,000 visible copies; not measured) | no per-copy work beyond its surfaces, which are area surfaces: the all-unique compile's cost (a surface a chunk material per copy instead of merged per 512 cell, same order of count: the 400-town wrote 1,024 surfaces in area 0, `town_copies_400.log:108`) |
| per-frame memory not tied to visibility | `entityDefs.Num()` bytes per visible light per frame, grows with all copies in the map | none |
| caps at full scale | 65,536 definitions shared with the game (`RenderWorld_local.h:43`): copies spend the reserve the comment at `:38` sized for two definitions an entity; at the cap the load stops (`:2223`). The dense interaction table grows by copies x lights | none new: surfaces are an `idList`; a block of 65,536 vertices starts the next block |
| copy in two areas | a reference per area; drawn whole from each | `WP-SL3` emits it as world faces (Owner decision 1 there) |
| light lists, shadows | per definition, made at load (static interactions) | the area definition's, made at load over its surfaces, appended ones included |
| light-grid back-face rule, occlusion fill | copies are not "world" (`:1509`) | copies are world, as all-unique |
| LOD, distance fade | possible per copy (a model LOD needs a chunk LOD that nothing makes) | none, as world surfaces |
| map restart (`:1819`-`:1821`) | the definitions are made again | nothing to do: the stamped surfaces stay in the retained area models |

### 2.3 Recommendation: (B) first

(B) draws exactly what an all-unique compile would, minus the world-only passes of `WP-SL3` 2.3, at the all-unique
frame cost, spends no definition and touches no front-end code. It saves the files, not video memory. (A) saves video
memory and pays per copy every frame and against the definition cap the game also needs.

**What overturns it (from `WP-SL0`):** S0-6 (frame time of `town_shared_*` against `town_copies_*` at the same poses,
an upper bound of (A)'s per-copy cost because the shared map's copies are full game entities) and S0-8 (the census's
count of copies and their vertex bytes). If the census shows copy vertex memory that matters within the 8 GB video
budget on the user's maps **and** S0-6 shows the per-copy cost of (A) small at the visible counts those maps reach,
(A) becomes the first build. The judgement of "matters" is the user's with those numbers; no threshold is set here.

### 2.4 (B) in full

1. **Read.** `InitFromMap` reads the `sharePlaces` block or tagged chunk (`WP-SL3` 2.6) into a list (chunk model
   names, records). Chunk models are loaded as every `.proc` model is (`RenderWorld_load.cpp:1904`
   `renderModelManager->AddModel( lastModel );`).
2. **Stamp.** After the parse/cache read and before `AddWorldModelEntities` (`:2163`): for each record with one area and
   no "emitted in world" flag, append to `_area<area>` one surface per chunk-model surface (**changed in review, 2.7
   item 1:** the stamped triangles are gathered by material and 512 cell into one surface a bucket, and the
   occlusion triangles and the area model's flags are made as well). The vertex copy uses the
   record's double origin minus the area's chunk origin (`SetAreaChunk`, `:243`) in double, rounded once to float, so
   positions far from the world origin keep the precision of the area's own vertices. Each surface keeps its material.
   Indices are copied. Bounds recomputed. The texture coordinates are the chunk's (texture lock is in the chunk:
   `WP-SL2` 2.3 applies only to the bakes that expand brushes; the drawn chunk model is in chunk space and moves rigidly,
   which is texture lock). The stamped surfaces come after dmap's surfaces in the area, so the emissive-panel and
   decal-projection maps that index area surfaces by number stay valid (they are built per area surface index:
   `areaSurfaceToPanel`, `RenderWorld_load.cpp:1123`; not read in full).
3. **Tangents.** The chunk model's tangents are rotated with it; an area's cross-surface tangents
   (`R_DeriveAreaTangents`, `:544`, run when `r_areaTangents` is set) are derived when the area model is parsed, before
   the stamp: copy surfaces keep their own. Difference to all-unique: tangents are not welded across a copy's border
   (no visible difference expected; Gate SL5-B images).
4. **Guard.** A model flag "copies stamped" (proposed) stops a second stamp on the retained-map path (`:1819`).
5. **Upload, lights, culling:** unchanged code: the area model's static buffers (`tr_trisurf.cpp:3597`), the static
   interactions of the area definition, per-surface culling and occlusion.
6. **A copy in no area** (buried): nothing. **Missing chunk model:** warning, record skipped (the compile already refused
   it, `WP-SL2` 2.7).

Memory for the stamped surfaces equals the all-unique compile's; load cost: one transform per vertex (estimate at
10,000 copies of about 1,000 vertices: 10 million vertices, well under a second; measured by Gate SL5-C).

### 2.5 (A) in outline, kept for the measurement

If S0-6/S0-8 select (A): definitions made in `AddWorldModelEntities` after the area ones, each refusing at the cap as
`:2221` does; linked to each area of its record; marked as world-owned so the game never sees them; the front-end, the
interaction table and the per-light state of 2.1 grow with the copy count. Its design is Carbon's (`carbon/report-d3.md`
section 3), whose line citations were spot-checked by the director.

### 2.6 Later, optional, measured: batched drawing

For (A) only, and only if a measurement shows the front end bound by many visible copies: instanced drawing of one
chunk model for many copies in one draw. Off by default, census-gated as the plan gates `WP-SK2` and `WP-CQ5`. Not
designed here.

### 2.7 Corrections and additions from review r2 (Carbon, `review/r2/carbon/report.md`; each cited line checked by the director)

1. **Stamping is not "unchanged code" (C-8, MAJOR as drafted; C-15).** Four things the draft's 2.4 left out, each needed for candidate (B) to cost what unique brushes cost:
   - **Occlusion.** A model gets the triangles the occlusion test fills its buffer with only when it is a world area model or its material is an occluder (`renderer/Model.cpp:1406` `if( isStaticWorldModel || surf->shader->IsOccluder() )`, `:1408` `R_CreateMaskedOcclusionCullingTris( surf->geometry );`). A chunk model is neither, so stamped copies would hide nothing behind them. The stamp builds those triangles for each stamped surface.
   - **The area model's own state.** Its flags for drawing, shadow casting, interacting and occluding surfaces (`Model.cpp:1432-1450`) and its bounds are refreshed after the stamp, and an area that had no world surface of its own gets its chunk origin (`RenderWorld_load.cpp:517-535`).
   - **Surface count and joined draws.** An area is one job on one thread (`tr_frontend_addmodels.cpp:2207`). Appending a surface for each material of each copy gives 10,000 copies of a four-material chunk 40,000 surfaces in one area, about ten times what an all-unique compile makes of the same geometry (it merges by material within each 512 cell), all culled on one thread, and the copy-by-copy order alternates materials, so neighbouring surfaces never join into one draw (the sort that would group them skips world models, `Model.cpp:1460`). **Rule:** the stamp does not append a surface a copy; it gathers the stamped triangles by material and by the compile's 512 cell and makes one surface for each such bucket, after the surfaces the compile wrote (so tables indexed by the compile's surface numbers stay valid). Surface counts then match an all-unique compile's order of size.
   - **The binary cache.** The `sharePlaces` chunk is written into the `.bproc` when the `.proc` is parsed (`RenderWorld_load.cpp:2135`) and read back at `:1963`.
2. **A cap candidate (B) does meet (C-18; the draft said "none new").** Static vertex memory is one arena with a set size: `r_staticVertexMB`, default 1,024 MiB, at most 4,095 (`renderer/VertexCache.cpp:48-49`, `VertexCache.h:90`). Stamped copies take the memory unique brushes would: by the reviewer's estimate (1,000 vertices of 32 bytes a copy) the default is passed at about 33,500 copies and the maximum at about 134,000. An all-unique map of the same size meets the same cap; candidate (A) does not, since it holds each chunk once. This belongs in Owner decision 1.
3. **Per-frame counts at full scale (Carbon's table; names checked).** With every copy in view: `MAX_SORTED_DRAW_SURFS` (`renderer/RenderCommon.h:138`) and the frame memory of 128 MiB (`renderer/tr_frontend_main.cpp:54`) are passed at some hundred thousand surfaces. Item 1's merging keeps (B) at the all-unique count. For (A): 65,536 definitions (`RenderWorld_local.h:43`).
4. **Gates (C-23):** Gate SL5-C adds 10,000 copies, and counts surfaces and joined draws against the reference.

## 3. CVars and commands (all proposed)

| Name | Flags | Default | Meaning |
|---|---|---|---|
| `r_shareStamp` | `CVAR_RENDERER \| CVAR_BOOL \| CVAR_INIT` | `1` | stamp shared copies into area models at load; 0 = skip (copies invisible: a test switch) |
| `r_shareInfo` | `CMD_FL_RENDERER` | command | per area: stamped copies, surfaces, vertices, bytes |

## 4. Verification gates and rollback

- **Gate SL5-A (completeness):** for every record of the town, rotated town and two census maps, `r_shareInfo` counts
  equal `WP-SL3`'s `dmap_shareReport` (one-area records); `listMap` render-definition count equals the all-unique
  compile's.
- **Gate SL5-B (images):** the poses of `WP-SL3` Gate SL3-C, shared compile against `dmap_shareExpand 2`, compared as
  there; differences allowed only of the kinds listed in `WP-SL3` 2.3.
- **Gate SL5-C (cost):** at the same poses, `com_speeds 1` front-end and back-end ms and `r_showPrimitives 1` counts
  (`RenderSystem_init.cpp:252`), shared vs reference, both orders, same day (memory: same-day baseline); load time of
  the map; video memory as reported by `listMap`'s MAP rows (`SysCmds.cpp` `Cmd_ListMap_f`).
- **Gate SL5-D (restart):** `restartMap` / reload twice: surface counts unchanged (no double stamp).
- **Rollback:** recompile with `dmap_shareExpand 2` (all-unique); `r_shareStamp 0` only for diagnosis.

## 5. Owner decisions

1. **(A) or (B) as the first build:** recommendation (B); the user decides after `WP-SL0` S0-6 and S0-8 (2.3).
2. **Video memory of copies:** under (B) a sharelocked prefab saves file bytes and compile time, not video memory. The
   user should know this before locking prefabs for memory reasons; (a) accept for the first build; (b) require (A).
   Recommendation: (a), revisited with S0-8. This and `WP-SL4` Owner decision 1 are one message to the owner (review, B-42): under the recommended forms sharelocking saves files and compile time and no memory in the running game.

## 6. Not verified

- Line numbers are join-91m's; re-verify on the plan's target branch.
- Not read: `idRenderModelStatic`'s surface list and `FinishSurfaces`, `AddEntityRefToArea`, the masked-occlusion fill,
  the static interaction creation (`Interaction.cpp`), `R_DeriveAreaTangents`, how `listMap` reports video memory.
- Video-memory and front-end figures are estimates or Carbon's; none was measured. That copy surfaces appended after
  dmap's keep every per-surface-index table valid is inferred from where they are appended, not checked in each table.
