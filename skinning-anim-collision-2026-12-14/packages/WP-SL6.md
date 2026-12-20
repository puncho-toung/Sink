# `WP-SL6` — Navigation, acoustics, light grid, environment probes, visibility

**Track:** 6 (Sharelocked Prefabs; drafted as cluster F), bakes
**Priority / Order:** with `WP-SL3` (the acoustic mesh and the area bounds depend on its trees and on `WP-SL5`'s
stamp); the AAS part can land as soon as `WP-SL2` does.
**Primary Owners:** `neo/tools/compilers/aas/AASBuild.cpp`, `neo/tools/compilers/aas/Brush.h` (cut sources),
`neo/tools/compilers/dmap/acoustic_mesh.cpp` (no change expected, 2.2), `neo/renderer/RenderWorld_load.cpp` (area
bounds after the stamp), `neo/renderer/RenderWorld_lightgrid.cpp` / `RenderWorld_envprobes.cpp` (no change expected).

Line numbers are join-91m's (`5d1c353f`); re-verify on the plan's target branch.

---

## 1. Purpose

For each bake, say whether it reads the expanded brushes, the chunk once, or nothing new; what must change and where;
what its file size does; what identity it records. The short answer: **every bake reads the expanded brushes or the
world they made, and none of their files shrinks.** Only `.map`, `.proc` and `.cm` shrink (`WP-SL3`, `WP-SL4`).

## 2. Design

### 2.1 Navigation (AAS) and the router

- **Reads:** the expanded brushes. The AAS compiler parses the map itself: `AASBuild.cpp:1103`
  `mapFile->SetFoldTerrain( true, &terrainSettings );`, `:1105` `if( !mapFile->Parse( name ) )`. One more flag,
  `mapFile->SetExpandShare( true )` (`WP-SL2` 2.3), and the copies are primitives of entity 0, which the AAS compiler
  already reads whole (`:951` `brushList = AddBrushesForMapEntity( mapFile->GetEntity( 0 ), 0, brushList );`), each
  through `AddBrushesForMapBrush` (`:817`), whose planes come from the map points in double
  (`:433` `mapSide->GetPlanePoints( points, aas_mapPointsDouble.GetBool() );`, `:434`
  `sourcePlane = worldFrame.PlaneFromPointsDouble( points, mapSide->GetOrigin(), plane, dplane );`): the expanded
  brushes carry the recipe's points (`WP-SL2` 2.3), so the AAS geometry is the all-unique map's.
- **Code change:** the parse flag; and the cut-source identity below. Nothing else: the copies are world brushes for the
  subdivision, merge, reachability and cluster passes.
- **Identity:** each brush records a cut primitive with the editor's numbers and a transform:
  `:488` `const int prim = aasCutSources->AddPrim( cutTerrain ? AASCUTPRIM_TERRAIN : AASCUTPRIM_BRUSH, entityNum, primitiveNum, mapBrush->GetNumSides(),`,
  `:489` `fileBounds, CutCentroid( corners ), aasCutSources->AddXform( parseOrigin, origin, axis ) );`; the record holds
  "the editor's numbers" (`Brush.h:387` `int entity; // the editor's numbers: idMapPrimitive::GetFileEntity, GetFilePrimitive; -1 = none`)
  and bounds and planes "the file's coordinates" (`Brush.h:390`). For a copy's brush (provenance `shareRecord >= 0`):
  `entity` = the record's file number, `brush` = the chunk brush (as `WP-SL2` 2.5 gives them), the bounds, centroid
  and side planes in the **chunk's** coordinates (from the chunk brush, not the expanded one), and the transform
  `AddXform( vec3_origin, t, R )` from the record. The editor's AAS overlay then finds the copy (an `info_shareplace`
  file number) and the brush of its chunk, and draws it at the copy's place with the transform it already applies to
  `origin`/`rotation` entities. **Interface change for cluster D**: the overlay must resolve a record number (see
  `NOTES.md`). The `.aasvis` format holds these records (`AASBuild_vis.cpp:142`, as Carbon cites it; not read): no
  field is added if the editor resolves the record itself.
- **File size:** unchanged against the all-unique map. The AAS areas, reachabilities and clusters are built over the
  whole expanded world and differ per copy (what a copy stands on, what reaches it). Router lists likewise. On the
  8k outdoor terrain map AAS and router lists were about 97 % of baked bytes (`instancing/README.md` section 2):
  **sharelocking does not reduce them.**

### 2.2 Acoustics: the Stage A mesh and the bake

- **Reads:** the world dmap built, as it does for every world brush. Stage A runs inside dmap after `ProcessModels`
  (`dmap.cpp:851` `acousticFailed = !AcousticStageA();`) and takes the world tree (`acoustic_mesh.cpp:2549`
  `mesh.worldTree = dmapGlobals.uEntities[0].tree;`) and each world brush side's visible hull
  (`AcousticMesh_EmitBrush`, the comment at `:642`: "each side's visibleHull, fanned ( 0, k, k + 1 ) as the .proc fans
  it"; `:651` `const idWinding* w = side->visibleHull;`). `WP-SL3` keeps `ClipSidesByTree` for copy sides (its 2.1
  table), so copies enter the acoustic mesh as world triangles, clipped against the world and each other exactly as
  unique brushes would be.
- **Code change:** none, if the provenance skip of `WP-SL3` 2.1 is applied in `PutPrimitivesInAreas` only and not in
  `ClipSidesByTree`. Stage A's check that its entity count equals dmap's (`:2569`
  `if( numEntities != dmapGlobals.numEntities )`) holds because both count the same list, from which `WP-SL2` removed
  the records.
- **Static placements (Carbon's report, checked):** `acousticStaticPlace_t` (`acoustic.h:87`) records `static brushes`
  and `static collision` entities for play, by their own collision model's name (`acoustic.h:89`
  `idStr name; // the .cm model's: model, else name (CollisionModelForMapEntity's)`). A shared copy is part of the
  world model 0 (`WP-SL4`), not an entity with a model of its own, so it must **not** get a static place: Carbon's
  proposal (one place per placement) belongs to its clip-model design, not to the ruled one. Brush planes for `static
  brushes` entities are made per entity (`acoustic_mesh.cpp:986` `build.mesh.brushPlanes.Append( xf.mirrored ? -plane : plane );`);
  whether world brushes also feed `brushPlanes` was not read (Not verified).
- **The bake** (Steam Audio, engine-only, started from the editor by `WP-EC3`) reads Stage A's file: no change.
- **File size:** unchanged against the all-unique map (every copy's triangles are world triangles).
- **Identity:** world triangles carry no per-brush identity in what was read; none added.

### 2.3 Light grid

- **Probe validity inside solid (Carbon's point, checked):** a grid point is valid when `PointInArea` finds an area
  for it or for one of 16 nudged points (`RenderWorld_lightgrid.cpp:388` `const int baseArea = world->PointInArea( baseOrigin );`,
  `:405`, used at `:447` `if( R_FindValidLightGridOrigin( world, baseOrigin, area, ownOrigin ) )`, else `:467`
  `gridPoint->valid = false;`). `PointInArea` walks the `.proc` node tree, which `WP-SL3` writes from the expanded
  world (`output.cpp:1254`): a point inside a copy's solid is in an opaque leaf and is invalid, **as in the all-unique
  compile. No change is needed** (Carbon's fix was for a design whose BSP did not contain the placements).
- **The ray bake's scene** walks every static definition (`RenderWorld_lightgrid_rays.cpp:1482`
  `for( int e = 0; e < world->entityDefs.Num(); e++ )`): under `WP-SL5` (B) the copies are inside the area models and
  are "world" for the back-face rule (`:1509`), as all-unique. Under (A) they would not be.
- **Area bounds (found here):** each area's light grid is laid over `area->globalBounds`
  (`RenderWorld_lightgrid.cpp:4018` `area->lightGrid.SetupLightGrid( area->globalBounds, ...`), derived from the area
  model's absolute bounds (`RenderWorld_load.cpp:2320`-`:2321`, the comment at `:2314`-`:2316`: "the light grid origin
  and the auto-placed probe bake keys come from globalBounds, so it must not move by an ulp"), which `ParseModel` takes
  from the area model's vertices (`:535` `SetAreaChunk( areaNum, chunkOrigin, absBounds );`). The compiled area model
  holds **no** copy surfaces (`WP-SL3` 2.1), so a tall copy standing in an area of low world geometry would get a grid
  that does not reach its top. **Change:** `WP-SL5`'s stamp step grows the area's `absBounds` by every stamped copy's
  bounds before `AddWorldModelEntities` derives `globalBounds` (under (A): by every linked definition's bounds).
  (**Corrected in review, 2.7 item 1:** by the bounds the compiler writes for the area from the copies' visible
  faces, not by the copies' own bounds, which include buried faces and a rotated copy's larger box.) The
  grid then covers what the all-unique grid covers; its exact float bounds differ from an all-unique compile's by
  rounding, so `LightGridMapCRC` (`:113`-`:131`, a CRC of every area's `globalBounds`) differs from the all-unique
  compile's and a light grid baked for one is refused by the other: a bake belongs to the compile it was made on, as
  today.
- **File size:** unchanged (per-area grids over the same bounds).

### 2.4 Environment probes

- Auto-placed probes take their area from `PointInArea` (`RenderWorld_envprobes.cpp:2761`
  `int areaNum = tr.primaryWorld->PointInArea( def->parms.origin );`) and their placement from area bounds (Carbon;
  not read): with the bounds change of 2.3 and the expanded node tree, as all-unique. Captures render the scene,
  copies included under (A) or (B). **No change**; file size unchanged.

### 2.5 Visibility

- Areas, portals and the node tree are those of the expanded world (`WP-SL3` 2.1): the PVS built from the `.proc`'s
  areas and `interAreaPortals` (Carbon cites `Pvs.cpp:1546`; not read) is the all-unique map's. A visportal brush in a
  chunk makes a portal in each copy. **No change.**

### 2.6 Summary

| Bake | Reads | Code change | File vs all-unique | Identity recorded |
|---|---|---|---|---|
| AAS, router | expanded brushes | parse flag; cut-source record of a copy brush | same size | (record file number, chunk brush) + record transform |
| acoustic Stage A | world visible hulls (copies included) | none | same size | none |
| acoustic bake | Stage A file | none | same size | none |
| light grid | node tree, area bounds, scene | area bounds grow by stamped copies (`WP-SL5`) | same size | none |
| environment probes | node tree, area bounds, scene | none beyond 2.3 | same size | none |
| PVS / visibility | areas, portals | none | same size | none |

### 2.7 Corrections and additions from review r2 (Carbon, `review/r2/carbon/report.md`; each cited line checked by the director)

1. **The light grid's bounds (C-22, MAJOR as drafted).** 2.3 grew an area's bounds by each stamped copy's bounds. A rotated copy's box is larger than the copy, and a copy sunk into the ground brings its buried faces, which an all-unique compile clips away: the area's bounds, and with them the grid's origin and every sample point (`RenderWorld_lightgrid.cpp:444`), would shift by the buried depth (16 units for a copy sunk 16), far outside Gate SL6-C's 0.01. **Rule:** the compiler, which has each copy's visible hulls after `ClipSidesByTree` (`WP-SL3` 2.2), writes for each area the bounds of what an all-unique compile would draw there, copies' visible faces included, into the `sharePlaces` block; the renderer takes the area's bounds from that, not from the chunk model. Gate SL6-C states its tolerance from a measurement on the gate maps, and compares against the reference compile's bounds.
2. **Navigation's record of a copy's brush (C-16).** The record wants bounds, centre and planes in the chunk's coordinates, but the brush the compiler has at that point is the expanded one. The compiler builds one brush for each chunk brush, once, in the chunk's coordinates, and takes those values from it.
3. **Which file differs (C-21).** Cut sources are in `.aasvis`, not in the `.aas` files. Gate SL6-A: the `.aas` files of the shared and the reference compile are **byte-identical**; `.aasvis` differs in its cut source records only.
4. **`runReach` (Carbon's question 5).** Its parse (`AASBuild.cpp:1419`) sets neither the terrain fold nor the expansion; it reads areas, not brushes, so nothing is wrong today; it gets the same flags as `:1103` so that it cannot drift.

## 3. CVars and commands

None new. `dmap_shareExpand 2` (`WP-SL2`) gives the reference for every gate.

## 4. Verification gates and rollback

- **Gate SL6-A (AAS):** for the town, rotated town, seam rows and two census maps: AAS files of the shared and the
  reference compile byte-identical except the cut-source records of copy brushes; the editor overlay (cluster D)
  selects the right copy for 20 picked faces per map (manual, logged).
- **Gate SL6-B (acoustic mesh):** Stage A output of shared and reference compiles: identical world triangles (same
  count, same vertices; the order follows primitive order, which is equal).
- **Gate SL6-C (light grid and probes):** after `bakeLightGrids` on both compiles in the game (engine-only; started as
  `WP-EC3` provides): per area, grid bounds within 0.01 units; valid point count equal; the mean irradiance difference
  per area reported (rounding of bounds moves grid points slightly; no threshold claimed).
- **Gate SL6-D (visibility):** `.proc` `interAreaPortals` and `nodes` identical (shared with `WP-SL3` Gate SL3-A).
- **Rollback:** each change is behind the share classes; `dmap_shareExpand 2` compiles the all-unique form.

## 5. Owner decisions

1. **What the AAS overlay shows for a copy** (cluster D's view): (a) the copy's brush at the copy's place, named
   "copy n of prefab p, brush k"; (b) the chunk's brush in the prefab. Recommendation: (a). This package records what
   either needs.

## 6. Not verified

- Line numbers are join-91m's; re-verify on the plan's target branch.
- Not read: `AASBuild_vis.cpp`, the `.aasvis` format, the router, `Pvs.cpp`, the environment-probe auto-placement,
  whether world brushes feed the acoustic `brushPlanes` list, `AcousticMesh_EmitEntity`'s handling of world brushes
  beyond `AcousticMesh_EmitBrush`.
- That the AAS files are byte-identical apart from cut sources assumes the AAS compiler's output depends only on the
  brush list; not checked against its sorting and hashing.
