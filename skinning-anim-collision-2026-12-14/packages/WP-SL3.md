# `WP-SL3` — The compile (dmap): sealing, areas and portals on expanded brushes; a chunk's drawn geometry compiled once

**Track:** 6 (Sharelocked Prefabs; drafted as cluster F), compiler
**Priority / Order:** after `WP-SL2`; with `WP-SL6` (which shares its trees); before `WP-SL5` (which reads what this
package writes). Its collision step is `WP-SL4`.
**Primary Owners:** `neo/tools/compilers/dmap/map.cpp`, `dmap.cpp`, `usurface.cpp`, `output.cpp`, `dmap.h`,
`leakfile.cpp` (messages only), `neo/renderer/RenderWorld_load.cpp` (the `.proc` / `.bproc` section reader, shared
with `WP-SL5`).

Line numbers are join-91m's (`5d1c353f`); re-verify on the plan's target branch.

---

## 1. Purpose

The ruled behaviour (`review/design2/RULINGS.md` 4.1, 4.2): sealing (the leak test), areas and visportals are computed on every copy's
brushes in world space as if the mapper had built each copy by hand; a chunk's drawn geometry is compiled once, in its
own coordinates, and each copy is one record in the output. This package says, pass by pass, what takes part, what is
written, and how the result differs from an all-unique compile on screen and in visibility.

## 2. Design

### 2.1 Pass by pass

The world is entity 0 and runs `ProcessModel( entity, true )` (`dmap.cpp:371`). With `WP-SL2`'s expanded view, entity
0's primitive list holds the copies' brushes, each with its provenance (record, chunk brush). dmap's `uBrush_t` gets
one field for it (proposed `shareRecord`, -1 for an ordinary brush; `dmap.h:150`-`:169` has padding after `opaque`
and `substractive`, so the struct does not grow, estimate).

| Pass (line) | Expanded copy brushes | Result vs an all-unique compile |
|---|---|---|
| structural face list (`dmap.cpp:170` `faces = MakeStructuralBspFaceList( e->primitives );`; opaque brushes and areaportal sides only, `facebsp.cpp:928`) | **in** | same |
| face BSP, portals (`:180`, `:186`) | in | same tree, same leaves |
| filter brushes into the tree (`:196`) | in: their leaves become opaque | same |
| flood, leak test, fill outside (`:229` `bool enclosed = FloodEntities( e->tree );`, `:246`, `:240`) | in: a copy seals | same verdict; the `.lin` the same (2.4) |
| clip sides by tree (`:265` `ClipSidesByTree( e );`) | **in**: copy sides get their visible hull | same hulls; needed by the acoustic mesh (`WP-SL6`) and by the area census (2.2) |
| flood areas, portal check (`:271`, `:278`) | in: a visportal brush in a chunk makes a portal in every copy | same areas, same portals |
| put primitives in areas (`:287`; the loop `usurface.cpp:1157`-`:1192`, `:1191` `PutWindingIntoAreas_r( e, side->visibleHull, side, e->tree->headnode );`) | **skipped** for a brush with `shareRecord >= 0` (one test in the loop); the world's own sides are clipped by the copies' opaque leaves as today | the world surfaces are the same; the copies' surfaces are missing from the areas (drawn by `WP-SL5` instead) |
| dress pre-optimise, prelight, optimise, dress post, T-junctions, dress post-T (`:292`-`:331`) | see nothing of copies (they run on area groups) | world surfaces the same, **except** where an all-unique compile would have merged, cut or fixed world triangles together with copy triangles (2.3) |
| output (`dmap.cpp:814`, `output.cpp:1320`-`:1330`) | the areas, portals and the **full** node tree (`output.cpp:1254` `WriteOutputNodes( e->tree->headnode, procFile );`) of the expanded world | nodes the same as all-unique: `PointInArea` answers -1 inside a copy's solid |

**The chunk, once.** Each `func_sharechunk` with at least one record is compiled as a brush entity is today:
`ProcessMapEntity` gives it primitives (the `dmapOnly` exception for this class only: `map.cpp:670` loops
`!uEntity->dmapOnly`), `ProcessModels` runs `ProcessModel( chunk, false )` (no flood, `dmap.cpp:225`): its own BSP of its
own brushes removes faces buried between its brushes (opaque leaves); no light carving (`usurface.cpp:1655`
`if( dmapGlobals.entityNum != 0 )` in `Prelight`), no 512 grid cut and no decals (world only, Carbon cites
`dress.cpp:223`, `:249`, `:277`), smoothing and vertex colour run per entity (Carbon: `dress.cpp:270`-`:273`; not
re-read). The output is one model named after the chunk, in its own coordinates, one area (`output.cpp:1231`-`:1234`
clamps a non-world entity to one area). This is exactly what `town_shared_*` compiled through the `func_static`
route, measured at 0.2 s. An areaportal brush in a chunk is dropped from the chunk model with a warning today
(`map.cpp:199` `if( dmapGlobals.numEntities != 1 )`, `:203` "areaportals only allowed in world"); for a chunk the warning
is suppressed (its portal is made by the copies in the world, above).

### 2.2 Which areas a copy belongs to

After `ClipSidesByTree`, for each record: walk its copy sides' visible hulls down the tree as `PutWindingIntoAreas_r`
does, collecting area numbers without emitting (proposed `CollectWindingAreas_r`). The result per copy: the set of
areas its visible faces fall in. Written per record in the `.proc` (2.6):

- **one area**: the copy is drawn as a shared copy in that area (`WP-SL5`);
- **several areas** (a copy straddling a visportal): by default the copy's faces are emitted as unique world faces
  through the normal `PutPrimitivesInAreas` path (the skip in 2.1 is not applied to it), so it is split by the areas
  exactly as an all-unique compile would; the record is written with a flag "emitted in the world". See Owner
  decision 1 for the alternative;
- **no area** (wholly buried or outside): nothing is drawn; the record is written with no area.

### 2.3 What differs from an all-unique compile, on screen and in visibility

Visibility (areas, portals, PVS from `interAreaPortals`, the node tree, `PointInArea`) is **identical**: every pass
that makes it sees the copies' brushes. On screen, for a shared copy:

1. **Faces of a copy buried in the world or in another copy are drawn** (the chunk compile removes only faces buried
   inside the chunk). A building sunk 16 units into terrain draws its hidden lower faces (overdraw, shadow-caster
   triangles); coplanar faces facing the same way (two copies or a copy and a world brush overlapping on one plane)
   z-fight. Opposite-facing coplanar faces (a copy standing flush on a floor) are back-face culled, no z-fight.
2. **T-junction cracks at flush seams.** The world's T-junction fix (`dmap.cpp:326`) runs over the world's groups only;
   the chunk model's edges get no vertices where world faces end on them, and the world's faces (cut at a copy's
   footprint and on the 512 grid) get none from the copy. Single-pixel sparkles are possible along a seam where a copy
   face and a world face meet edge to edge on screen (for example a wall of a copy continuing a world wall in one
   plane). Corners (a wall on a floor) leave the crack behind the corner.
3. **The 512 cut, light lists.** The chunk model is not cut; a copy's surfaces keep the chunk's extent; their light
   lists are made at load per surface (`WP-SL5`), coarser than the world's for chunks larger than one grid cell. No
   visual difference; cost only.
4. **Smoothing** does not cross a chunk border (hard normal crease where a smoothed curve continues into the world).
5. **Decals (`func_decal`) and vertex-colour volumes** do not reach a shared copy's faces (world-only passes; a chunk
   is compiled once and cannot hold per-copy results). A decal over a copy is drawn on the world under it only.
6. **Inlined static models** (`usurface.cpp:1198` `if( dmapGlobals.entityNum == 0 )`) are world geometry: unchanged;
   a chunk cannot contain a model (it holds no entity).
7. **Terrain** is world geometry: clipped by copies standing on it as any brush clips it.

A copy emitted in the world (2.2, several areas) has none of 1-5. The editor should show items 1, 2 and 5 to the
mapper (a view of buried faces of placed copies, a view of decals over copies): **cluster D**, listed in `NOTES.md`.

### 2.4 Leaks

A leak through a copy is found by the same flood on the same tree (`dmap.cpp:229`), and `LeakFile( e->tree )`
(`:248`) writes the `.lin` path through the leaves as today: the line passes through the gap between brushes, which
may be copy brushes. The `.lin` holds points only, so it needs no change. dmap's printed brush identities for copies
name the record and chunk brush (`WP-SL2` 2.5), so the editor (cluster E's leak display) can select the copy. The
editor showing the line is unchanged.

### 2.5 Compile time

The 400-copy town spent **167,939 ms of its 172 s in `optimize`** (`town_copies_400.log:4871`
`dmap phase optimize 167939`); next were T-junctions 1,568 ms (`:4873`), write 820 ms, cm 1,082 ms; BSP, portals,
filter, clip sides, areas together about 1.3 s (`:4861`-`:4868`). The log also shows "9 groups too large for one working
set optimized in 114 pieces" (`:105`) and 774 world groups of up to 14,424 triangles (`:4897`): coplanar faces of all
400 buildings (roofs, rims, floors) fall into the same optimize groups, and the optimiser's cost grows faster than
linearly with a group's size.

With this design the copies' faces never enter an optimize group. What remains is the world's own faces, now cut by
400 footprints (the floor, in the town). **Estimate:** the optimise phase falls from 168 s to the cost of the
footprint-cut floor alone, which is not known; `WP-SL0` S0-2 measures it with today's compiler (the same map with the
buildings in `textures/common/caulk`, which seals, `invisible.mtr:96` `forceOpaque // will still seal levels`, and
draws no face, `usurface.cpp:405` `if( !si->SurfaceCastsShadow() && !si->IsDrawn() && !si->IsOccluder() )`). The
BSP-side phases keep their cost (they are as unique by ruling); the chunk compile adds about 0.2 s per chunk; the
area census of 2.2 is one more walk of each copy's hulls (estimate: below `putPrimitives`' 165 ms at 400 copies).

### 2.6 The `.proc` and `.bproc` formats

- `.proc` text: a new block (proposed), written **after `nodes`** (the draft said "after the models"; corrected in review, 2.7 item 1):
  `sharePlaces { /* numChunks = */ C /* numPlaces = */ N` then per chunk `"chunkModelName"`, then per record
  `( chunkIndex flags area  ox oy oz  r00 r01 r02 r10 r11 r12 r20 r21 r22 )` with the origin written to 17 significant
  digits (so the record the renderer gets is the record the compiler used). `flags`: emitted-in-world, no-area. An older
  renderer stops on it: `RenderWorld_load.cpp:2126` `src->Error( "idRenderWorldLocal::InitFromMap: bad token \"%s\"", token.c_str() );`.
  That is the wanted refusal (`WP-SL2` 2.8).
- `.bproc` (v6, tagged chunks, `RenderWorld_load.cpp:1846` `BPROC_VERSION_EXTENSIBLE = 6`): a tagged chunk
  `sharePlaces` with its byte length, a flag bit beside `BPROC_FLAG_DECAL_PROJ` (`:1857`). An older reader of a v6 file
  skips unknown tags (`:1963`-`:1971`) and would draw no copies: the `.bproc` is regenerated from the `.proc` whenever its
  map time stamp is older (`:1886`), and a stale v6 cache from a newer engine is the only way to reach that skip.
- The chunk models are ordinary `model` blocks (named by the chunk's `name` key, as `output.cpp` names entity models).

Bytes (from `town/`): the shared route wrote a 243 KB `.proc` at 400 copies against 19.6 MB; a record adds about
170 bytes of text (estimate), so the shared town would be about 243 KB + 68 KB.

### 2.7 Corrections and additions from review r2 (Carbon, `review/r2/carbon/report.md`; each cited line checked by the director)

1. **Where the new block goes in the `.proc` (C-5, MAJOR as drafted).** 2.6 put `sharePlaces` "after the models". The collision build reads the `.proc` from the top until it meets `nodes` and stops on any token it does not know before that (`neo/cm/CollisionModel_load.cpp:170-177`: `if( token == "nodes" )` ... `src->Error( "idCollisionModelManagerLocal::LoadProcBSP: bad token \"%s\"", token.c_str() );`). The block is written **after `nodes`**, beside the emissive panel and decal projection blocks that `output.cpp` already writes there.
2. **A chunk with more than one area of its own (C-3, MAJOR as drafted).** A brush entity that is not the world is not flooded from outside; its tree's open leaves are numbered as areas by `FindAreas_r` (`tools/compilers/dmap/portals.cpp:1067`), and the writer keeps the first only (`output.cpp:1231` `if( e->numAreas > 1 )`, `:1233` `e->numAreas = 1;`). A building with a closed hollow has two; if the hollow is numbered first, the whole outside of the chunk model would be dropped while the world still seals with it. **Rule:** for a chunk the compile does not use the clamp: it writes every face the chunk's own brushes do not bury, whatever area of the chunk it lies in (a closed hollow's faces are drawn nowhere in an all-unique compile either, but dropping them is the world's decision, per copy, not the chunk's). Gate SL3-E.
3. **A prefab with a working visportal inside (C-4, MAJOR as drafted).** The portal separates an inside area from an outside area in every copy (the area flood does not pass a portal side: `portals.cpp:970` `void FloodAreaLeafs( node_t* node )`, `:1018` `const side_t* refusingSide = FindSideForPortal( p, &refusingBrush );`; the Carbon report's own line numbers for this were wrong and are corrected here), so every copy's faces fall in two areas and, by 2.2, **every copy is compiled as unique faces**: such a prefab saves nothing in the drawn geometry file in the first build (its map text and collision are still shared). The way to share it: the chunk is compiled with its own areas kept apart, one sub-model for each side of its own portals, and each copy's record names the world area of each sub-model. That is a second step, not designed here; Owner decision 1 is restated for it.
4. **The area census must count drawn faces only (C-14, MAJOR as drafted).** `PutPrimitivesInAreas` sends every visible hull into the areas, caulk, clip and portal sides included, and filters by material only when it makes triangles (`usurface.cpp:405` `if( !si->SurfaceCastsShadow() && !si->IsDrawn() && !si->IsOccluder() )`). The census of 2.2 applies that filter first, or a caulk side that touches a neighbouring area would count a one-area copy as straddling; and it routes a hull lying on a node's plane as the real pass does (`usurface.cpp:1015-1024`). A chunk with no drawn face at all (caulk and portal brushes only) writes no model: its records are flagged "nothing to draw", and `WP-SL5` neither warns nor looks for a model.
5. **Vertex colour passes are not world-only (C-6).** `dress_color.cpp` runs "for every entity" (its header comment, `:52-60`): a `func_vertexcolor` volume that overlaps the chunk's own coordinates would paint every copy, and the slope rule would read the chunk's unrotated normals. Both are skipped for a chunk; a copy takes no vertex colour from volumes. Listed with decals in 2.3 item 5.
6. **Gates (C-23).** Gate SL3-A compares the `interAreaPortals` and `nodes` blocks only (the new block follows them and differs by design). Gate SL3-D adds 10,000 copies.

## 3. CVars and commands (all proposed)

| Name | Flags | Default | Meaning |
|---|---|---|---|
| `dmap_shareExpand` | (`WP-SL2`) | `1` | `2` compiles every copy as unique world faces: the reference |
| `dmap_shareStraddle` | `CVAR_TOOL \| CVAR_INTEGER` | `0` | a copy in several areas: 0 emitted in the world (2.2), 1 shared and linked to every area (Owner decision 1) |
| `dmap_shareReport` | `CVAR_TOOL \| CVAR_BOOL` | `1` | print per chunk: records, records in 0/1/several areas, the chunk model's surfaces and triangles |

## 4. Verification gates and rollback

The reference of every gate is the same map compiled with `dmap_shareExpand 2` in the same build, and, independently,
the `mapShareExpand` text (`WP-SL2`) compiled by today's unchanged rbdmap.

- **Gate SL3-A (sealing, areas, portals):** on the town, rotated town, seam rows and two census maps, plus a map that
  leaks only through a gap between two copies and one sealed only by copies: same leak verdict; identical `.lin`
  bytes; same `interAreaPortals` block and `nodes` block of the `.proc` (text compare after the models); same
  `portal summary` line (`town_copies_400.log:104`).
- **Gate SL3-B (world surfaces):** the world area models of the two compiles are compared per area: every world
  triangle of the reference that is not from a copy brush is present in the shared compile (vertex positions within
  0.001 units, after the reference's triangles from copy brushes are removed by provenance). Reported, not required
  equal: differences from T-junction vertices that came from copy faces (2.3 item 2).
- **Gate SL3-C (images, honest form):** the game at fixed poses (`WP-SL0`'s pose list), `in_mouse 0`, `g_stopTime`,
  both compiles, screenshots compared with the stdlib PNG diff of the editor screenshot kit (memory: `measure/b1/`
  `pngdiff`): the report lists the pixel count and the bounding boxes of differing regions per pose. Expected and
  accepted differences: buried faces (2.3 item 1) where they are visible through cracks, T-junction sparkles (item 2),
  smoothing creases (item 4), decals (item 5). Any other region is a defect. No threshold is claimed to make the
  images equal.
- **Gate SL3-D (time):** `dmap phase` lines (`dmap_phaseTimes`, `dmap.cpp:45`) of both compiles at 25, 100, 400 and
  1,600 copies.
- **Gate SL3-E (added in review, C-3, C-14):** a chunk with a closed hollow, a chunk whose doorway is open, a chunk of caulk only, and a one-area copy with a caulk side against a neighbouring area: every outside face of each chunk model is present (triangle count against the same brushes compiled as world brushes in an empty box), and the one-area copy is reported as one-area.
- **Rollback:** `dmap_shareExpand 2`: the same map compiles as all-unique with today's output form (no `sharePlaces`).

## 5. Owner decisions

1. **A copy that straddles a visportal (2.2):** (a) emitted as unique world faces (exact split by areas, that copy's
   bytes not saved; recommended); (b) kept shared and linked into every area it touches (smaller file; its faces are
   drawn whole from each area, no split at the portal: when the portal closes, the copy's part behind it is still drawn
   from the near area). Recommendation: (a). *Restated in review (C-4):* this decision also covers a prefab that holds a visportal of its own: under (a) **every** copy of such a prefab is compiled as unique faces, so it shares its map text and collision but not its drawn geometry; (c), a later step, compiles the chunk as one sub-model for each side of its own portals. Recommendation: (a) for the first build, and the compile's report names the prefabs concerned so the owner can see whether (c) is worth building.
2. **Buried faces of copies (2.3 item 1):** (a) accept them (overdraw only; the editor shows them); (b) a later
   per-copy face mask in the `.proc` (the compile knows which chunk faces each copy buries; the renderer would need
   index ranges a copy) . Recommendation: (a) for the first build; measure overdraw in `WP-SL0` S0-6 first.
3. **Whether the reference switch `dmap_shareExpand 2` appears in the editor's Compile dialog** (cluster E): (a) a
   developer option in the dialog; (b) console and command line only. Recommendation: (b).

## 6. Not verified

- Line numbers are join-91m's; re-verify on the plan's target branch.
- Not read: `PutWindingIntoAreas_r` body (`usurface.cpp:1003`), `ClipSideByTree_r` in full, `LeakFile`, `optimize.cpp`,
  `tritjunction.cpp`, `dress*.cpp` (the dress lines are Carbon's, spot-checked by Fable, not by me), `WriteOutputNodes`,
  `ParseNodes` of the renderer.
- Whether the optimiser's 168 s is spent mostly in groups that hold copy faces (they disappear) or in the footprint-cut
  floor (it stays) is not known: `WP-SL0` S0-2 measures it. Every time and byte estimate above is an estimate.
- `uBrush_t` padding: computed from the declaration order, not from a compiler's layout dump.
