# `WP-SL4` — Collision: baked as unique, stored shared, stamped at load

**Track:** 6 (Sharelocked Prefabs; drafted as cluster F), collision
**Priority / Order:** after `WP-CQ6` (its section directory carries this package's data; see 2.8) and after
`WP-SL2`. Independent of `WP-SL3`/`WP-SL5` except that the build reads the `.proc` nodes `WP-SL3` writes (2.1).
Before `WP-CQ4` or after it: neither changes the other's structures (2.8).
**Primary Owners:** `neo/cm/CollisionModel_load.cpp`, `neo/cm/CollisionModel_files.cpp`, `neo/cm/CollisionModel_local.h`,
a new `neo/cm/CollisionModel_share.cpp` (proposed), `neo/tools/compilers/dmap/dmap.cpp` (the strip order, 2.1).

Line numbers are join-91m's (`5d1c353f`); re-verify on the plan's target branch.

---

## 1. Purpose

The user's fixed points: the same trace speed as today, solid insides, no catching at edges or seams. This package
makes the game's world collision model of a map with sharelocked copies **the same model, bit for bit, as the model of
the same map compiled with every copy as unique brushes**, while the `.cm` file stores each chunk's share once.
A trace runs the code it runs today on one model with one tree; nothing is added per copy at trace time.

## 2. Design

### 2.1 How the world model is built today (read), and what "as unique" means

- The world model is `CollisionModelForMapEntity` of entity 0 (`CollisionModel_load.cpp:5130`
  `cm_model_t* model = CollisionModelForMapEntity( mapEnt );`; the first model is named `"worldMap"`, `:4708`). It
  converts **every brush first** into a `cm_brush_t` filtered into the node (`:4752`
  `ConvertBrush( model, static_cast<idMapBrush*>( mapPrim ), i, originOffset );`, `:3634` `AddBrushToNode( model, model->node, brush );`),
  builds an axial tree from them (`:4775` `model->node = CreateAxialBSPTree( model, model->node );`), clears the weld
  hash (`:4797` `ClearHash( bounds );`), then makes each side's polygon (`:4812` `ConvertBrushSides( ... )`).
- A side's winding is clipped in a brush-local frame in double (`:3472`
  `made = CM_LocalWindingDouble( dPlanes, mapBrush->GetNumSides(), i, skip, localFrame, w );`) from the map points
  (`:3162`), then `PolygonFromWinding` (`:3508`): for the world, a polygon the `.proc` BSP puts wholly in solid is dropped
  (`:2941` `if( numModels == 0 )`, `:2944` `if( ChoppedAwayByProcBSP( *w, plane, contents ) )`); then
  `WindingOutsideBrushes` chops it by **every other brush of the model** with the same contents (`:1291`
  `if( b->primitiveNum == list->primitiveNum )` skips only its own brush; `:1296` `if( b->contents != list->contents )`).
  It returns one winding: none if contained, the one fragment if one is left, else **the unchopped winding**
  (`:1393` `if( numModels != 0 )` `return w;`, and for the world one fragment the `.proc` BSP does not drop, else `w`).
- `CreatePolygon` welds points into vertices through a hash (`:2710`
  `if( idMath::Fabs( v[i] - idMath::Rint( v[i] ) ) < INTEGRAL_EPSILON )` snaps near-integers; `:2726` a point within
  `VERTEX_EPSILON` 0.1 of a stored vertex **is** that vertex), shares an edge with at most one opposite user
  (`:2796` `if( model->edges[e].numUsers != 1 )`), and files the polygon into the tree (`:2924`).
- `FinishModel` (`:4024`): merges coplanar polygons across the whole tree (`:4028` `MergeTreePolygons`), marks internal
  edges (`:4031` `FindInternalEdges`), computes edge normals from every user polygon (`:4034`; `:563`
  `if( edge->numUsers == 1 )` gives the in-plane outward normal, `:589`-`:590` average with
  `s = 0.5f / ( 0.5f + 0.5f * dot );`), compacts arrays (`:4040` `OptimizeArrays`), numbers polygons in tree-walk order
  (`:4054` `NumberPolygons( model );`, `:3966`-`:3979`).

Every one of these steps couples a copy to what it touches: the world's floor is chopped (or not) by a copy's
brushes, a copy's bottom faces are removed by the floor, vertices within 0.1 weld across objects, polygons merge across
objects, edges become shared and internal across objects, and edge normals average across objects. **"As unique"**
therefore means: entity 0 holds the expanded copy brushes (`WP-SL2` 2.3) and this whole build runs unchanged. It needs
two orderings fixed:

1. dmap strips map-only primitives before the collision build (`dmap.cpp:860`-`:866`). The expanded brushes are
   ordinary primitives of entity 0, so the strip does not touch them; the chunk's own primitives are stripped as now.
2. `ChoppedAwayByProcBSP` reads the `.proc` nodes (`:5123` `LoadProcBSP( mapFile->GetName() );`). `WP-SL3` writes the
   world BSP built on expanded brushes (`WP-SL3` 2.1), so this test is the as-unique one.

### 2.2 Direction challenged (in part): the per-copy data is not "small data at the seams"

The director's direction (`review/design2/RULINGS.md` 4.3) stores "per copy, the record and the small data that makes the copy equal to
the as-unique bake (for example which edges are internal)". The source shows three things that make that description
too narrow:

- **The world's own elements change because of copies** (chopping, welding, merging, internal edges, normals). The
  world part is unique data and is stored whole anyway, so this costs nothing new, but a design that stores "chunk +
  per-copy seam edits" and builds the world part without copies would be wrong at every contact.
- **Numbering is global.** A contact reports model indices: an edge (`CollisionModel_translate.cpp:334`
  `tw->trace.c.modelFeature = edgeNum;`), a vertex (`:529` `tw->trace.c.modelFeature = v - tw->model->vertices;`) or a
  polygon id (`:419` `tw->trace.c.modelFeature = PolygonId( tw->model, poly );`), and polygon ids follow the tree walk,
  so one copy's polygons are spread through the id table.
- **The tree is global.** Its nodes and references depend on every brush and polygon (`:4775`, `:2924`). Stored as
  `WP-CQ6` stores it, it is the largest per-copy cost (2.6).

So the right form is a **predictive codec**: the encoder predicts every element of a copy from the chunk and the
record with one function, stores only the outcome of each prediction (hit, or the literal value), and proves at bake
time that decoding reproduces the as-unique model bit for bit. Correctness never depends on the prediction being
good; only the file size does. The rest of the direction stands and is adopted: one model, one tree, stamped at load,
same code at trace time.

### 2.3 The canonical model and the one stamping function

- `M_U` = the world model the stock build makes of the expanded map (2.1). `cm_shareEncode` (proposed) writes it in
  two parts: the **base** (`WP-CQ6`'s arrays, with the elements of copies left out) and the **share section**
  (2.4). `CM_ShareStamp( model, mapFile, record, script )` (proposed, `CollisionModel_share.cpp`) is the **only** code
  that writes copy elements into a model, used by:
  - the encoder, with an empty script, to make the prediction it compares against `M_U`;
  - the encoder again, with the script it just wrote, to decode into a scratch model that is compared with `M_U`
    field by field (vertex bits, edge `internal`/`numUsers`/`normal` bits, polygon edges/plane/bounds/material/contents,
    brush planes/bounds/contents, node planes, reference order, polygon ids). Any difference stops the compile;
  - the game's loader, with the same bytes.
- **Predictions** (per copy, in creation order):
  - brushes: `MapShare_ExpandBrush` (`WP-SL2` 2.3) of the chunk brush, then the stock `ConvertBrush` maths on it
    (planes `:3536` `planes[i] = mapBrush->GetSide( i )->GetPlane();`, `FixDegeneracies`, bounds). The loader has the
    map: `idCollisionModelManager::LoadMap` gets the parsed `idMapFile` (`Game_local.cpp:1295`
    `collisionModelManager->LoadMap( mapFile, false );`), whose chunks and records `WP-SL2` keeps
    (**overruled in review, 2.11 item 6:** the section stores the chunks' brush sides itself, and the loader needs
    the collision file only);
  - polygons: the stock winding of each side of the expanded brush (the code of `:3445`-`:3490`, called, not copied),
    its plane and bounds; the outcome of `ChoppedAwayByProcBSP` and `WindingOutsideBrushes` is a script entry
    (kept / removed / replaced by a literal winding);
  - vertices and edges: the encoder records the outcome of each `GetVertex`/`GetEdge` call of the copy in creation
    order (new / weld to index n / reversed share of edge n); the decoder replays them **without** the hash, which the
    loader never builds;
  - merges, `internal` flags: script entries (a merged polygon is a literal; `internal` one bit an edge);
  - edge normals: the stock `CalculateEdgeNormals` (`:535`) over the finished model, at load, the same walk the build
    did (`:4034`), as the text `.cm` path already does today (`CollisionModel_files.cpp:631`
    `CalculateEdgeNormals( model, model->node );`). The encoder checks the recomputed normals against `M_U`'s; a
    mismatch is stored literally.
- **Arithmetic:** the expansion's (`WP-SL2` 2.3) plus the stock functions it calls; same compiler conditions;
  Gate SL4-A proves Windows and Linux agree.

The game therefore holds exactly the model the compiler compared with `M_U`. "Exact equality with the all-unique
build" is reachable and is gated, not argued.

### 2.4 The file: a section in `WP-CQ6`'s directory

`WP-CQ6` reserves a trailing directory `{ uint32 fourCC; uint64 offset; uint64 byteSize; }` (`WP-CQ6.md` 3.2).
This package adds fourCC `CMSH` (proposed) and a model flag "base arrays partial" (proposed). Contents:

| Part | Bytes (estimate) |
|---|---|
| header: counts, recipe version, map CRC | 32 |
| per chunk: name, its own collision built alone in its frame (statistics, size prediction only) | `CMBM`-like, about 30 KB for the town building (its `.cm` alone: 33 KB text) |
| per record: chunk index, rotation 9 floats, origin 3 doubles, first vertex/edge/brush index | 64 |
| per record: creation script (run-length coded outcomes), polygon id list (copy polygon -> id, delta coded), `internal` bits, literals | estimate 0.3-1.5 KB, measured by Gate SL4-E |
| tree nodes and references of the whole model, as `WP-CQ6` stores them (24 B a node, 4 B a reference) | from the town log: 50,202 nodes and 129,924 references at 400 copies = 1.72 MB, **about 4.3 KB a copy** |

So the town's 13.4 MB text `.cm` would become roughly 2-2.5 MB at 400 copies (estimate), not 33 KB: the tree of a
model with 400 buildings in it is 400 buildings' worth of tree. Two ways to cut the tree's share are kept as Owner
decision 2.

### 2.5 Load

1. read base arrays into a model allocated at full size (counts from the header);
2. per record: `CM_ShareStamp` (expansion of 27-30 brushes, stock winding clips, script replay);
3. read nodes and references (tree) into the model; number polygons from the stored id lists;
4. `CalculateEdgeNormals`; apply literal normals.

Cost estimate (not measured): step 2 is the per-brush part of the stock build without the chopping, welding and
merging, which dominate it; the whole stock build of the 400-copy town took 525 ms (`town_copies_400.log:4880`
`dmap phase cmBuild 525`), so step 2 is expected well below that at 400 copies and linear in copies. Measured by
Gate SL4-E against the `WP-CQ6` load of the all-unique file.

### 2.6 Run-time memory equals an all-unique map's

The stamped model **is** the all-unique model. From the 400-copy town (`town_copies_400.log:4845`-`:4856`):
89,608 vertices x 24 B, 121,613 edges x 36 B, 38,406 polygons (2,850 KB), 10,806 brushes (1,519 KB), 50,202 nodes x 48 B,
97,723 + 32,201 references x 16 B: **15,128 KB, 37.8 KB a copy** (sizes match `CollisionModel_local.h:93`-`:190`:
`cm_vertex_t` 12 + 3 x 4 = 24, `cm_edge_t` 36, `cm_node_t` 48, references 16, on 64-bit). For a 30-brush chunk at
10,000 copies: about **380 MB** (scaled estimate); at the 16 GB RAM budget that is 2.3 %. The chunk-once alternative
(2.7) needs about 40 KB in total plus a clip model a copy. This is the price of exactness; it is reported, not capped.

### 2.7 The alternative, weighed: one model a chunk, world-owned clip models, a per-copy edge mask

| | Stamped (recommended) | Clip models + edge mask |
|---|---|---|
| trace cost | today's: one `Translation` on model 0 (`Clip.cpp:1471`); the tree is deeper by about log2 of the copies a node holds | today's world trace **plus** one full `Translation` per copy whose clip bounds the trace touches (`Clip.cpp:1532`-`:1533`), each repeating the set-up: `SetupTrm` (`CollisionModel_translate.cpp:984`), the trm rotated into a rotated copy (`:1002`-`:1009`), its planes (`:1047`-`:1052`), heart planes; plus the sector walk and the candidate list sized `MAX_GENTITIES` (`Clip.cpp:1500`) |
| exactness | bit for bit the all-unique model (gated) | not reachable: no chopping across models (`WindingOutsideBrushes` gets the model's own head node, `CollisionModel_load.cpp:2952`), no welding (`:4796` "different models do not share edges and vertices with each other"), no merging, the `.proc` test only for model 0 (`:2941`), and edge normals of seam edges stay in-plane (`:565`-`:567`) instead of averaged (`:589`-`:590`); the mask fixes only the `internal` flag (`:262` `if( edge->internal )`) |
| seams | as all-unique | the epsilon edge (`:297`-`:298`, `edge->normal * CM_CLIP_EPSILON`) of a seam edge that is shared but not internal in the all-unique model differs: contacts and slides at such corners differ from the unique build |
| memory | 37.8 KB a copy (2.6) | chunk once + about 0.1-0.2 KB a copy (clip model, mask; estimate) |
| load | decode (2.5) | link N clip models |
| entity/contact | world, as today | needs `Clip.cpp` changes for owner, contact features (Carbon's report, three places) |

**Recommendation: stamped.** It is the only one of the two that can be proven equal to the unique build, and it adds
nothing per trace. The direction's choice stands; its form changes (2.2).

### 2.8 Fit with `WP-CQ6`, `WP-CQ4`, the text path

- `WP-CQ6` must land first: the shared form exists only in its binary file. With `cm_writeBinary 0` (its rollback) the
  compiler writes the whole all-unique model as text (no sharing; correct, large).
- `WP-CQ4` changes run-time structures and scratch state; the stamped model has the same structures, so it needs
  nothing from this package and this package nothing from it, if `CM_ShareStamp` writes through the same allocators.
- `MapGraphDirector`'s CRC sniff at byte 12 (`WP-CQ6` 4.3) is unchanged.
- The engine's own collision build (`CollisionModel_load.cpp:5094`, removed for normal play by `WP-EC2`): where it
  remains (debug), it must parse with `SetExpandShare( true )` to build the same model.

### 2.9 Counts with a type limit, and what happens at the cap

| Count | Type, line | At the cap |
|---|---|---|
| models | `MAX_CM_MODELS` `( 1 << CM_MODEL_BITS )`, 13 bits (`CollisionModel_local.h:49`-`:53`) | not touched: copies take no model |
| windings of one chop | `MAX_WINDING_LIST 128` (`:67`) | `ChopWindingWithBrush` warns and returns (`CollisionModel_load.cpp:1197`-`:1200`), leaving the winding unchopped by that brush: **the 400-copy town already hits it 4,728 times** on primitive 0, the floor (`town_copies_400.log:114` onward). The floor keeps polygon area under the buildings, inside solid brushes; same in shared and unique builds |
| edges of a polygon | `CM_MAX_POLYGON_EDGES 64` (`:42`) | truncated with a warning (`CollisionModel_load.cpp:2904`-`:2907`) |
| polygon/brush memory | `int polygonMemory`, `int brushMemory` (`CollisionModel_local.h:227`, `:229`) | 2^31 bytes: at the town's 7.1 KB of polygons a copy, about 300,000 copies |
| model statistics | `int usedMemory` (`:237`) | 2^31 bytes at 37.8 KB a copy: about **56,800 copies** of the town building; signed overflow in a statistic `GetModelMemory` sums (`:4928`). Proposed: `int64` |
| vertex, edge, polygon counts and edge indices | `int`, signed edge numbers | 2^31 |
| edge users | `unsigned short numUsers` (`:107`) | the build allows two (`:2796`) |
| the weld hash | `VERTEX_HASH_SIZE` 4,096 buckets, `EDGE_HASH_SIZE` 16,384 (`:58`-`:60`) | no cap; chains grow with the world's vertices: compile time only, the loader does not hash |

### 2.10 What a hit on a copy reports; save and network

A hit is a hit on model 0: `results.c.entityNum = results.fraction != 1.0f ? ENTITYNUM_WORLD : ENTITYNUM_NONE;`
(`Clip.cpp:1472`), `tw.trace.c.id = 0;` (`CollisionModel_translate.cpp:878`), the polygon's material and contents
(`:331`-`:332`), and the feature indices of 2.2, all equal to the all-unique build's. `GetModelContactFeature` takes
handle 0 for the world (`Clip.cpp:2153` `handle = 0;`) and works unchanged. Save games and snapshots carry nothing of
the world model; nothing new is saved or sent.

### 2.11 Corrections and additions from review r2 (reviewer B, `review/r2/opusB/report-part2.md`; each cited line checked by the director)

1. **The game must check what it decoded (B-30, MAJOR as drafted).** Section 2.3 says the game "holds exactly the model the compiler compared". The comparison runs inside `rbdmap` on the machine that compiles. The game decodes in another program, perhaps on the other operating system or on a processor that takes another code path, and `WP-SL2` 2.3 secures only its own add-and-multiply recipe, not the stock functions the decoder calls (plane set-up, `FixDegeneracies`, the double winding clip: not read for approximate or processor-dispatched maths). A mismatch would give, silently, a collision model that is not the verified one: the very failure the fixed points forbid. **Rule:** the compiler stores a digest of the all-unique model's arrays in the `CMSH` header; the loader recomputes it after decoding and refuses the map on a mismatch, with the note of `WP-EC2`. Gate SL4-F.
2. **The tree need not be stored, and most outcomes need not be either (B-31, B-32).** The build makes the tree from brushes alone, before any polygon exists (`CollisionModel_load.cpp:4771` `brushCount = CM_CountNodeBrushes( model->node );` to `:4776`, then `CreateAxialBSPTree`), and files polygons into it as they are created (`:2924` `R_FilterPolygonIntoTree( model, model->node, NULL, p );`). A decoder that follows the build's order (all brushes, the tree, polygons in creation order, the stock merges and edge marking) rebuilds nodes, references, welds, shared edges, merges, internal flags and normals exactly; only the outcomes of the chopping must come from the file. That removes the 4.3 KB a copy of Section 2.4, which is most of the shared file. (A map with meshes builds its tree after their polygons, `:4827`: that order is followed too.) The price: such a decoder is most of the collision build running in the game at load. See Owner decisions 2 and 3, restated below.
3. **The decode is serial (B-40).** A later copy's vertex can weld onto an earlier copy's (`:2722-2731`; the hash chain inserts at its head, `idlib/containers/HashIndex.h:233-234`), so copies are decoded in record order, one after another. Section 2.5's cost estimate is for one thread.
4. **"Same trace speed" needs a timing, not only equal values (B-33).** Equal arrays give equal work per trace; where the loader places nodes and polygons in memory is its own choice. Gate SL4-E adds a trace timing of the shared load against the all-unique load.
5. **Section 2.8, last item:** `WP-EC2` leaves no collision build in the game program at all, so there is no debug build there to keep in step.

6. **The collision file stays self-contained (C-11, MAJOR as drafted; `review/r2/carbon/report.md`).** Section 2.3 had the loader take the chunks' brushes from the parsed map. `LoadCollisionModelFile( name, mapFileCRC )` (`CollisionModel_files.cpp:655`) takes no map, and `cmDumpText` and `cmVerifyBinary` (`WP-CQ6`, used by this package's own gates) read a collision file alone. **Rule:** the `CMSH` section stores each chunk's brush sides itself (the reviewer's estimate: about 10 KB for 30 six-sided brushes) in place of the chunk's stand-alone collision model, which nothing used; the decoder needs the collision file and nothing else.
7. **Form (b) needs slot maps (C-7, MAJOR as drafted).** Merging frees polygons and appends merged edges at the end of the edge array (`MergeTreePolygons`, `CollisionModel_load.cpp:4028`), `OptimizeArrays` compacts vertices and edges (`:4040`), and polygons **and brushes** are numbered by the tree walk. "First vertex, edge and brush index a record" (2.4) cannot say where a copy's elements end up. Form (b) stores, a record, the final slot of each of its vertices, edges, polygons and brushes (delta coded), and the loader clears `numSharpEdges` before it recomputes normals, which counts them again (`:585` `model->numSharpEdges++;`).
8. **Form (c)'s load cost (C-17).** Replaying the welds at load goes through hash tables of fixed size (`CollisionModel_local.h:58-60`, 4,096 vertex buckets): the reviewer's estimate is about 550 vertices a bucket at 10,000 copies and 5,500 at 100,000, so the replay's load time grows faster than the copy count, the cost `WP-CQ6` removes from every load. This weighs for (b) over (c) in Owner decision 2; the file size weighs the other way. Gate SL4-E measures both before the choice.
9. **Order (C-12, and A-26):** this package and `WP-SL2` land after `WP-EC2`.
10. **Counts at full scale (Carbon's table; names and lines checked).** Beside Section 2.9: at 100,000 copies of a 30-brush chunk the statistic `usedMemory` overflows (already listed), the chop list cap leaves floors unchopped (already listed), and the weld hash chains are long in the compiler. None of these is new with sharing: an all-unique map of that size meets them today. They are in `00-PROPOSAL.md` section 11.7.

## 3. CVars and commands (all proposed)

| Name | Flags | Default | Meaning |
|---|---|---|---|
| `cm_shareWrite` | `CVAR_TOOL \| CVAR_BOOL` | `1` | write the `CMSH` section; 0 = write the all-unique model whole |
| `cm_shareVerify` | `CVAR_TOOL \| CVAR_BOOL` | `1` in the compiler | decode the written section and compare with `M_U` (2.3); a difference fails the compile |
| `cm_shareStats` | `CMD_FL_TOOL` | command | per chunk and per record: prediction hits by kind, literal bytes, tree bytes |

## 4. Verification gates and rollback

All gates use the maps of `WP-SL0` S0-4 (town, rotated town, seam rows) and two real maps from the census.

- **Gate SL4-A (round trip, both platforms):** compile with `cm_shareVerify 1`: 0 differences. `cmDumpText`
  (`WP-CQ6`) of the loaded world model on Windows (MSVC Release) and Linux (GCC Release): identical bytes.
- **Gate SL4-B (equal to unique):** compile each map with `dmap_shareExpand 2` (`WP-SL2`) and with `1`; load both;
  `cmVerifyBinary` (`WP-CQ6`) on the two world models: 0 differences in every array and in reference order.
  Independently: `mapShareExpand` (`WP-SL2`) text compiled by **today's unchanged rbdmap** must give, after both are
  loaded by the same loader, `clipTraceTest` 0 mismatches (its text `.cm` is re-filtered at load, so arrays are not
  compared).
- **Gate SL4-C (traces):** `clipTraceTest` (`WP-U0`) with a seam generator added: boxes and the player's bounds sliding
  along every copy-world and copy-copy seam of the seam-row map, with gravity, at 0, 1e-4 and 1e-2 units off the
  surface, 16 directions: `trace_t` bit-equal (`fraction`, `endpos`, `c.normal`, `c.dist`, `c.point`, `c.type`,
  `c.modelFeature`, `c.material`) between the two loads of Gate SL4-B.
- **Gate SL4-D (catch census):** the same sweep reports each slide whose fraction is below 1 while the move is along
  the surface (dot of the move with the hit normal above -0.01): counts must be equal in the two loads; the unique
  build's count is today's behaviour and is reported for the user. A nonzero count is a finding of the unique build,
  not of this package.
- **Gate SL4-E (cost):** `.cm` bytes (text, `WP-CQ6` binary unique, shared), load ms cold and warm (`WP-U0`'s load
  timing), `listMap` `cm` KB: equal RAM in both loads; report per-copy bytes split into script, literals, tree.
  Added in review (B-33): `clipTraceTest`'s time and `clipCensus` (`WP-U0`) for the shared load against the all-unique load of the same map.
- **Gate SL4-F (added in review, B-30):** compile on Linux and load on Windows, and the reverse: the loader's digest matches on every gate map; then one byte of a copy's script is changed by hand: the map is refused with the note, with no crash.
- **Rollback:** `cm_shareWrite 0` and recompile: the whole model is written; the loader reads it as `WP-CQ6` does.

## 5. Owner decisions

1. **The RAM price (2.6):** the user's fixed points make the stamped model the recommendation; it costs the
   all-unique map's RAM (37.8 KB a copy for the town building). (a) accept; (b) ask for the chunk-once alternative
   (2.7) for chunks the mapper marks as "far detail" (a new prefab key, cluster D). Recommendation: (a); (b) only if
   `WP-SL0`'s census shows copy counts whose collision RAM matters at 16 GB.
2. **How the collision file stores copies** *(restated after review, B-31, B-41; the first wording offered only ways to store the tree)*. In every form below the game holds the all-unique model, so the fixed points hold; they differ in file size, in load work and in how much build code runs in the game:
   - (a) **no sharing in the collision file**: the all-unique model in `WP-CQ6`'s binary form (this package's `cm_shareWrite 0`). Nothing new to build or to trust. The file does not hold "one record a copy" for collision; its size against the 13.4 MB of text is not measured (`WP-SL0` measures it, raw and through a general file compressor);
   - (b) **the drafted encoding with the tree stored** (Section 2.4): about 2 to 2.5 MB for the 400-copy town (estimate); the decode is the expansion, one winding clip a side and a replay;
   - (c) **the replay encoding** (Section 2.11 item 2): only the chopping outcomes are stored, everything else is rebuilt in build order: the smallest file (the reviewer's estimate: about 1 MB for the town, not measured), the most work at load, and most of the collision build's code running in the game.
   The owner asked for one record a copy in place of repeated collision data, so (a) alone does not deliver the order. **Recommendation:** build in two steps: first (a), so that `WP-SL2`, `WP-SL3` and `WP-SL5` can land on a collision file that is right by construction and `WP-SL0` can measure real sizes; then (b) or (c), chosen by those sizes and by Owner decision 3. The load-time digest of Section 2.11 item 1 belongs to (b) and (c).
3. **Does decoding count as compiling collision in the engine** *(added in review, B-34)*? The owner ruled that collision compiling is taken out of the engine (`WP-EC2`). Forms (b) and (c) of decision 2 run parts of the build's code in the game at every load (brush set-up and winding clips in (b); nearly the whole build in (c)), on a file the compiler has verified, never from the map alone and never writing a file. (a) runs none. Options: (i) a verified decode is loading, not compiling: allowed; (ii) no build code in the game: only form (a). Recommendation: (i), with (b) before (c): it keeps less of the build in the game. The owner's ruling is theirs to read.
4. **Run-time memory:** decision 1 here and `WP-SL5` Owner decision 2 are one message (B-42): sharelocking saves files and compile time, and no memory in the running game under the recommended forms.

## 6. Not verified

- Line numbers are join-91m's; re-verify on the plan's target branch.
- Not read: `FindInternalEdges`/`FindInternalEdgesOnPolygon` bodies (`:1929`-`:2186`), `MergeTreePolygons`, `CreateAxialBSPTree`
  details, `ChoppedAwayByProcBSP`, `LoadProcBSP`, `idClipModel::Save` (Carbon cites `Clip.cpp:541`), the
  `WP-CQ6` loader (not written yet). Whether `FindInternalEdges` on the finished model would reproduce the build's flags
  is not known; the design stores them instead.
- Every byte figure in 2.4 and every load-time figure in 2.5 is an estimate; Gate SL4-E measures them. The 37.8 KB
  a copy is measured for one 27-brush building in one layout; another chunk scales differently.
- That the stock winding code can be called per brush outside `CollisionModelForMapEntity` (it uses the
  `cm_brushFrames` slots, `:4736`) is a refactor this package must do; not designed in detail.
