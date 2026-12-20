# `WP-SL2` — The engine reads the map text: chunks, placement records, the expanded view "as though unique"

**Track:** 6 (Sharelocked Prefabs; drafted as cluster F), engine side
**Priority / Order:** 2nd of cluster F, after `WP-SL0` has run its compile-side measurements (S0-1 .. S0-3), and **after `WP-EC2`** (review, A-26: see 2.9 item 2). It is the
base of `WP-SL3`, `WP-SL4`, `WP-SL5` and `WP-SL6`; nothing of it changes a map without the two new classes. It can land
before `WP-SL1` (the editor) because its gates use maps written by a script.
**Primary Owners:** `neo/idlib/MapFile.h`, `neo/idlib/MapFile.cpp`, a new `neo/idlib/MapShare.h` / `MapShare.cpp`
(proposed), `base/def/func.def`, `neo/tools/compilers/dmap/map.cpp`, `neo/tools/compilers/dmap/dress.cpp`
(the map-only class list), `neo/tools/compilers/aas/AASBuild.cpp` (the parse flag only; its use is `WP-SL6`).

Line numbers are join-91m's (`5d1c353f`); re-verify on the plan's target branch.

---

## 1. Purpose

Read the two classes of the interface (`review/design2/RULINGS.md` section 5) into the engine's one map parser, so that

- a placed copy is one record (chunk name, origin, rotation) and never a game entity, an entity number, an ordinal
  slot, save state or network state;
- every compiler pass that must see "unique brushes" (sealing, areas, portals, collision, navigation, acoustics) gets
  each copy's brushes in world space from **one** function with **one** float recipe, on Windows and on Linux;
- the geometry CRC changes when a copy moves, so every compiled file of a stale map is refused as today;
- an engine without this package refuses such a map loudly instead of loading it with holes.

## 2. Design

### 2.1 What the parser does today (read)

- Each entity is parsed by `idMapEntity::Parse`; a key `origin` read before the brushes is subtracted from them:
  `MapFile.cpp:1255` `if( !idStr::Icmp( key, "origin" ) )`, `:1259` `sscanf( value, "%lf %lf %lf", &v1, &v2, &v3 );`,
  `:1260` `origin.x = v1;` (the double is narrowed to float), and a Valve 220 brush is
  `:1231` `mapBrush = idMapBrush::ParseValve220( src, origin );`.
- A Valve 220 side is set up by `idMapBrushSide::SetValve220` (`:747`); it keeps the map points, makes the plane from
  them less the origin (`:756` `local[0] = points[0] - sideOrigin;`, `:760` `plane.FromPoints( local[0], local[1], local[2] );`),
  keeps the double points (`:765` `SetPlanePointsDouble( pointsDouble );`) and the texture axes as written
  (`:775` `texValve[axis][comp] = valve[axis][comp];`). The texture vectors are the axes over the scale, the offset as
  written (`:108` `v[0][0] = texValve[0][0] * ( 1.0f / texScale[0] );`, `:111` `v[0][3] = texValve[0][3];`): a Valve 220
  side holds its texture projection in world axes.
- After the entities, every primitive gets the editor's numbers (`:1983`
  `entities[i]->GetPrimitive( j )->SetFileNumbers( i, j );`), then `:1988` `SetGeometryCRC();`, then `removeEntities`,
  `overrideMaterial`, the `func_group` move (`:2049` `if( entities[0]->epairs.GetBool( "moveFuncGroups" ) || valve220Format )`,
  `:2056` `entities[0]->primitives.Append( mapEnt->primitives );`), `:2067` `FixDuplicatedNamesInGroupInstances();`, the
  layer patches (`:2156` `MergePatch( extrasMap, layer );`) and last the terrain fold (`:2174`
  `if( foldTerrain && numTerrainEntities > 0 )`).
- The CRC is an XOR over entities (`:2893` `geometryCRC ^= entities[i]->GetGeometryCRC();`) of XORs over primitives
  (`:1633`), each side contributing its plane floats and material (`:1105` `crc ^= FloatCRC( mapSide->GetPlane()[j] );`,
  `:1107` `crc ^= StringCRC( mapSide->GetMaterial() );`). Keys are not hashed. A map with terrain folds a rule identity
  in once (`:2904`-`:2906`). The file itself notes the XOR weakness: `:1657` "Order-sensitive hash over primitives for
  func_emissive matching (avoids XOR self-cancellation on duplicate geometry)".
- A map-only class: `DeclEntityDef.cpp:197` `return ( def != NULL && def->dict.GetBool( "dmapOnly" ) );`. dmap keeps
  its keys and drops its primitives (`map.cpp:662`, `:670`), and strips them before the collision build
  (`dmap.cpp:864` `dmapGlobals.uEntities[i].mapEntity->RemovePrimitiveData();`); the game removes them before its own
  build (`Game_local.cpp:1278` `else if( mapEnt->GetNumPrimitives() > 0 && idDeclEntityDef::IsMapOnlyClass( classname ) )`)
  and never spawns them (`Game_local.cpp:6510`).

### 2.2 Why the records must leave the entity list (found in the source)

A `dmapOnly` entity is not spawned, but it is still an entry of `idMapFile::entities`, and several things are sized
or numbered by that list:

1. **Multiplayer ordinal slots.** With `net_mapOrdinals` on (`Game_interest.cpp:50`
   `netInterest.ordinals = common->IsMultiplayer() && serverInfo.GetBool( "net_mapOrdinals", "0" );`) the map's entity
   count reserves slots: `Game_local.cpp:6733` `NetInterestBeginMapSpawn( numEntities );` with `numEntities` =
   `mapFile->GetNumEntities()` (`:6728`), and `Game_interest.cpp:104` `const int64 nonWorld = numMapEntities - 1;`,
   `:107` `if( nonWorld < 0 || headroom < 0 || MAX_CLIENTS + nonWorld + headroom > limit )` with `limit` =
   `ENTITYNUM_FIRST_NON_REPLICATED` (`Game_local.h:88` `= ENTITYNUM_MAX_NORMAL - 256;`) and the default headroom 1024
   (`Game_interest.cpp:51`). Each map entity i takes slot `MAX_CLIENTS + i - 1` (`Game_local.cpp:6796`). So 10,000
   records left in the list would reserve 10,000 empty slots, and a map with about 31,000 records plus its real
   entities would be refused in multiplayer. This spends the entity limit the user forbade spending.
2. **`FixDuplicatedNamesInGroupInstances`** compares each `_tb_group` entity's name with every other entity
   (`MapFile.cpp:4803` `const idKeyValue* groupPair = ent->epairs.FindKey( "_tb_group" );`, `:4821`
   `for( int i = 1; i < count; i++ )`): records that carry the editor's `_tb_group` key cost N x M string compares at
   every parse (game and compilers).
3. Per-entity loops that grow with N: the spawn loop (`Game_local.cpp:6762` `for( i = 1 ; i < numEntities ; i++ )`,
   one `InhibitEntitySpawn` and a dict copy each); the acoustic Stage A reference table
   (`acoustic_mesh.cpp:2596`-`:2614`, every key of every entity) and its verdict per entity (`:2623`); the static-skip
   reference scan (`Game_local.cpp:6548`-`:6565`). Each is linear; none is a cap.

**Design:** `idMapFile::Parse` moves every entity of class `func_sharechunk` and `info_shareplace` out of `entities`
into two lists of its own (`shareChunks`, `sharePlaces`, proposed), right after `SetGeometryCRC()` (`:1988`) and
before `removeEntities`. Their editor numbers are already set (`:1983`), so a chunk brush keeps
`(chunk file entity, primitive)`. Every later step (func_group move, name fix, patches, fold, the game's spawn loop,
the ordinal count, every compiler's entity loop) sees neither class. `idMapFile::Write` / `WriteDiff` (`MapFile.h:624`,
`:628`) append the two lists after the entities so the in-engine editors save them back unchanged (proposed; the
writers' bodies were not read). `GetEntitiesCRC` (`MapFile.h:666`) must include them (proposed; body not read).
**Both sentences are overruled by the review: see 2.9 items 3 (c), 9 and 10** (`WriteDiff` never writes the two
classes; `Write` keeps them at their place in the file; `GetEntitiesCRC` stays as it is; the lists are filled before
`SetGeometryCRC`).

Held per chunk (proposed `idMapShareChunk`): name, file number, the parsed `idMapEntity*` (its brushes in its own
coordinates), its geometry CRC. Per record (proposed `idMapSharePlace`, 64 bytes): chunk index, file number,
`double origin[3]` parsed from the key text with `%lf` (not through `:1260`'s float), `double rotation[9]` parsed
from the key text the same way (**corrected in review, C-9:** not through `idDict::GetMatrix`, which reads floats; see
2.9 item 7), a flags word. 10,000 records = 640 KB. Lookup chunk by name: one `idHashIndex`.

The two classes get entityDefs in `base/def/func.def` with `"dmapOnly" "1"` (as `func.def:23` does for `func_terrain`)
and join dmap's list of map-read classes so `DressCheckMapOnlyEntities` does not warn (the list itself was quoted by
Carbon at `dress.cpp:74`; not re-read here, proposed).

### 2.3 The expanded view: one function, one recipe

The compilers (dmap, AAS, the collision build, the acoustic mesh) ask for it; the game never does. A parse flag like
the terrain fold's (`map.cpp:1025` `dmapGlobals.dmapFile->SetFoldTerrain( true, &terrainSettings );`):
`SetExpandShare( true )` (proposed). After the terrain fold, `Parse` appends to `entities[0]` one new `idMapBrush` per
(record, chunk brush), records in file order, brushes in chunk order, so primitive numbers of authored, `func_group`
and terrain brushes never move. Each expanded brush carries a provenance (proposed `shareRecord` = record index,
`shareSource` = chunk primitive index; -1 for every ordinary primitive) and the editor numbers
`SetFileNumbers( record file number, chunk primitive )` (see 2.5).

`MapShare_ExpandBrush( const idMapBrush& src, const idMapSharePlace& rec, idMapBrush& out )` (proposed, in
`idlib/MapShare.cpp`) is the only place a copy's coordinates are made. For each side:

1. points: `src->GetPlanePoints( p, true )` (`MapFile.h:251`, the text's doubles when kept, else `planepts` widened);
   `q_i = ( ( R_0i * p_0 + R_1i * p_1 ) + R_2i * p_2 ) + t_i` in `double`, with `R_j` the j-th of the three rows the
   key holds (the image of the chunk's j-th axis), t the record's doubles, this order of operations and no other.
   (**Corrected in review, C-1:** the draft wrote `R_i0 * p_0 + R_i1 * p_1 + R_i2 * p_2`, which with the rows as the
   engine reads them is the inverse rotation; the engine's own rule is `idlib/math/Matrix.h:524`
   `mat[ 0 ].x * vec.x + mat[ 1 ].x * vec.y + mat[ 2 ].x * vec.z,`.);
2. texture: `a'_i = ( R_0i * a_0 + R_1i * a_1 ) + R_2i * a_2` (the same rule as the points, double, then float); `w' = w - ( a' . t ) / s` in double, then float; the scale `s`
   unchanged. This is exactly texture lock for a rigid move of a Valve 220 projection: with p = R^T( x - t ),
   `a . p / s + w = ( R a ) . x / s + ( w - ( R a ) . t / s )`;
3. `out side->SetValve220( float( q ), q, vec3_origin, material, valve', scale )`, the parser's own set-up (`:747`), so
   an expanded brush is bit for bit what `ParseValve220` makes of a unique brush whose text holds `q` to 17 digits.

The plane, every later double plane (`CM_LocalSourcePlane`, `CollisionModel_load.cpp:3162`; the AAS's
`AASBuild.cpp:433`-`:434` `mapSide->GetPlanePoints( points, aas_mapPointsDouble.GetBool() );`), and dmap's source
points (`map.cpp:381` `s->hasSourcePts = true;`) all come from these points, so every compiler sees the same brush.

**Determinism.** Only +, x and one double-to-float rounding per value, in a fixed order; no `sin`/`cos` (the rotation
comes as nine numbers). This is IEEE-exact on any compiler that neither contracts a x b + c into an FMA nor reorders:
GCC/Clang Release builds already pass `-ffp-contract=off` (`neo/CMakeLists.txt:239`
`set(CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE} -O3 -ffp-contract=off ...`), MSVC builds pass no `/fp:` option
(`:271`-`:279`), so `/fp:precise`, which does not contract (MSVC's default, from documentation, not from this tree).
Debug GCC builds lack the flag (`:236` `set(CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG} -ggdb -D_DEBUG -O0")`); `WP-SK3` makes it global, and `MapShare.cpp` gets it as a per-file option until
then (proposed, as `:674` does for the mixer files). No `-ffast-math` appears in the file (grep). x87 is not a target.

**Rigid check.** At parse: `| R^T R - I |` per element below `1e-4` and `det R > 0`, else the record is an error
(2.6). R is used as parsed, never re-orthonormalised: every reader gets the same R. *Added in review (B-35, B-44, C-9):*
editor and engine hold the nine numbers as the doubles the text gives, use this same test and tolerance
(`WP-SL1` 2.11 items 1 and 15), so they never disagree on whether a record is rigid, and the editor's drawn copy is
built by this same recipe.

**Memory of the expanded view** (estimates from struct sizes read): a side is 192 allocated bytes
(`MapFile.h:211` "the pointer takes the side from 184 to 192 bytes, which Mem_Alloc's 16-byte rounding allocated"),
plus 72 (80 allocated) for kept double points, which a rotated or off-grid copy keeps on most sides; a brush object
with its `idDict` and side list about 200 bytes (estimate). A 30-brush chunk of six-sided brushes: about
30 x (200 + 6 x 272) = 55 KB a copy; **10,000 copies about 550 MB** in the compiler process. dmap's own `uBrush_t`
(`dmap.h:150`-`:168`, 80 + 6 x 80 bytes with `side_t` at 80 bytes) and its windings add about 60 KB a copy
(estimate): about **600 MB more**. The game never holds it. The editor is a separate process (`WP-EC1`), so this does not
count against the editor's 32 GB. No cap is met: lists are `idList` of pointers with `int` counts; 10,000 x 30 =
300,000 brushes.

### 2.4 Rotated texture projection, other projections

Only Valve 220 sides have world-axis texture vectors. A brush-primitive side (`PROJECTION_BP`) takes its axes from
the plane normal (`MapFile.cpp:122` `ComputeAxisBase( plane.Normal(), texX, texY );`), which does not commute with a
rotation. A chunk side that is not Valve 220 is an error (2.6); the editor writes Valve 220.

### 2.5 Identity: what a copy's brush reports

- **Editor numbers** (`MapFile.h:83`-`:95`, used by the AAS cut sources, `AASBuild.cpp:805`
  `int fileEntity = mapPrim->GetFileEntity();`): an expanded brush reports `(record file number, chunk primitive)`.
  The pair is unique, and the editor resolves it: a file entity that is an `info_shareplace` means "this copy, brush k
  of its chunk". **Interface change for cluster D** (`WP-SL1`, the AAS overlay): see `NOTES.md`.
- **dmap's messages** (`map.cpp:215` `b->entitynum = dmapGlobals.numEntities - 1;`, `:216` `b->brushnum = entityPrimitive;`)
  print "entity 0 brush n"; for a copy they print the record's file number, its chunk name and the chunk brush
  (proposed), so a leak or a degenerate brush points at a place the mapper can find.
- **Collision primitive numbers** stay the index in `entities[0]` (2.3), unique, as `WindingOutsideBrushes` needs
  (`CollisionModel_load.cpp:1291` `if( b->primitiveNum == list->primitiveNum )`).

### 2.6 The geometry CRC

`SetGeometryCRC` hashes chunk brushes as every other entity (they are still in `entities` at `:1988`), and then, when
the map has at least one record, XORs in one order-sensitive CRC32 (as `GetEmissivePanelCRC`, `:1661`-`:1692`) over:
a share-recipe version constant (proposed `MAP_SHARE_VERSION`, as `FoldIdentityCrc` at `:2906`), then per record in file
order the chunk name, the origin's three doubles and the nine rotation floats. Moving, rotating, adding or removing
one copy changes the CRC; a map without records keeps its CRC. Every cache keyed by it (`.cm` at
`CollisionModel_files.cpp:703` `if( fileID == CM_FILEID && fileVersion == CM_FILEVERSION && crc == mapFileCRC && numEntries > 0 )`,
AAS at `AASBuild.cpp:1369`, the acoustic and light-grid files) goes stale as for any brush edit. Reordering records in
the file also changes it (a spurious rebuild, never a wrong load).

### 2.7 Error cases (all refused before any pass runs; messages name file numbers)

| Case | Compilers | Game parse |
|---|---|---|
| record names no chunk, two chunks with one name | error | warning, record ignored |
| chunk with a patch or mesh primitive, or a non-Valve 220 side | error | warning |
| non-rigid rotation (mirror, scale, shear, NaN) | error | warning, record ignored |
| chunk with no record | warning, nothing compiled | nothing |
| record or chunk in a layer patch `_extra_ents` | skipped and logged, as a `func_terrain` patch is (`MapFile.cpp:2265`-`:2271`) | same |

A chunk can hold no entity: a map entity cannot nest another; `WP-PK1` blocks prefabs with entities. Whether the
first two rows should be errors or warnings in the compile is listed as Owner decision 1.

### 2.8 A map with these classes in an engine without this package

Both classes are unknown to an older `func.def`: no `dmapOnly`, so dmap compiles a `func_sharechunk` as an ordinary
brush entity (its own model, at the prefab's coordinates) and the game tries to spawn both classes (what the spawn
does with a class that has no entityDef was not read). Copies are missing from every bake: the map may leak, collision has holes. To make
this loud: (a) the editor writes worldspawn key `share_version` "1" (proposed, cluster D) and (b) this package makes the
loader and dmap refuse a map whose `share_version` exceeds what they know. An old engine still ignores (a); the
interim protection is the CRC and the new `.proc` section (`WP-SL3` section 2.6), which an old renderer refuses with
"bad token" (`RenderWorld_load.cpp:2126`).

### 2.9 Corrections and additions from review r2 (reviewer A, `review/r2/opusA/report-part2.md`; each cited line checked by the director)

1. **The in-engine sound editor's map save (A-25, MAJOR as drafted).** It writes a speaker into the `.map` text and checks that the block's number in the file equals the entity's number in the loaded map (`neo/tools/imgui/soundeditor/SoundMap.cpp:572` "the file's block %d is the loaded map's %d: the .map was not written; reload the map"; the same contract in `idGameEdit::MapCommitSpeaker`, `GameEdit.cpp:1860-1884`). With chunks and records out of the entity list but still blocks in the file, every speaker after the first such block, and every append, would be refused. **Rule:** `idMapFile` keeps, for every entity that stays in the list, its block number in the file (proposed), and the splice maps through it; or the splice counts blocks of the two classes as it scans. Gate SL2-F.
2. **Until `WP-EC2` lands, the game would rebuild collision without the copies and keep the result (A-26, MAJOR as drafted).** The game's rebuild at load (`CollisionModel_load.cpp:5094`) builds from the game's own parse, or from the private parse of `CM_FoldedTerrainMap` (`:5037`), neither of which expands copies. The file would be written under the map's own CRC (`:5161`) and accepted at every later load: collision with holes where the copies stand, the same failure the terrain refusal at `:5104-5113` was written to stop. **Rule:** this package lands **after `WP-EC2`**; if it must land earlier, it ships the same kind of refusal for a map that holds records.
3. **Three steps of the parse run after the removal (A-27).** (a) `overrideMaterial` (`MapFile.cpp:2000-2027`) must still reach chunk brushes, or copies keep their own materials where an all-unique map would not: it runs over the chunk list too. (b) `forceEntityNames` names entities by their list index (`:2032-2041`): with records gone from the list the names of later entities differ from a parse that kept them; game and compilers agree with each other, which is what matters, and the package says so. (c) `GetEntitiesCRC` must **not** include the records (the draft proposed it): the world store compares it to decide whether a map's entities changed (`d3xp/gamesys/WorldStore.cpp:936` `header.entitiesCRC == mapEntitiesCRC`), and a moved copy is a geometry change, already covered by the geometry CRC (2.6).
4. **Readers that would lose copies or a name (A-28).** `exportMapToOBJ` walks the entity list (`framework/Common_mapconvert.cpp:448-473`): it expands copies or says that it leaves them out. `localizeMaps` writes maps back (`Common_localize.cpp:199`): the write keeps chunks and records where they stood in the file (item 1's block numbers give the order), not at the end, so the editor's entity numbers do not move. `Game_local.cpp:1460` `mapFile->RemovePrimitiveData();` frees primitives of listed entities only: it also frees the chunks' brushes, which the game never needs. `idAASBuild::EditorEntityName` (`AASBuild.cpp:868-882`) finds no entity for a copy's file number: it answers with the record's chunk name and number.
6. **The rotation's index order (C-1, MAJOR as drafted; `review/r2/carbon/report.md`).** Corrected in place in 2.3: with the formula as first written every rotated copy would have been built turned the other way in the BSP, the collision, the navigation and the acoustics, against what the editor shows and what `WP-SL5` draws. Gate SL2-B gains a copy turned 90 degrees about Z whose chunk point (10, 0, 0) must land at origin + (0, 10, 0), the value reviewer B worked out for editor and engine.
7. **The rotation is held in double everywhere (C-9, MAJOR as drafted).** Reading it through `idDict::GetMatrix` (`idlib/Dict.cpp:544`, `%f`) would drop 29 bits of what the editor wrote. The editor places and ungroups copies in double; at a coordinate of 30,000 half a float step in the rotation moves a point by about 0.001 units (the reviewer's estimate), so a copy and the same copy after Ungroup would not be the same brushes. `idMapSharePlace` holds nine doubles parsed from the key's text, and the geometry CRC (2.6), the `.proc` record (`WP-SL3` 2.6) and the collision section (`WP-SL4`) carry the same doubles. This replaces the float narrowing that the first fold of reviewer B's B-35 had proposed for the editor.
8. **What "equal to a parsed unique brush" can mean (C-2, MAJOR as drafted).** 2.3 item 3 and Gate SL2-B claimed that an expanded brush equals, bit for bit, what `ParseValve220` makes of 17-digit text. For the float plane points that is not so: the lexer returns `( float )` of a double it sums digit by digit (`idlib/Lexer.cpp:1990` `return token.GetFloatValue();`, `idlib/Token.h:151` `return ( float ) GetDoubleValue();`, `idlib/Token.cpp:79-82`), which can round to the neighbouring float where the exact value sits near a midpoint; only the double points come from the exact text value (`Lexer.cpp:1989` `*textValue = TokenTextValue( token );`). **The lexer is not changed**: that would move plane bits, and with them the geometry CRC, of every existing map. So: the recipe defines the copy (float plane points are `( float )` of the recipe's doubles); the in-build reference of every gate (`dmap_shareExpand 2`) runs the same recipe, so the bit-for-bit gates of `WP-SL3` and `WP-SL4` compare like with like; and the independent reference (the expanded text compiled by today's unchanged `rbdmap`) is compared by verdicts and to a stated tolerance (same leak verdict, same areas and portals, trace sweep), not bit for bit. Gate SL2-B: double points bit-equal; float plane points within one float step, with the count of differing values reported.
9. **Writers (C-10, MAJOR as drafted, and A-28).** The in-engine editors save through `idMapFile::WriteDiff` (`MapFile.cpp:2591-2773`), which writes changed entities' keys, without primitives, into `<map>_extra_ents.map`: it must never write the two classes (the draft's "append the two lists" would have put every record and brush-less chunks into the layer patch, to be skipped and logged at every load). `Write` and `WriteJSON` write chunks and records at their place in the file and never write an expanded brush (its provenance marks it). The map conversion commands (`Common_mapconvert.cpp:631`, `:676`, `:718`, `:827`) refuse a map with records or say that they drop them.
10. **Where the lists are filled (C-13).** Right after the file numbers are set (`MapFile.cpp:1983`) and before `SetGeometryCRC()` (`:1988`), which then hashes the chunks' brushes and the records from the lists; `GetEntitiesCRC` is left as it is (item 3 c).

5. **Checked and right (no change):** the multiplayer slot claim of 2.2 (it applies when `net_mapOrdinals` is set; the server default is off, `Game_interest.cpp:50`); the geometry CRC is taken before the fold and before the expansion in game and compilers alike, so it is the same for the same map; compilers have extra world primitives the game has not, as with the terrain fold today, and no game reader was found that relies on compiler primitive numbers; entity counts stay equal between game and compiler.

## 3. CVars and commands (all proposed)

| Name | Flags | Default | Meaning |
|---|---|---|---|
| `dmap_shareExpand` | `CVAR_TOOL \| CVAR_INTEGER` | `1` | 1 = chunks shared (this design); 2 = every copy compiled as unique world brushes, the reference build of every gate; 0 = refuse maps with records |
| `mapShareInfo` | `CMD_FL_TOOL` | command | parse a map, print chunks, records, the CRC parts, rigid-check results |
| `mapShareExpand <map> <out>` | `CMD_FL_TOOL` | command | write the expanded map as plain Valve 220 text with 17-digit points and no share classes (the reference map for today's unchanged compiler) |

`mapShareExpand` needs a 17-digit writer: today's `WriteValve220` prints `%f` (`MapFile.cpp:997`
`fp->WriteFloatString( "( %f %f %f ) ( %f %f %f ) ( %f %f %f )",`), which would not round-trip.

## 4. Verification gates and rollback

- **Gate SL2-A (parse, identity):** `mapShareInfo` on the town maps rewritten by a script (`WP-SL0` S0-4) into
  chunk + records: N records, one chunk, rigid-check pass; the game's `listMap` (`SysCmds.cpp`, command `listMap`)
  entity count equals a map without records; `net_mapOrdinals 1` multiplayer start of a 30,000-record map succeeds.
- **Gate SL2-B (recipe equals parse):** for every expanded brush, write it with `mapShareExpand`, parse it back with
  today's `ParseValve220`, compare planes, double points, texture vectors: 0 bit differences. Run on Windows (MSVC
  Release) and Linux (GCC Release); `md5` of a binary dump of all expanded sides equal on both.
- **Gate SL2-C (CRC):** move one record by 1 unit, by 1e-3 units, rotate by 0.01 degrees, duplicate one, delete one:
  CRC changes each time; a map without records: CRC equal to join-91m's.
- **Gate SL2-D (errors):** each row of 2.7 on a scripted map: the stated outcome, no crash, under ASan on Linux.
- **Gate SL2-E (cost):** parse time and peak memory of a 10,000-record map in rbdmap with and without
  `SetExpandShare`: report; game parse within 5 % of the same map without records (measured, not a budget: the
  number is reported and compared).
- **Gate SL2-F (added in review, A-25, A-28):** on a map with chunks and records before, between and after its speakers: the sound editor saves an edited speaker and appends a new one, and the saved file differs from the old one in that speaker's block only; `localizeMaps` on the map leaves every block in its place.
- **Rollback:** `dmap_shareExpand 0`; the two classes' defs removed. Maps without records are byte-for-byte unaffected.

## 5. Owner decisions

1. **A record naming no chunk / a duplicate chunk name in a compile:** (a) compile error (stops the compile, the
   editor shows it); (b) warning, the record is dropped. Recommendation: (a); the editor writes both halves, so this
   is a broken file, and a dropped copy can unseal the map.
2. **`share_version` worldspawn key (2.8):** (a) the editor writes it and the engine refuses newer; (b) no key, rely on
   the CRC and the `.proc` section. Recommendation: (a). It is a map-text change, so cluster D writes it.
3. **Patches (curves) inside a sharelocked prefab:** the user's words say "regular map brushes". (a) refuse in the
   first build (the editor blocks the lock, as for entities); (b) allow, expanded by the same recipe on control points.
   Recommendation: (a) now, (b) as a later package if the census (`WP-SL0` S0-5) finds patch-bearing prefabs.

## 6. Not verified

- Line numbers are join-91m's; re-verify on the plan's target branch (`UnifiedRenderer0.92`).
- Not read: `idMapFile::Write`, `WriteDiff`, `GetEntitiesCRC`, `RemovePrimitiveData`, `FindEntity` bodies;
  `dress.cpp:74` (quoted by Carbon); the spawn path of an unknown class; how the editor formats doubles in `origin`
  and `rotation` (cluster D owns it).
- MSVC's non-contraction under `/fp:precise` is from Microsoft's documentation, not from this tree; Gate SL2-B is
  what proves it.
- All memory figures in 2.3 are estimates from struct sizes; none was measured.
