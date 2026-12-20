# `WP-CQ6` — Compiled Binary Collision File Format (`CMBF` v2 `.cm` / `CMBM` v2 `.bcmodel`)

**Track:** 2 (Collision File Pipeline — Direct Compiled Binary `.cm` / `.bcmodel` Serialization)  
**Priority / Order:** **7th** (After `WP-CQ3`, and **BEFORE `WP-CQ4`** — or independently any time after `WP-U0` baseline — so dead runtime scratch fields and host-ABI `polygonMemory`/`brushMemory` coupling are removed from disk *before* `WP-CQ4` alters `cm_vertex_t` / `cm_edge_t` / `cm_polygon_t` / `cm_brush_t` in memory, avoiding a double binary-format migration)  
**Primary Owners:** `neo/cm/CollisionModel_local.h`, `neo/cm/CollisionModel_files.cpp`, `neo/cm/CollisionModel_load.cpp`, `neo/tools/compilers/dmap/dmap.cpp`, `neo/d3xp/gamesys/MapGraphDirector.cpp`, `neo/framework/Prefetch.cpp`, `neo/tools/compilers/dmap/acoustic_mesh.cpp`

---

## 1. Purpose & Problem Statement

Today, map compilation and entity collision export emit giant plain-text ASCII `.cm` files instead of direct compiled binaries:
- `dmap` ([dmap.cpp:761-766, 880](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/tools/compilers/dmap/dmap.cpp#L761-L766)) deletes `generated/<map>.bcm` and `<map>.cm`, calls `CM_CompileMap` ([CollisionModel_load.cpp:5117](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/cm/CollisionModel_load.cpp#L5117)) -> `BuildModels( mapFile, true )` -> `WriteCollisionModelsToFile` ([CollisionModel_files.cpp:260](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/cm/CollisionModel_files.cpp#L260)), which formats every vertex, edge, node, polygon, and brush via `WriteFloatString` (likewise `WriteCollisionModelForMapEntity` at [:307](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/cm/CollisionModel_files.cpp#L307)).
- On first map load, `idCollisionModelManagerLocal::LoadCollisionModelFile` ([CollisionModel_files.cpp:648-849](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/cm/CollisionModel_files.cpp#L648-L849)) misses `generated/<map>.bcm`, parses the ASCII `.cm` with `idLexer`, re-filters every polygon and brush into the BSP tree, recomputes `CalculateEdgeNormals`, and transcodes a second copy into `generated/<map>.bcm`.

`WP-CQ6` changes `dmap` / `rbdmap` / entity collision writes to emit **compiled binary `CMBF` v2 directly to `<map>.cm` / `<model>.cm`** (eliminating ASCII bloat, eliminating first-load lexing & re-filtering, and eliminating the duplicate `generated/<map>.bcm` file), while keeping transparent legacy ASCII `.cm` reading + upgrading standalone `generated/collision/<model>.bcmodel` to the clean **`CMBM` v2** record format.

---

## 2. Six Pre-Existing Binary Codec Defects Fixed Simultaneously

Source audit of the legacy `BCM_VERSION = 100` codec ([CollisionModel_load.cpp:4038-4455](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/cm/CollisionModel_load.cpp#L4038-L4455)) identified six bugs corrected by `CMBF` / `CMBM` v2:

1. **Broken `BCM_MAGIC` Bitshift (`CollisionModel_load.cpp:4039`):**
   - Legacy `( 'B' << 24 ) | ( 'C' << 16 ) | ( 'M' << 16 ) | BCM_VERSION` collides `'C'` and `'M'` at bit 16. Replaced cleanly with explicit 4-byte signatures `"CMBF"` (`CMBF_MAGIC`) and `"CMBM"` (`CMBM_MAGIC`).
2. **Host-ABI `polygonMemory` / `brushMemory` Coupling + 4-Byte Misaligned Pointer UB ([CollisionModel_load.cpp:756-764, 4109-4117, 4240](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/cm/CollisionModel_load.cpp#L756-L764)):**
   - Legacy `.bcm` stored raw host `sizeof(cm_polygon_t)` / `sizeof(cm_brush_t)` totals and patched `+= (sizeof(idMaterial*) - sizeof(int)) * numPolygons`. Worse, `AllocPolygon` (`:756`) bumped `polygonBlock->next` by `sizeof(cm_polygon_t) + (numEdges - 1) * sizeof(int)`, which for even `numEdges` is `4 mod 8` — leaving the next polygon's `const idMaterial* material` **4-byte misaligned on 64-bit hosts**!
   - **Fix:** Serialize exact platform-neutral element totals **`totalPolyEdges`** and **`totalBrushPlanes`** on disk, align `AllocPolygon` / `FreePolygon` / `AllocBrush` / `FreeBrush` block steps to **`alignof( cm_polygon_t )`** / **`alignof( cm_brush_t )`** via `ALIGN( size, alignof(...) )`, and compute exact aligned host block sizes dynamically at load time.
3. **Dead Runtime Scratch Fields on Disk ([CollisionModel_load.cpp:4347-4360, 4439, 4448](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/cm/CollisionModel_load.cpp#L4347-L4360)):**
   - Legacy `.bcm` wrote and zero-discarded runtime `checkcount`, `side`, `sideSet` per vertex (12 dead B/vert), per edge (12 dead B/edge), per polygon (4 dead B), and per brush (4 dead B).
   - **Fix:** Strip all runtime scratch fields from disk payloads (**-50%** vertex bytes, **-33%** edge bytes), cleanly decoupling on-disk storage from `WP-CQ4`'s in-memory `cm_vertex_t`/`cm_edge_t`/`cm_polygon_t`/`cm_brush_t` refactoring!
4. **Millions of Per-Field Virtual Big-Endian I/O Calls ([File.h:118-147](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/framework/File.h#L118-L147)):**
   - Legacy `.bcm` invoked `ReadBig` / `WriteBig` virtual methods field-by-field with byte swapping on little-endian CPUs.
   - **Fix:** Serialize tightly packed, naturally aligned little-endian binary structs using bulk `Read` / `Write` array transfers (guarded by `idSwap::LittleArray` / `idSwap::Little` on big-endian hosts).
5. **Missing Bounds & Corruption Validation on Load (`:4144-4222`):**
   - Legacy `.bcm` trusted raw indices and counts without validation and over-allocated at `:4222` (`AllocNode(model, model->numNodes + 1)`).
   - **Fix:** Validate every count against remaining file bytes, check `materialIndex` (`-1` allowed for null material else `< numMaterials`), `abs(edgeNum) < numEdges`, `vertexNum[0..1] < numVertices`, polygon/brush ref indices `< numPolygons` / `numBrushes`, exact pre-order `numNodes` tree balance, and cleanly roll back `models[firstModel..numModels)` on any malformed payload.
6. **Stale Timestamp Check on Standalone `.cm` (`CollisionModel_files.cpp:678`):**
   - `:678` queried `fileSystem->GetTimestamp( fileName )` *before* `:746` called `fileName.SetFileExtension( CM_FILE_EXT )`, so editing an ASCII `.cm` could fail timestamp invalidation of `generated/<name>.bcm`.
   - **Fix:** Resolve the `.cm` path timestamp explicitly when caching legacy ASCII `.cm` inputs.

---

## 3. Compiled Binary File Layout (`CMBF` v2 + `CMBM` v2)

### 3.1 Primary Direct Write Path (`<map>.cm` & `<model>.cm`)
- Keep extension **`.cm`** for compiled map collision files so all map packages, game/tool lookups, and `WriteCollisionModelsToFile` / `WriteCollisionModelForMapEntity` callers transparently produce & consume compiled binaries through `idFile_WriteBuffer` (`TC1` checked close).
- Both in-engine `dmap` and standalone **`rbdmap`** compile identically through `neo/cm/` (zero renderer/game coupling in `CMBF`/`CMBM` codecs — material lookup cleanly stays `declManager->FindMaterial(...)` matching existing `CollisionModel_load.cpp`).
- When writing compiled binary `.cm`, **no duplicate `generated/<map>.bcm` copy is generated**.

### 3.2 `cmbfContainerHeader_t` (`32` Bytes Little-Endian, `static_assert( sizeof( cmbfContainerHeader_t ) == 32 )`)
| Byte Offset | Size | Field | Value / Semantics |
|---|---|---|---|
| `0..3` | 4 B | `char magic[4]` | `'C','M','B','F'` (4-byte sniff cleanly distinct from ASCII `"CM \"1.00\""`) |
| `4..7` | 4 B | `uint32 version` | `2` (`CMBF_VERSION`) |
| `8..11` | 4 B | `uint32 flags` | `bit 0 = CMBF_FLAG_FROM_ASCII_CACHE (1)`, `bit 1 = CMBF_FLAG_HAS_SECTIONS (2)` |
| `12..15` | 4 B | `uint32 mapFileCRC` | **Fixed byte offset `12`** so `MapGraphDirector.cpp` reads CRC in `O(1)` without lexer |
| `16..23` | 8 B | `int64 sourceTimeStamp` | `0` for direct compiled binary `.cm`; ASCII `.cm` timestamp when written as `generated/<name>.bcm` cache |
| `24..27` | 4 B | `uint32 numModels` | `0..CM_MODEL_MAX_NORMAL` |
| `28..31` | 4 B | `uint32 numSections` | `0` in base `WP-CQ6`; when `flags & CMBF_FLAG_HAS_SECTIONS`, trailing directory `{ uint32 fourCC; uint64 offset; uint64 byteSize; }` (`CMBF_SEC_MESHLET_BVH` reserved for `WP-CQ5`) |

### 3.3 `cmbmModelHeader_t` (`112` Bytes Little-Endian, `static_assert( sizeof( cmbmModelHeader_t ) == 112 )`)
Used sequentially `numModels` times inside `CMBF` containers **AND** standalone inside `generated/collision/<model>.bcmodel`:

| Byte Offset | Size | Field | Notes |
|---|---|---|---|
| `0..3` | 4 B | `char magic[4]` | `'C','M','B','M'` (`CMBM_MAGIC`) |
| `4..7` | 4 B | `uint32 version` | `2` (`CMBM_VERSION`) |
| `8..15` | 8 B | `int64 sourceTimeStamp` | Render-model timestamp inside standalone `.bcmodel`; `0` inside `CMBF` |
| `16..39` | 24 B | `float bounds[6]` | Min XYZ, Max XYZ |
| `40..43` | 4 B | `int32 contents` | Initial aggregate contents mask |
| `44..47` | 4 B | `uint32 flags` | `bit 0 = isConvex` |
| `48..87` | 40 B | 10 × `uint32` counts | `numVertices`, `numEdges`, `numPolygons`, `totalPolyEdges`, `numBrushes`, `totalBrushPlanes`, `numNodes`, `numPolygonRefs`, `numBrushRefs`, `numMaterials` |
| `88..103` | 16 B | 4 × `uint32` stats | `numInternalEdges`, `numSharpEdges`, `numRemovedPolys`, `numMergedPolys` |
| `104..107` | 4 B | `uint32 nameLen` | UTF-8 model name byte count (followed immediately by `nameLen` bytes) |
| `108..111` | 4 B | `uint32 reserved` | Must be `0` |

### 3.4 Bulk Immutable Payload Arrays (In Exact Read/Write Order)
1. **Material String Table:** `uint32 totalStringBytes` + `uint32 offsets[numMaterials + 1]` + contiguous UTF-8 blob (2 bulk reads instead of per-material `ReadString` seeks).
2. **`cmDiskVertex_t[numVertices]` (`12 B` each):** `float p[3]` (vs `24 B` in legacy `.bcm` — `-50%`).
3. **`cmDiskEdge_t[numEdges]` (`24 B` each):** `int32 vertexNum[2]; float normal[3]; uint16 internal; uint16 numUsers;` (vs `36 B` in legacy `.bcm` — `-33%`; preserves exact IEEE-754 `edge->normal`, skipping `CalculateEdgeNormals` on load).
4. **`cmDiskPolygon_t[numPolygons]` (`52 B` each) + `int32 polyEdges[totalPolyEdges]`:**
   - Fields: `int32 materialIndex; int32 contents; uint16 numEdges; uint16 pad; float bounds[6]; float plane[4];`
   - Written in exact **`OQ-B4` `BuildUniqueLists` / `NumberPolygons`** order so file index `i` stays identical to `polygonsById[i]`.
   - On load: `p->contents = ( p->material != NULL ) ? p->material->GetContentFlags() : diskPoly.contents` (preserving live `.mtr` overrides identically to ASCII `.cm` parsing at [CollisionModel_files.cpp:495](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/cm/CollisionModel_files.cpp#L495)), then refresh `model->contents = CM_GetNodeContents( model->node )` if any polygon material content flags changed since compile.
5. **`cmDiskBrush_t[numBrushes]` (`40 B` each) + `float brushPlanes[totalBrushPlanes * 4]`:**
   - Fields: `int32 materialIndex; int32 contents; int32 primitiveNum; uint32 numPlanes; float bounds[6];`
   - Loads `diskBrush.contents` directly (matching [CollisionModel_load.cpp:3606](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/cm/CollisionModel_load.cpp#L3606)).
6. **`cmDiskNode_t[numNodes]` (`24 B` each) + `int32 nodePolyRefs[numPolygonRefs]` + `int32 nodeBrushRefs[numBrushRefs]`:**
   - Fields (flat pre-order): `int32 planeType; float planeDist; uint32 firstPolyRef; uint32 numPolyRefs; uint32 firstBrushRef; uint32 numBrushRefs;`
   - **Iterative tree reconstruction** (explicit explicit node stack, zero deep-recursion stack overflow risk) restoring exact **`P2b.7.0`** head-to-tail `node->polygons` and `node->brushes` linked-list order for exact contact and signed edge feature parity!

---

## 4. Load Resolution Order & Downstream Consumer Updates

1. **`idCollisionModelManagerLocal::LoadCollisionModelFile` ([CollisionModel_files.cpp:648-849](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/cm/CollisionModel_files.cpp#L648-L849)):**
   - **Step 1 — Try `<name>.cm` first (`fileSystem->OpenFileReadMemory`):** Sniff first 4 bytes:
     - **If `"CMBF"`:** Validate `version == 2`, `( mapFileCRC == 0 || header.mapFileCRC == mapFileCRC )`, `header.numModels <= CM_MODEL_MAX_NORMAL - numModels`, and bulk-load directly! **Do NOT read or write `generated/<name>.bcm`.**
     - **If ASCII (`"CM"`):** Query `cmTimeStamp = fileSystem->GetTimestamp( cmFileName )`; check `generated/<name>.bcm` (`CMBF` v2 with `version == 2`, `CMBF_FLAG_FROM_ASCII_CACHE`, CRC match, and `cmTimeStamp` match when `!fileSystem->InProductionMode()`). On miss/stale, parse ASCII `.cm` via `idLexer` and cache as `CMBF` v2 in `generated/<name>.bcm`.
   - **Step 2 — Stripped Production Fallback:** If `<name>.cm` does not exist (e.g., stripped `.resources` builds), load `generated/<name>.bcm` (`CMBF` v2).
   - Reject legacy `BCM_VERSION = 100` files cleanly so `.bcm` caches upgrade automatically to `CMBF` v2 / `CMBM` v2.

2. **`idCollisionModelManagerLocal::LoadModel` ([CollisionModel_load.cpp:5325-5421](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/cm/CollisionModel_load.cpp#L5325-L5421)):**
   - Before trusting `generated/collision/<model>.bcmodel`, check `<model>.cm` first (or compare timestamps): if `<model>.cm` exists and starts with `"CMBF"`, load directly via `LoadCollisionModelFile` without writing a redundant `.bcmodel` (resolves the stale `.bcmodel` vs `.cm` drift noted in [acoustic_mesh.cpp:1591-1593](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/tools/compilers/dmap/acoustic_mesh.cpp#L1591-L1593)).
   - Standalone render models (`.lwo`, `.ase`, `.glb`, `.gltf`, `.obj`, etc.) without a companion `.cm` continue caching to `generated/collision/<model>.bcmodel` via the upgraded **`CMBM` v2** codec.

3. **`idMapGraphDirector` CRC Extraction ([MapGraphDirector.cpp:1252-1282](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/d3xp/gamesys/MapGraphDirector.cpp#L1252-L1282)):**
   - Sniff the first 32 bytes read from `<map>.cm`: if `length >= 32 && memcmp( header, "CMBF", 4 ) == 0`, read `version` (`LittleLong` @ `4`) and extract little-endian `uint32 mapFileCRC` directly at byte offset **`12`** in `O(1)` (`!= 2` falls back / invalidates cleanly); otherwise retain existing 3-token `idLexer` parsing for legacy ASCII `.cm` and `.aas*` files.

4. **`dmap.cpp` ([dmap.cpp:761-766, 874-886](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/tools/compilers/dmap/dmap.cpp#L761-L766)) & `rbdmap`:**
   - Keep clearing stale `generated/<map>.bcm` and `<map>.cm` prior to compile; update pacifier label cleanly when `cm_writeBinary.GetBool()` (`"Generating binary .cm collision map"`).

5. **`Prefetch.cpp` ([Prefetch.cpp:321-322](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/framework/Prefetch.cpp#L321-L322)) & `acoustic_mesh.cpp` ([acoustic_mesh.cpp:1590-1593, 1775-1784](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/tools/compilers/dmap/acoustic_mesh.cpp#L1590-L1593)):**
   - Order `Prefetch_Add( "maps/%s.cm" )` ahead of `Prefetch_Add( "generated/maps/%s.bcm" )` so OS page prefetch prioritizes direct binary `.cm`.
   - Update `acoustic_mesh.cpp:1591-1593` commentary noting binary `.cm` avoids `.bcm`/`.bcmodel` drift (`ReadFile( cmName, NULL, NULL ) >= 0` already works cleanly).
   - Confirmed `tools/compilers/aas/` and `neo/aas/` have zero `.cm` file dependencies.

---

## 5. CVars & Diagnostic Commands (Verified Conflict-Free)

| Name | Flags | Default | Description |
|---|---|---|---|
| `cm_writeBinary` | `CVAR_SYSTEM \| CVAR_TOOL \| CVAR_BOOL` | **`1`** | `1` = `WriteCollisionModelsToFile` & `WriteCollisionModelForMapEntity` write compiled binary `CMBF` v2 directly to `.cm`; `0` = legacy ASCII plain-text `.cm` escape hatch. |
| `cm_binaryVerify` | `CVAR_SYSTEM \| CVAR_TOOL \| CVAR_BOOL` | **`0`** | Immediately round-trip reads every newly written binary `.cm` into temporary models and asserts structural, geometry, `OQ-B4` polygon-ID, and `P2b.7.0` ref-order equality. |
| `cmVerifyBinary` | `CMD_FL_SYSTEM \| CMD_FL_TOOL` | command | Compares ASCII `.cm` vs compiled binary `.cm` (or in-memory build vs binary round-trip): reports max float delta, exact `OQ-B4`/`P2b.7.0` order match, and `MapGraphDirector` CRC extraction parity. |
| `cmDumpText` | `CMD_FL_SYSTEM \| CMD_FL_TOOL` | command | Exports any compiled binary `CMBF` v2 `.cm` file back to human-readable ASCII `.cm` text (`<map>.cm.txt`) for inspection/debugging. |

---

## 6. Verification Gates & Rollback

- **Gate CQ6-A (Round-Trip, Alignment & Exact-Match Parity):** Compile representative maps through BOTH in-engine `dmap` and standalone `rbdmap` with `cm_writeBinary 1`, `cm_binaryVerify 1`: assert `0` diffs, identical `OQ-B4` polygon IDs and `P2b.7.0` ref orders, `clipTraceTest` `0` mismatches, and zero ASan/UBSan misalignment faults in `AllocPolygon`/`AllocBrush`.
- **Gate CQ6-B (Legacy, Production Fallback, CRC & Fuzz Resilience):** Verify (1) legacy ASCII `.cm` loads cleanly and caches as `generated/<map>.bcm` `CMBF` v2, (2) missing `.cm` falls back cleanly to `.bcm`, (3) `MapGraphDirector` computes identical checksums on binary `.cm` vs ASCII `.cm`, and (4) truncated / corrupt / out-of-range-index `CMBF` buffers reject and roll back cleanly with zero crashes, OOB reads, or leaks.
- **Gate CQ6-C (`WP-U0` Timing & Size Measurement):** Record `dmap_phaseTimes` (`DP_CM_WRITE`) + cold/warm `LoadCollisionModelFile` ms + `.cm` disk size vs ASCII baseline (`0` bytes generated in `generated/<map>.bcm`).
- **Rollback:** Set `cm_writeBinary 0` and re-compile with `dmap` (transparent ASCII `.cm` writer/reader remains intact).

---

## 7. Not Verified

- Live `DP_CM_WRITE` ms, first-load / warm-load ms, `.cm` file-size compression ratios, and standalone `rbdmap` compilation/runtime parity (pending implementation and Gates CQ6-A..C).
- Note: `WP-CQ6` was authored directly from verified engine sources (`CollisionModel_files.cpp`, `CollisionModel_load.cpp`, `CollisionModel_local.h`, `dmap.cpp`, `MapGraphDirector.cpp`, `Prefetch.cpp`, `acoustic_mesh.cpp`) in this follow-up revision and has **not yet undergone rotated Neon/Carbon/Fable Stage 2 adversarial review**.

---

## 8. Revision 3 amendments (2026-12-14, from the review of Tracks 6 and 7; the text above is unchanged)

These three points change what Sections 3, 4, 5 and 6 above say. They come from `WP-EC2` (the engine stops building collision) and its review (`review/r2/opusA/report-part1.md` A-5, A-17; `report-part2.md` A-24; `review/r2/opusB/report-part2.md` B-37). Line numbers here are `join-91m`'s.

1. **Keep reading the old binary form (overrides Section 4.1's "Reject legacy `BCM_VERSION = 100` files cleanly so `.bcm` caches upgrade automatically").** The stock maps' only collision is a version 100 `.bcm` inside their `.resources` archives (`generated/maps/game/admin.bcm` in `base/maps/admin.resources`; `CollisionModel_load.cpp:4057` `static const byte BCM_VERSION = 100;`), and no archive holds a text `.cm`. The "automatic upgrade" is the silent rebuild at load, which `WP-EC2` removes. So this package **stops writing** version 100 and **keeps reading** a version 100 `.bcm` whose CRC matches the map, through the old reader kept for that purpose only. Gate CQ6-B gains: every stock map loads its archive collision with this package in place and `WP-EC2` in place.
2. **Who compiles (overrides Section 3.1's "Both in-engine `dmap` and standalone `rbdmap` compile identically" and Gate CQ6-A's "through BOTH").** After `WP-EC2` only `rbdmap` builds collision. Gate CQ6-A compiles with `rbdmap` and loads the result in the game. `cmVerifyBinary`'s comparison against an in-memory build runs in `rbdmap`, the only program that still holds the builder; in the game it compares files only.
3. **Order.** This package lands before `WP-EC2` and before `WP-SL4` (`00-PROPOSAL.md` section 11.4).

