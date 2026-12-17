# judge: the director's collision fixes read by a second pair of eyes, and a ruling on N-1 to N-7 (2026-12-17, batch 1)

Nothing in any tree was changed, built or started. Read: the diff `phase7\main\director-cm.diff` and every changed function whole in `D:\NecroGame\claudespace\rbdoom-unified\neo` (line numbers below are that tree's), the two phase 6 reports the fixes answer, the logs of the director's runs, two exes (`phase7\bin\main-04.exe`, `build-asan\Release\RBDoom3BFG.exe`) with scripts of my own and `dumpbin`, and six stock archives of the rig. "Confirmed" = read in the source or computed by a script named here. "Not settled" says what would settle it.

---

## Part 1. The director's fixes: faults found, most serious first

### J1. `FindModel`'s index becomes a ring after "contains different model": the next lookup never ends, or reads a freed slot. NEW (fix 7). Confirmed.

- Place: `cm\CollisionModel_load.cpp:6176-6185` (`FindModel`), `:6786-6791` (the roll-back in `LoadModel`), `idlib\containers\HashIndex.h:58` and `:220-236` (`Add`), `:385-392` (`Clear`), `cm\CollisionModel_local.h:764-767` (the rule the roll-back follows).
- What is wrong: the roll-back sets `numModelsHashed = 0` and leaves `modelNameHash` as it is. `FindModel` empties the index only when `numModelsHashed > numModels` (6176), which 0 never is. So the next `FindModel` adds models 0 .. numModels-1 a second time on top of the old entries. `idHashIndex::Add` "assumes the index has not yet been added" (`HashIndex.h:58`): `indexChain[index] = hash[h]; hash[h] = index;`. For an index that is already the head of its chain this makes `indexChain[index] == index`; for a longer chain it closes the chain into a ring. `FindModel`'s lookup loop (6189) has no exit but `-1`, so it runs for ever in every bucket that held a model. The entries of the freed models are still listed too: where the walk reaches one first, it reads `models[i]->name` of a NULL slot.
- When: every time a model's own `.cm` exists and does not hold the asked name. Round 3 added the roll-back for exactly that (`skinning-anim-collision-2026-12-14\impl\R3\O1-opus.md:36-60`): a map compiled from `maps/x.glb` leaves `maps/x.cm`, and another map uses `maps/x.glb#mesh` as a model; or any `.lwo`/`.ase` beside a `.cm` with another name inside. Before fix 7 this path printed a warning and went on.
- Proof: `judge\sim_findmodel.py` is `idHashIndex` and the two functions line for line. 100 models, one roll-back, then every name asked again: 100 of 103 lookups do not answer as the plain walk does; the first, `FindModel( "worldMap" )`, never ends. With the correction below: 0 of 103. The phase 6 report that proposed the index said "cleared in the roll-back" (`phase6\answer-cm-reader.md:38`); the lazy form lost that.
- Why the tests missed it: no run of phase 7 reached the roll-back (`grep "contains different model" phase7\logs\run-*.log`: none), the Debug round included (4 runs, 0 assert lines). In a Debug build the lookup loop hangs before the `assert( walked == found )` is reached, so the assert cannot report it either.
- Corrected lines, `CollisionModel_load.cpp:6176-6181`:
```cpp
	if( numModelsHashed <= 0 || numModelsHashed > numModels )
	{
		// nothing is listed, or models were taken out behind the index: build it again from nothing
		modelNameHash.Clear();
		numModelsHashed = 0;
	}
```
  This makes the rule in `CollisionModel_local.h:765` ("... sets numModelsHashed to 0") true for the roll-back and for whoever takes models out next (the candidate fix of N-2 does). `Clear` on an index that was never allocated does nothing. Nothing else is touched: no file, no save, no handle.
- Check: a `models/j1.cm` that holds `collisionModel "models/other.lwo"`; `spawn func_static model models/j1.lwo`, then spawn anything whose model is already loaded (a second `func_static` of a stock model), then `listCollisionModels`. Before: the second spawn never returns, Release and Debug: a lookup of a name that was listed before the roll-back always lands in a ring. After: the warning, both spawns, the list; the Debug assert stays silent.

### J2. Fix 4 is half done for stock maps: after this build's `.cm` is refused, the stock `.bcm` is taken on the plain value, and the old collision stays. NEW (fix 4, with the stock fallback). Confirmed by reading and by the files; not run.

- Place: `cm\CollisionModel_files.cpp:1419-1435` (step 1: the `.cm` is refused, and for a map the function goes on), `:1468-1493` (step 3 reads `generated/<map>.bcm` with `olderCRC`), `:1292` (the version 100 reader takes `crc == olderCRC`).
- What is wrong: `olderCRC` (the plain `GetGeometryCRC`) is meant for files that cannot carry the stronger value. It is also applied after the map's own `.cm`, which carries the stronger value, was just found out of date. A change that leaves the plain value equal (the only kind fix 4 exists for) then ends at the stock `.bcm`: "…cm is out of date" is printed, `LoadCollisionModelFile` returns true, nothing is rebuilt, nothing is written, and it repeats at every load.
- The case: a stock map under its stock name, compiled or rebuilt once by this build, then a wall made non-solid on all sides or another whole-brush material change. Proof of the parts: `alphalabs4.resources` holds `generated/maps/game/alphalabs4.bcm` with checksum 0xb7606677, and that is the plain value this fork computes for the map (`maps/alphalabs4.cm` and its `.cmb` in the rig carry the same number): `judge\bcm_crc.py`. The director's stale test used a map of its own (`main_stnew`), which has no `.bcm`, so the fallback did not run.
- Corrected lines, `CollisionModel_files.cpp:1431-1434` (and `olderCRC` taken by value, as it is):
```cpp
			if( mapFileCRC == 0 )
			{
				return false;
			}
			// the map's own .cm is there and is not of this map: a cache that agrees in the plain checksum alone
			// ( the stock .bcm of an edited stock map ) proves nothing more. Only the full value from here on
			olderCRC = mapFileCRC;
```
  Cost: a stock map that was edited, rebuilt and then put back as it was rebuilds once more instead of taking the stock `.bcm`. A stock install with no `.cm` of its own is not touched (step 1 finds no file).
- What stays open, by design, and is the owner's to rule on: a stock map that this build has never written a `.cm` for still trusts the plain value ("an older file is as current as it was"). Closing that means distrusting every plain-value file once (each extracted stock map rebuilds at its next load).
- Check: `map game/alphalabs4` with a loose copy of the map compiled by the new `rbdmap`; change one box to `textures/common/nonsolid` on all six sides; load. Before: one "out of date" line and "…msec to load collision data" of a file load. After: a rebuild.

### J3. Fix 6 (the precache builds): the sentence that justifies it is not true as written, the changed path has never run, and it can run before the collision map exists. NEW (fix 6). Confirmed by reading; the size by a count over the rig's defs.

- Place: `cm\CollisionModel_load.cpp:6808-6816`; `d3xp\Game_local.cpp:2591-2625`; `d3xp\Entity.cpp:3526-3595` (`InitDefaultPhysics`).
- The comment says "this loads nothing a later level load would not". That compares the new build with itself. Against the build before: a mesh that no spawn ever asked a collision model of had no cache file, so the precache never loaded it. Now every static mesh under a `model*` key is converted at the precache, written, and loaded at each later level load that names it: also where `InitDefaultPhysics` would not use it (`clipmodel`, `mins`/`maxs`, `size`, `noclipmodel`: `Entity.cpp:3526-3562`), and for keys like `model_gib` that no spawn reads as a collision source.
- Size: `judge\def_models.py` over the rig's 2,851 entityDefs: 1,107 static meshes under `model*` keys, at most 84 of them in defs that take their collision from somewhere else (ammo and item defs with `size`). The true number is lower: some classes use the mesh all the same (`idMoveableItem`, `Item.cpp:1908`), which is why the stock archive already has a cache for `bullet_small` and the like. Each such mesh costs one of the 8,191 slots, its memory, and one conversion a tree. So: a small, bounded cost, not a fault of results. No precache-side rule can tell the two kinds apart (a map entity's keys are cached before its def is merged, `Game_local.cpp:6837`, and each class has its own rule), so narrowing it would be a guess. Keep the change; make the comment say what it costs.
- Not run: the director's own note says the rig's models all have caches. 0 "Writing generated/collision" lines in every alphalabs4 run of phase 7; 783 models in old and new. Missing test: remove one model's cache, a def that spawns it in play (a projectile or a `moveable_` by trigger): old writes it after the level is up, new during the load; and `listCollisionModels` old against new on a tree with no `generated/collision` at all, for the true count of extra models.
- It can run with no collision map: `Game_local.cpp:1286` (`idDeclEntityDef::IsMapOnlyClass`, which parses the def: `framework\DeclEntityDef.cpp:196`, `:149`) comes before `collisionModelManager->LoadMap` at `:1303`. A def parsed there that names a mesh makes `LoadModel` allocate a table of its own (`CollisionModel_load.cpp:6760-6766`); `LoadMapChecked` then calls `Clear()` without freeing it because `loaded` is false (`:6533-6548`; `FreeMap` likewise, `:492-496`). Before today that lost a model read from its cache; now the model is converted and written first and then lost, and converted from its cache again at its next request. Stock hole, wider now. No stock brush-entity def names a mesh, so it needs a def of the owner's to show. Smallest sound change: `FreeMap` and `LoadMapChecked` decide by `loaded` whether there is anything to free; they should decide by `models != NULL` (the loop at `:498-505` and `FreeTrmModelStructure` at `:527` already cope with a table that has no trace model). Not settled: whether any def reaches it today (a breakpoint or a print at `:6760` during a level load).
- Saved games: none of this reaches them. `idClipModel::Save` writes the model's name, not its handle (`d3xp\physics\Clip.cpp:698-700`), `Restore` asks by name (`:735-738`). Confirmed.
- Order of the model table: on a tree with caches, as before. On a tree without, models now enter in precache order in the first session too, which is the order of every later session (before today the first session's order was the spawn order and differed from the second's).

### J4. A build from before today takes every `.cm` this build writes for out of date. NEW (fix 4). Confirmed by reading; one comment now says the opposite.

- `CollisionModel_files.cpp:517` and `:380` write the joined value where older loaders compare their plain one. An older exe on the same folder (the frozen `pace-8`, the rig's `bin-*.exe`, a packaged build pointed at the same `base`) prints "out of date", rebuilds the map in the game, and writes its own file with the plain value, which this build then accepts. No endless back and forth, but one rebuild in the old exe after every write of the new one, and that session is a rebuild session (N-2: other trace results). `:48` still says the game writes text so that "a rebuild at load must stay readable by older builds on the same folder": no longer true.
- For the rig: an old-against-new comparison on a map compiled by the new `rbdmap` puts the old exe into a rebuild session. Compile with the old `rbdmap` for old-exe runs, as `t_cm.py` does.
- If older builds must keep reading: for the text form, leave the plain value where it is and carry the stronger one where they do not look, as the `.proc` does (`idMapFile::WriteMadeFrom`, a comment older readers skip). The binary form has no such place: its older readers refuse unknown flags, sections and trailing bytes (`:1186`, `:1242`). That is a larger change; say which is wanted, and correct `:48` either way.

### J5. The test that proves fix 4 never made the pillar non-solid, and its digests cannot show what the report says they show. A fault of the test, not of the fix. Confirmed from the map, the written file and the logs.

- `phase7\main\t_cm.py` (`check_stale`) writes the pillar's sides as `textures/common/nonsolid` into a Valve-format map, in which material names stand without `textures/` (the walls are `base_wall/lfwall2`; `testrig\save-main\base\maps\main_stnew.map:63-68`). The parser adds the prefix, so the pillar got `textures/textures/common/nonsolid`: a material that does not exist. Proof: `run-main-cm-stale-new-2.log:1977` "Couldn't load image: textures/textures/common/nonsolid"; the collision file the rebuild wrote (`testrig\base-main\base\maps\main_stnew.cm`) names that material on six polygons and holds the pillar as a brush with contents `"solid"`. The pillar still blocks.
- What the test does prove: six equal names cancel in the plain value whatever they are, the old exe keeps its file (digest unchanged), the new one says "out of date" and rebuilds. That is the detection, and it stands.
- What it does not prove: "a wall made non-solid no longer blocks". And "digest changes" is no evidence about the pillar: the rebuild session differs from the compiled one for two other reasons. A rebuild in the game with an old `.proc` leaves out the `.proc` optimisation (`CollisionModel_load.cpp:6396`), so the room's outer faces stay: 10 polygons in the compiled file, 18 after the rebuild (`run-main-cm-stale-new-1.log:1914`, `-2.log:1917`), and point hits go from 126 to 146. And the digest covers the polygon id of each contact (`d3xp\physics\Clip.cpp:3625`), which differs between any two differently made models.
- Corrected test: `common/nonsolid` in `boxmap`, and one trace through the pillar's place whose fraction is printed before and after (the comment in `check_stale` already says that is the intent).

### J6. `buildGame` cannot run in this exe: one function's stack frame is larger than the whole stack. THE FORK'S build (stock code). Confirmed in the exe; not run.

- Found while answering "what happens to resource building". `framework\FileSystem.cpp:1866-1867` (`idFileSystemLocal::WriteResourcePacks`, `:1731`): two `idStaticList< idStr, 16384 >` as locals. `judge\pe_stack.py` on `phase7\bin\main-04.exe`: that function's prologue asks for 1,312,064 bytes; the exe's stack reserve is 1,048,576 (no `/STACK` in `neo\CMakeLists.txt`). The `buildGame` command (`:3330-3332`, `:4262`) calls it on the main thread: a stack overflow at entry. The same scan gives `idRenderProgManager::Init` 747,704 bytes (N-4), then two image builders at 262,256 each.
- The stock code was written for a larger stack, and says so: `idlib\sys\win32\win_thread.cpp:96-110` (stock comment) describes the project settings as a 16 MB "Stack Reserve Size" with a 64 KB "Stack Commit Size". The CMake build of this fork has neither (PE header: reserve 1,048,576, commit 4,096). See the ruling on N-4: one linker line cures both.

### Smaller points

- **Fix 5 was tested, and the report says it was not.** `phase7\main\t_gltf.py` (written two minutes after `fixes-done.md`) makes a `.gltf` with a `.bin` and replaces the `.bin` alone: old never rebuilds (0 writes in step 3), new rebuilds once and takes its cache in step 4 (`run-main-gltf-*.log`). Confirmed from the logs. One cost not measured: `idRenderModelGLTF::GetSourceTimestamp` parses the whole `.gltf` text for every mesh name `LoadModel` has not seen yet (`renderer\Model_gltf.cpp:196-221`), once a name a level load. A `.glb` is not affected. Not settled: time it on a `.gltf` with many meshes.
- **`fixes-done.md` row 7 says "Debug round: see below" and there is no such part.** The logs are there: `run-main-dbg-dig`, `-cq2`, `-main_names`, `-main_trm`: no assert line, digests 0xbbee187f and 0x48128b22 / 0x6917c14c.
- **"1,423 damaged files"** is 1,422 run (953 + 469): the name list holds `t16.cm` twice (N-3).
- **One mesh spelled both ways rewrites its own cache at every load:** `file.glb#mesh` and the old form `file.mesh.glb` get one cache name and two stored names (`CollisionModel_load.cpp:5794-5835`). Only a level that uses both spellings of the same mesh. No change wanted.
- **Long model names:** `CM_BuildGeneratedCollisionFileName` builds the name in an `idStrStatic< MAX_OSPATH >` (`:5788`), and so does `LoadCollisionModelFile` (`CollisionModel_files.cpp:1389-1407`). A static string that is too short warns and writes on (`idlib\Str.h:458-462`, `release_assert` returns). The new cache name is 4 characters longer (13 with the hash), so the limit moved from 231 to 227 characters of model name. Stock kind of hole; for the collision hunt, not for today's fixes.

### The five decisions, answered

1. **The index.** A model that `models[]` holds and the index lacks: none found; every append is followed by the lazy catch-up, and `Clear()` frees the index (`:206-207`) on every path that drops the table (`FreeMap`, `LoadMapChecked`, a failed `BuildModels`, `rbdmap`'s `CM_CompileMap`). A listed handle whose model was freed: yes, J1. The trace-model slot is never listed (index `CM_MODEL_TRACE` is not below `numModels`). Two models merged that were apart: only two names that differ in the direction of a slash alone; for a file that is one file, for two brush entities named `a/b` and `a\b` in one map it would give the second the first one's model: not a real case. Keys: equal for every pair of names `IcmpPath` calls equal (20,000 random pairs, `sim_findmodel.py`). Threads: `FindModel` is private and called only from `LoadModel` (`:6728`, `:6772`); every caller of `LoadModel` and `TrmFromModel` is game code (`d3xp`: `Clip.cpp`, `Item.cpp`, `Moveable.cpp`, `Projectile.cpp`, `SecurityCamera.cpp`, `Weapon.cpp`, `Target.cpp`, `Game_local.cpp`); the sound code only reads names. Confirmed by search.
2. **The cache names.** Both files in one tree: the new name is read first; the older one only when the new is missing or refused, and then only with the right stored name, time and materials. Stock archives: read under the older name as before; the six archives of the rig hold 248 collision caches, each with a stored name that matches its file, and no model base exists as both `.base` and `.blwo` there (`judge\res_pairs.py`). An older build on the same folder: reads and writes the older name as before and never sees the new files. Resource building: the `.preload` list holds model names, not cache names (`cm\CollisionModel_load.cpp:6777`, `:6802`), so it does not change; `FileSystem.cpp:1903` and `IsBinaryModel` (`:1478`) sort both name forms as collision files; `File_Resource.cpp:453-468` filters by folder. But see J6. Cost: one failed open more for every model that only has an older-name file, at each load, for good (nothing writes the new name unless the model is built).
3. **The map checksum.** `rbdmap` and the game cannot differ: one function computes it (`CM_MapCollisionCRC`, `:6362`), reached by both through `BuildModels`; its two inputs are set in one place, `idMapFile::SetGeometryCRC` (`idlib\MapFile.cpp:3002-3021`), private, called once, from `Parse` at `:1938`: straight after the entities are read and before `removeEntities`, `overrideMaterial`, the func_group fold, the relight patch and every `_extra_ents` patch (`:1941-2120`), and before the game's and the compiler's own moves (`Game_local.cpp:1255-1290`, `dmap\map.cpp:1021-1050`, `dmap.cpp:872-878`), none of which can set it again. Both call `Parse` with the same arguments up to that line (`Game_local.cpp:1208`, `dmap\map.cpp:988`). Confirmed by reading. Where the plain value must not count and does: J2. Older builds: J4. A map whose plain value is 0 (two equal brushes) took any file before (0 = do not compare) and now takes the joined value or a file marked 0: better than it was.
4. **The precache.** J3.
5. **`TrmFromModel`.** Safe now, for every model the three readers accept. Vertices at most 32 (`:6964`), edges at most 33 into 33 slots (`:6971`, `:7008`), polygons at most 16, each at most 16 edges (`:6858`). Every edge's two vertex numbers are checked by each reader (`CollisionModel_files.cpp:692-693`, `CollisionModel_load.cpp:4520-4522`, `:5011-5013`), every polygon's edge numbers are non-zero, not `INT32_MIN`, and below the edge count (`files.cpp:824`, `load.cpp:4633`, `:5047`), so `numEdgeUsers[]` (33 ints, `:6961`), `GenerateEdgeNormals` (`idlib\geometry\TraceModel.cpp:1058-1103`) and `SetupTrmModel` (`:954-992`) stay inside their arrays. One stock oddity without harm: a model with no edges gives `trm.numEdges` -1 (`:7014`); it has no polygons, and `SetupTrmModel` returns the empty model for that (`:949`). Confirmed by reading.

### The eight fixes in one table

| # | Cause removed for every input? | Left half done, or broken | Not covered by the tests |
|---|---|---|---|
| 1 | yes (decision 5) | nothing | nothing that matters |
| 2 | yes; the two kept files are byte-equal (`cmp`, mine) | nothing | the time (one run each, by the director's own word) |
| 3 | yes | the two spellings of one glTF mesh (above) | a backslash spelling (`models\x.lwo`): by reading only |
| 4 | for maps without an older cache; not for stock maps (J2) | older builds (J4), comment at `files.cpp:48` | a stock map; an older exe after a new write; a pillar that really is non-solid (J5) |
| 5 | yes | cost of the `.gltf` parse not measured | tested (the report says otherwise) |
| 6 | for def-named models, in a tree of loose files | the comment (J3); the path before `LoadMap` | the changed path never ran |
| 7 | the walk is gone | J1 | the roll-back |
| 8 | yes (`inv_desc` is read at `Weapon.cpp:1151`, `MenuScreen_PDA_Inventory.cpp:248`) | nothing | by reading; enough |

---

## Part 2. Rulings

### N-1. The weak checksum also judges AAS, sound and more. Confirmed in part; the list is incomplete and one entry is wrong.

Why it matters more than "a centred box resized": `idMapBrush::GetGeometryCRC` (`idlib\MapFile.cpp:1063-1081`) XORs the material's value once a side. A brush with one material on an even number of sides (every six-sided box) contributes nothing for its material: applying any material to a whole brush never changes the value. That is the commonest edit there is.

Every user of the plain value, read one by one:

| Place | What it decides | Ruling |
|---|---|---|
| `d3xp\Game_local.cpp:1427` to `aas\AASFile.cpp:1373`; written at `tools\compilers\aas\AASBuild.cpp:1180`, `:1249` to `AASFile.cpp:794-795` | whether an `.aas` is current | **Act now.** Since fix 4 the two no longer agree: after a whole-brush material change the collision is rebuilt and the AAS is kept, so monsters route by a map the collision no longer is. Shape: the `.aas` is text, so do as the `.proc` does (`dmap\output.cpp:1174-1175`): leave the plain number where it is and write `idMapFile::WriteMadeFrom` after it, a comment every older reader skips; `Load` refuses a file whose comment names other `geometry` or `brushes` than the map has (`idMapFile::ReadMadeFrom`), and judges a file without the comment by the plain number as today. No existing file goes stale and no older exe loses a new file. (The joined number of fix 4 would also do, at J4's price: an older exe then refuses every new `.aas` and its monsters stand.) `idAASLocal::Init`'s keep test (`d3xp\ai\AAS.cpp:127-131`) already goes by file time and needs no change. What the mapper sees: a whole-brush material change now asks for a new AAS, as a change of one side always did. |
| `Game_local.cpp:1299` to `sound\snd_acoustics.cpp:2083`; written at `dmap\acoustic_write.cpp:1342`, copied at `:849`, `acoustic_bake.cpp:2314`, compared at `:808`, `acoustic_write.cpp:1018` | whether a `.sndbake` is current | **The owner's call:** the same rule fits (writer joined, loader either), but these are the sound lane's files with their own review. Decide whether the director may change them in this phase or the finding goes onto the sound lane's list. A stale bake is audible, not fatal, and the loader has a second check (the `.proc`'s structure id, `:2091`). |
| `d3xp\Light.cpp:207-217` | nothing on disk | **Do not act; the description is wrong.** It is the key of an in-memory list of target and bind names (`lightSetMapCache_t`), not "a light's stored state". The list holds entity keys, which no geometry value describes, weak or strong. Its real gap is another: a map parsed again at the same address with the same file time and entity count (a changed `_extra_ents.map`, `g_relight` flipped) keeps the old list. Not settled; it needs a parse counter in `idMapFile`, not a checksum. |
| `d3xp\Game_network.cpp:445` | the multiplayer content digest | **The owner's call.** A client map with a wall made non-solid passes it today. The stronger value closes that but changes what peers compare: a wire change under the version rule. |
| `d3xp\gamesys\WorldStore.cpp:536`, `:1137`; `MapGraphDirector.cpp:135`, `:943` | a warning in a world record; a map's fingerprint in the graph | **Do not act.** Both values are stored in saves; a new definition would mismatch every saved one. |
| `dmap\dmap.cpp:823` | which old `.bcm` to remove | done by fix 4 |

If the joined number is used anywhere outside the collision files: make it one member function of `idMapFile` beside `GetGeometryCRC` (never 0). `CM_MapCollisionCRC` is a static in one file today (`CollisionModel_load.cpp:6362`); a second copy elsewhere would be two definitions that must agree for ever.

### N-2. The rebuild session traces otherwise than later sessions. Act, in the shape below, but not before the cause is named. STOCK behaviour. The mechanism is confirmed; which difference moves this digest is `cm`'s to name.

- Why the order matters: in three of the four rows with other counts the parsed model lets more traces through to a probe than the built one (point 90 against 88, grazing 54 against 52, Rotation 36 against 12; box the other way, 47 against 48). The parsed model is the one every normal session and every compiled map uses. If it is the one that is wrong in those cases, the fault is in every session, and a fix that only makes the two sessions agree would take away the one symptom that shows it. So: first which of the two is right for one such case, then the fix. The engine has the judge for the row that differs most: `cm_selfTest` (`d3xp\gamesys\SysCmds.cpp:6721`, `cm\CollisionModel_debug.cpp:749-768`) runs each point rotation twice, through the tree and over every polygon of the model (`selfTestFullTraversal`, `CollisionModel_trace.cpp:251-283`), and counts where the two differ ("chord"). Run it on the director's test map in the rebuild session and in the next one: the session with chord failures holds the model whose tree lacks a reference.

- Confirmed by reading: the session that rebuilds keeps the models as built; every later session has what the text parser makes of the written file (the game writes text, `cm_writeBinary` 0, `CollisionModel_files.cpp:48`; log 3 line 1910 shows the next session writing the `.cmb` from that text). The parser decides four things anew: the polygons' order and ids (`:1049`), the node lists (each polygon filed again by its bounds, `:851`), the edge normals (zeroed at `:707`, computed again at `:1034-1035`), and brushes lose material and primitive number (`:939-940`). The phase 6 writer report lists the same four.
- One of the usual suspects is out for the director's test map: the text keeps every float of magnitude 0.00098 and above bit for bit and changes most smaller ones (`judge\text_float.py`: 0 of 200,000 changed above, 122,471 of 200,000 between 0.000001 and 0.00098). `main_stnew` is boxes on whole numbers, so its planes and points survive. The difference there is order, node lists or edge data.
- What the two logs say, for `cm`: both sessions hold 40 vertices, 37 edges, 18 polygons, 7 brushes, and hit as often in all ten rows. Six digests differ; in four of those rows the "on a probe" count differs too (point 88/90, box 48/47, grazing 52/54, Rotation 12/36). The digest covers each contact's polygon id (`d3xp\physics\Clip.cpp:3625`), and the ids are among the four things the parser decides anew, so a digest can differ with no difference in where anything stops: the two rows with equal counts (rotated box, long) may be that alone. The four rows with other counts are a real difference in what is hit first. It is not the pillar: the rebuild sessions with the small and the large pillar (`-new-2`, `-new-4`) have equal digests in grazing, long and Rotation, and the parsed session differs from its own rebuild session in exactly those. Ruled out by reading, to save `cm` the way: the model's convex flag (false in both, `CollisionModel_load.cpp:649`); the internal-edge flags (they are in the text, `CollisionModel_files.cpp:242`, `:701`); the two early exits of the tree walk during a rotation (`cm\CollisionModel_trace.cpp:140` and `:314` cannot act: `tw.trace.fraction` stays 1 until a rotation ends, `CollisionModel_rotate.cpp:1448`, `:1559`); a point rotation's chords leaving the arc (the walk is widened by that error, `:1539-1540`). Left: the order and membership of the node lists, the edge normals computed anew, and the ids.
- A harm outside the test: a game saved in a rebuild session stores contacts by polygon id (phase 6, `answer-cm-reader.md:73`); loaded in a later session those ids name other polygons.
- The candidate (load what was written) is sound because it does not depend on which of the four it is: the session then holds what every later session holds, by the same code path. Conditions:
  1. Read the file into a list of its own first (`TryLoadCmFile` into a temporary list); only when that succeeds free the built models, put the read ones into `models[0..]`, set `numModels`, and reset the index (with J1 corrected). If the read fails, keep the built models and warn: the file is then one that every later session will refuse too, which is a finding of its own (a `.cm` in a search path ahead of the written one shadows it; phase 6 also names, without having followed it, a model name with a quote or backslash that the lexer cannot read back).
  2. Only in the game's load (`LoadMap`), not in `CM_CompileMap`, which frees everything on the next line.
  3. A failed write keeps the built models, as today.
- What it costs: the text parse and the cache write move from the second session to the first (229 ms for alphalabs4 by the phase 6 numbers); the second load is then already the fast one.
- What it does not do: it does not make a game-rebuilt file equal to one from `rbdmap` (not claimed), and it does not name the cause. The report still owes that.
- Check: the director's own pair, `run-main-cm-stale-new-2` against `-3`: both must give one digest.

### N-3. The fuzz corpus lost its 16-byte case. Act now. Confirmed.

`testrig\fuzz.py:8` writes `t16` (the binary file cut at 16 bytes); `:52` writes text cases `t0` to `t399` and overwrites it. On disk `t16.cm` is 21,811 bytes; `fuzznames.txt` names it on lines 1 and 1034; the runner treats `t16.cm` as binary and compares the text case with the binary reference. A file of 4 to 31 bytes with a good magic is the one input of `ReadBinaryContainerV2`'s first test (`CollisionModel_files.cpp:1166`) that nothing else in the corpus gives: `cut` is 300 bytes, `empty` is 0. By reading that test is right. Fix in the phase 7 copy of the tools, not in `testrig`: name the binary case apart (`cut16`), write that one file again from `keep\npa_bin.cm`, drop the `t16` exception in the runner. Renaming the first case draws nothing from the random generator, so every other file stays as it is.

### N-4. 71% of the main thread's stack in one frame. Act now on the stack; the table itself is the owner's call.

- Confirmed: `renderer\RenderProgs.cpp:1289-1300`, 566 rows; the Release exe asks for 747,704 bytes at the function's entry and reserves 1,048,576 (`judge\pe_stack.py`). About 1,320 bytes a row: each macro is two `idStr` temporaries and a `shaderMacro_t` in the list's backing array, and the whole table is one full-expression, so all of them are alive at once and must have their own storage. Making the array `static` would move about 40 KB and leave the 700 KB of temporaries.
- Two faults, not one. (a) The exe's stack is smaller than stock code needs: J6 is a function that cannot run at all. (b) The table grows the frame a row at a time.
- For (a): link the game with the stack the code was written for: `/STACK:16777216,65536`, the two values the stock comment at `idlib\sys\win32\win_thread.cpp:100-109` names (a 16 MB reserve, a 64 KB commit; never a large commit: that comment explains why, every thread would be charged it). The engine's own threads pass their reserve themselves (`STACK_SIZE_PARAM_IS_A_RESERVATION`, `:110`) and are not changed by it. It makes `buildGame` runnable, lets a sanitizer build start without `editbin`, and puts (b)'s limit near 12,000 rows. It is not a limit raised to fit one symptom: it restores a setting the port to CMake lost.
- For (b), the sound form: rows of constants (`const char*` pairs, the push-constant macro derived from the row's own binding layout in the loop), which live in the exe's data and use no stack. It is a mechanical rewrite of a 566-row table that several tracks edit; with (a) in place nothing forces it now. The owner decides whether it is done in this phase.
- Check for (a): `pe_stack.py` on the new exe prints the reserve; `buildGame` on a small manifest returns.

### N-5. `idStr::Append( text, l )` reads `text[l]`. Act now. STOCK. Confirmed.

`idlib\Str.h:1041`: `text[ i ] && i < l` reads one byte past a buffer of exactly `l` bytes; `:1045` sets the length to `len + l` even when the copy stopped at a zero, leaving bytes that were never written inside the string. The candidate is right: `for( i = 0; i < l && text[ i ]; i++ )` and `len += i; data[ len ] = '\0';`. All 22 calls in the engine's own sources (`judge\append2.py`) pass a slice of a text, with no zero inside: `BitMsg.cpp:496`, `Lexer.cpp:2421`, `Str.cpp:1008`, `:1033`, `CollisionModel_load.cpp:4925`, `:5136`, `GameVerify.cpp:311`, `:393`, `FileSystem.cpp:747`, `Model_obj.cpp:203`, `snd_energyOverrides.h:521`, 11 in `LightEditor.cpp`. For them nothing changes but the read past the end. `idBitMsg::ReadString` makes that read on a string that runs to the end of a packet. Header-only: a full rebuild; no digest can move.

### N-6. Shader flags follow the C++ configuration, the output folder does not. Act now. Confirmed.

`compileshaders.cmake:73`, `:97`, `:121` choose `--embedPDB` / `--PDB` for Debug and `--stripReflection` for the rest; the output folder (`:179-181`) is the same for all. The same file already separates the depth convention by folder for this very reason (`:167-173`). Whoever builds last decides what every exe of the tree loads, and ShaderMake does not rebuild for changed flags: it goes by the file times of the source, its includes, the config file and its own exe (`extern\ShaderMake\src\ShaderMake.cpp:1733-1816`, `:2029-2030`). For phase 7 this is live: the agents were told a Debug build is welcome, and a Release exe of that tree then runs on the Debug blobs (one of them 217,068 bytes against 31,868, by the director's count), which taints any load or pipeline time taken afterwards. Sound form: the blobs must not depend on the C++ configuration. Drop the generator expressions (always `--stripReflection`, no PDB) and give shader debug data a switch of its own with a folder of its own. Two builds of one tree at once writing the same blobs stays a rule for the people who build ("one build a tree at a time") unless the blobs move into the build folder; not worth that now. Check: build Debug, then Release, and compare the folder with one from a Release build alone: equal.

### N-7. 458 "stack-use-after-scope". The director's conclusion is right; his reason is not the one that applies. No engine change. Fix the filter.

- What the tool flags is not a temporary of the braced list. It is the local `result` inside nvrhi's helper (`extern\nvrhi\include\nvrhi\nvrhi.h:1937-1942`), inlined at each `BindingLayoutItem::X( n )`. The rule that makes the read legal is that a returned value is initialized before the function's locals are destroyed.
- The code MSVC makes, sanitizer build (`judge\gtao_asan_disasm.txt`; the call site found by `judge\asan_locate.py` at RVA 0xA5F6F7): it zeroes `result`, sets slot and type, writes the shadow byte 0xF8 for it (scope closed), and only then copies it out: slot as a constant, type by an unchecked load, bytes 5 to 7 (`unused` and `size`) by `__asan_memcpy( .., 3 )`, which is the reported read. Each `result` has a slot of its own and nothing writes to it in between, so the bytes read are the right ones.
- Release build (`judge\gtao_release_disasm.txt`, inside the `GtaoPass` constructor, from 0x14047DEF8): `mov [rsp+40h],rdi` / `mov byte [rsp+44h],0Ah` / `mov rax,[rsp+40h]` / `mov [rbp+540h],rax`: written, then read at once, then the slot is used again. No read of a dead object, no wrong value. Confirmed for `GtaoPass.cpp:221`; the other sites are the same source pattern.
- To keep later runs readable: `t_asan.sh` drops every stack-use-after-scope under `\Passes\`, which would also hide a real one there and does not catch the same pattern elsewhere (`ShadowCache.cpp:3805`). Filter on three facts instead: a READ of size 3, frame 0 `__asan_memcpy`, and frame 1's source line inside a statement that holds `nvrhi::BindingLayoutItem::`; print how many were dropped. Do not patch the helper: nvrhi is a submodule, and a change there is recorded nowhere.

---


## Part 3. The collision agent's findings and its eight fixes (batch 2)

Line numbers are those of `rbdoom-u7-ref\neo`. For `CollisionModel_rotate.cpp`, `_translate.cpp`, `_contents.cpp`,
`_trace.cpp`, `AFEntity.cpp`, `Actor.cpp`, `SaveGame.cpp` and `Clip.cpp` main and ref are byte-equal (`cmp`).

Besides reading, I ported the rotation code to Python (`judge\rotport.py`: the feature tests of
`CollisionModel_rotate.cpp` and the set-up of `Rotation180`, line for line, float64, a box trace model against a box
model; an oracle of exact box distances and 15-axis overlap). It is my code and not the engine: what it shows is
marked "port" below and each such result names the engine replay that settles it. It was checked against itself:
`idRotation::RotatePoint` and `CM_RotatePoint` agree to 2e-14 over 2,000 random turns, and plain collisions stop
exactly 0.2500 from the model (`judge\rot_exp1.txt`).

### 3.0 The rulings in one table

| Finding | Fix | Defect in the source | Ruling | In one line |
|---|---|---|---|---|
| F2 combat model linked with no model | fix-9 | confirmed | **act now** | sound as written; saves keep their layout and heal on load |
| F3 model vertex contact off by the travel | fix-7 | confirmed | **act now** | contact data only; the sign of the turned normal is right |
| F4 PointContents sees only the leaf | fix-1 | confirmed | **act now**, and take the second step in 3.3 | only an answer of 0 can change |
| F5 Plücker lines from the model origin | exp-8 | confirmed | **do not merge exp-8**; write the fix in double (3.4) | cm's per-edge origin is sound but the larger change |
| F6 four unsound culls in rotations | fix-3 | confirmed | **do not merge as written** | it stops free bodies (2% of turns from a resting pose, port); two exact tests replace the culls (3.1) |
| F7 start angle turns vertices, not normals | fix-4 | confirmed | **act now** | sound; only turns of 180 degrees or more in one call |
| F8 edge pair dropped after its first meeting | fix-5 | confirmed | **do not merge as written** | the retry is the wrong event: it can stop a free body and misses the commoner case; the edge itself must be looked for (3.2) |
| F9 parallel line at the furthest point | fix-6 | confirmed | **act now** | sound; goes in with the exact tests of 3.1 |
| F10 lost root | fix-2 | confirmed | **act now** | matters more than cm found: any vertex resting on the epsilon plane, not only an exact one |
| new: a pair is dropped for the whole turn after one failed candidate | - | by reading, and port | **act; cm to write and prove** | the cause I name for cm's two unsettled box rotations (3.2) |

Nothing in the eight diffs changes a save or network format. They change what two machines compute, so the build
number should rise with them (`framework/BuildVersion.h`; the rule speaks of formats, but `net_checkVersion` is what
keeps a fixed and an unfixed build from playing together).

### 3.1 fix-3 must not go in as written: it stops bodies that nothing is near. Port: confirmed in thousands of cases; engine replay: two calls.

- **What the four culls did.** `CollisionModel_rotate.cpp:529-536` (trace model edge, both ends behind the polygon's
  plane), `:1040-1043` (trace model vertex behind it), `:1112-1115` (model vertex behind a trace model polygon's plane),
  `:1215-1224` (the whole polygon when the trace model's centre is behind it), all under `tw->isConvex &&
  tw->axisIntersectsTrm`. They are unsound, as cm says (confirmed by reading: a point behind a plane can rise in front
  of it and come down on it within 180 degrees).
- **What they also did.** `RotatePointThroughEpsilonPlane` (`:925-1025`) was written for points that start in front of
  the plane (stock comment, `:845`). Its test for "the start is in the epsilon range" is `d <= CM_PL_RANGE_EPSILON`
  (`:975`): true of every point behind the epsilon plane, however far behind. For such a point that moves further
  behind, `PointFurthestFromPlane` gives `dir <= 0` and the code says "moving towards the polygon plane so stop
  immediately" (`:984-988`). The callers then ask whether the point's line of motion passes between the polygon's edges
  (`:1066-1084`, `:1143-1163`); that test knows a line, not where on it the point is. So a point that has already
  passed the polygon's plane beside the polygon, and moves on, is taken for one about to go through the polygon. The
  culls kept such points out. With the culls simply deleted, every convex body turning about itself gets them.
- **Proof, single cases (`judge\cases_for_cm.txt`, made by `judge\rot_cases.py`; port).**
  - E1: model box (-50..50)^3. Trace model box, half (3 2 10), not turned, at (53.5 0 59.7): beside the model, its
    bottom 0.3 below the model's top, 0.5 clear of its side. Turn about its own centre, axis (0 1 0), +5 degrees: the
    bottom swings away. True distance 0.5 at the start and never less. Stock: fraction 1. **fix-3: fraction 0**,
    "trace model vertex 0 on the model's top polygon (in range, towards)". All of cm's fixes: fraction 0.
  - FLAT: trace model half (20 20 1) at (60 60 56), over the model's top corner, about its own centre, axis
    (1 -1 0)/sqrt 2, +25 degrees. True distance 5.0 at the start and never less. Stock: 1. **fix-3: fraction 0**, "model
    vertex 6 on trace model polygon 1": the model's corner is 7 units behind that face. For a model vertex there is no
    plane test before the routine, only "inside the face's swept bounds" (`:1118`).
  - C16: a pose the stock code itself stopped in (0.2500 from the model); a turn of 7.2 degrees about the body's own
    centre that moves it away (0.81 apart at the end). Stock: 1. **fix-3: 0.**
- **Proof, counts (`judge\rot_exp2.py`; port).** Each case is a random box on a random box. "Chain": a first turn (stock)
  runs until it stops on the model, and from that pose a second turn is judged, 70% about the body's own centre.
  "Apart": one turn from a pose 0.25 to 20 away. A stop is at fault if nothing is within 0.40 of the body there (FAR)
  or the true distance does not fall over the next 2 degrees (STICK). The first full runs, 3,000 cases each
  (`rot_exp2_chain_s1_3000.txt`, `rot_exp2_apart_s2_3000.txt`):

  | | chain: stops at fault | chain: stops sooner than a faultless stock, itself at fault | apart: the same two |
  |---|---|---|---|
  | stock | 7 FAR, 64 STICK | - | 13 FAR, 13 STICK |
  | fix-3 (and all of cm's together) | 8 FAR, 121 STICK | **59** (60) | 21 FAR, 26 STICK; **15** |
  | the two exact tests below | 9 FAR, 47 STICK | 2 | 12 FAR, 10 STICK; 1 |

  59 of 3,000 turns out of a resting pose, 2%, are stopped by fix-3 where stock was right; 57 of them at fraction 0 by
  the branch described above. The exact tests also free 17 chain cases (3 apart) that stock itself stops wrongly: turns
  about an axis outside the body, where stock never culled (case C23: stock 0, true distance never under 0.25, exact 1).
- **Why cm's property test passed.** `PropTestBoxes` (cm's `CollisionModel_debug.cpp:1309-1576`) starts every case at
  least 0.3 apart and calls a stop false only if turning on for up to 180 degrees more never comes near the box. A stop
  at fraction 0 followed much later by a real approach passes. No case starts from a pose the code stopped in, which is
  where every physics step starts. clipTraceTest's 21 Motion cases that "stop sooner" with fix-3 and its 2 misses that
  become hits were not held against an oracle (cm says so).
- **The sound culls that replace the unsound ones.** Both are exact (no tolerance) for any turn under 180 degrees
  about any axis, and both sit in `RotatePointThroughEpsilonPlane`, so they serve trace model vertices and model
  vertices alike:
  1. in the branch `dir <= 0.0f` (`:984`), before `tanHalfAngle = 0.0f`: `if( plane.Distance( point ) < 0.0f ) return
     false;`. A point behind the plane that moves further behind is on the falling half of its circle; its next
     crossing of that plane from the front is more than 180 degrees away. `CM_TranslationPlaneFraction`
     (`CollisionModel_translate.cpp:360-381`) says the same of a translation ("if completely behind the polygon").
     `< 0`, not `<= 0`: stock's own `polygonSide` is `d < 0.0f` (`:1262`).
  2. where the routine falls back to the furthest point (`:997-1000`), after the point is turned there (`:1013-1017`):
     `if( plane.Distance( collisionPoint ) < 0.0f ) return false;`. Furthest from the plane and still behind it: it never
     was in front.
  With these the four culls go as in fix-3 (the polygon one is covered soundly already by
  `tw->bounds.PlaneSide( p->plane )`, `:1243-1255`). What differs from stock is then only this: a vertex behind a plane
  that rises is tested (F6's cure), one that sinks is left alone as before, and turns about an outside axis lose a
  false stop they have today. By the proof above no rightful stop of fix-3 is lost, and in the port no case is let in
  by the exact tests that fix-3 keeps out (0 in 14,000 and in 24,000 more drawn for it, `rot_exp3_s2*.txt`).
- **What the port could not show.** It never drew F6 itself: no case where stock goes in and removing the culls
  prevents it, in 38,000 cases. F6's cure under the exact tests therefore rests on the argument and on cm's engine
  cases box 321 and world 903, which must be replayed with them.
- **A side effect of removing the culls in any form, small.** Stock's vertex test judges a stop by the line of
  motion, so a vertex crossing an epsilon plane at a shallow angle can be stopped far from the polygon it is "heading
  for" (stock: 7 and 13 FAR above). The culls hid some such pairs; without them 2 of 3,000 chain cases and 1 of 3,000
  apart cases gain such a stop (`rot_diag.py chain315`, `chain983`: 0.62 and 2.0 from the model). Named, not cured:
  see 3.8.
- **fix-3 was not measured for cost. What to measure before any form of it goes in**, by counters, not by wall time:
  per `Rotation180` call the number of `RotatePointThroughEpsilonPlane` calls, of `RotateEdgeThroughEdge` calls and of
  polygons that get past the top of `RotateTrmThroughPolygon`, with the culls and without, in the 72-monster fight
  (`heavy.cfg`), 16 ragdolls come to rest in a heap (`rag_body.cfg`) and a room of moveables; then microseconds per
  call over the same runs. The edge cull is the one that costs: without it every trace model edge meets every edge of
  every polygon whose plane the body's bounds cross. If that cost is too high, the edge cull has an exact form too:
  an edge both of whose ends are behind the plane and moving further behind (their `dir <= 0`) cannot reach the front
  within the turn if the ends stay behind at the end as well; but measure first, it may not be needed.
- Not settled: the engine has not run E1, FLAT, C16 or C23 (I start nothing). One replay each in cm's tree.

### 3.2 A pair that fails its first candidate is dropped for the whole turn. Stock; four places; the cause I name for cm's unsettled box rotations. By reading, and port; engine replay to follow.

F8 is one instance of a wider defect. The rotation code looks, for each pair of features, for one event: the moment
the moving feature reaches the epsilon copy of the other (the plane or edge moved out by 0.25). It then asks whether
the features are over each other at that moment, by the line of motion. If not, the pair is dropped for the rest of
the turn. But the moving feature is then inside the 0.25 zone and can go on to cross the feature itself.

| | Place | The candidate that fails | What then happens | Case (port) |
|---|---|---|---|---|
| E-a | `:629-649` | the trace model edge's line meets the epsilon copy's line off the edges | the edge slides on and cuts through the model's edge | L32: first overlap at 5.05 of 41 degrees; stock and all of cm's fixes: fraction 1 |
| E-b | `:601-614`, `:645-649` | the pair starts between the edge and its copy, moving towards: tangent 0, off the edges | the same | C1656: first overlap at 3.35 of 77 degrees, from a resting pose; stock: fraction 1 |
| V-a | `:984-988`, `:1066-1084` | a vertex in the epsilon range moving towards: line of motion at angle 0 misses the polygon | its circle bends into the polygon later | C105: first overlap at 45.1 of 73 degrees; stock: 1 |
| V-b | `:1003-1010`, `:1066-1084`, `:1143-1163` | a vertex crosses the epsilon plane; the line of motion there misses the polygon | the same | A1833: a model vertex enters a trace model face at 11.5 of 14.6 degrees; stock stops later on another pair, 0.05 inside |

- **Stock**, all four. E-b and V-a need a pose in which a feature already sits at the epsilon distance: every pose the
  code itself stopped in.
- **Proof (port).** Stock lets the body into the model in 7 of 3,000 chain cases, 1 of 3,000 apart cases and 2 of 3,000
  cases of a family of boxes beside a ledge. cm's fix-3, fix-5 and fix-6 cure none of the ten (fix-2 cures one more,
  seen in a second chain run: a lost root from a resting pose). In each of the ten that I traced
  (`judge\rot_diag.py`, decision log) the pair that should have stopped the body went through one of the four rows.
- **The cure, exact.** When a candidate fails its test, look for the crossing of the feature itself:
  - edges (`:645-649`): `RotateEdgeThroughEdge` with the edge's own ends (`v1->p`, `v2->p`, no epsilon), from the failed
    tangent on (from 0 for E-b); accept it if `CollisionBetweenEdgeBounds` passes there; try the second meeting of
    those two lines too. At that tangent the two lines intersect, so "between the bounds" is exact: the meeting point
    lies on both edges or it does not.
  - vertices (after the loops at `:1066-1084` and `:1143-1163` reject): `RotatePointThroughPlane` with the plane itself
    from the failed tangent on; the point there, on the plane, is inside the polygon or not (the same edge test with
    the plane's normal for a direction).
  Neither can stop a free body: each stop is a true touch. Port: with both, 0 of the ten remain, and no case is
  stopped sooner than a faultless stock by a stop at fault (table in 3.9).
- **What it costs in behaviour.** Such a stop is at the touch, not 0.25 before it: the feature came in sideways, as
  stock already lets features do. From there stock's own "in range" and "in between" branches stop any further approach
  at once. Whether to stop a hair earlier is cm's to try; the port did not need it.
- **Where this leaves fix-5.** fix-5 retries the second meeting with the *epsilon copy*. In E-a that second meeting is
  where the trace model edge leaves the zone again, after it has been through the edge: in C1656 fix-5 stops at
  fraction 0.53, 0.90 inside the model. And because "between the bounds" is judged along the line of motion, the retry
  can pass where the edges are apart: C1638, fix-5 stops at 0.2756 with that edge pair 0.93 apart and the boxes 0.87
  apart; stock stops rightly at 0.3119. In 14,000 cases fix-5 cured no case and added 5 stops at fault; the edge-itself
  search cured 8 and added none. So: do not merge fix-5; write the edge-itself search; then replay cm's two F8 cases
  (boxes 2023 and 3019). If they are still missed with it, the second meeting has a case of its own and comes back,
  but only outside the in-between branch and only if the lines' meeting point lies on both edges
  (`CollisionBetweenEdgeBounds` with the copy's ends, `v1->p + epsDir`).
- **How to check in the engine.** (1) The cases L32, C1656, C105, A1833 in `judge\cases_for_cm.txt`, one `Rotation`
  call each. (2) In cm's `boxcase 3183` and `boxcase 4403`: for the edge pair that 32 parts stop on, print the branch,
  the tangent and the result of `CollisionBetweenEdgeBounds` in the one-call run. If it reads "outside ... false" or
  "in between, towards ... false", this is their cause.

### 3.3 The other fixes, each read as a reviewer who expects a fault

**fix-2 (F10, the lost root). Act now. Confirmed by reading; port.** Stock takes `q = -b + sqrtd` for `b > 0`
(`:335-342`, `:473-480`, `:761-768`, `:880-887`), the cancelling sum; with `c == 0` it is exactly 0 and the second root
is 0/0. fix-2 takes the other sign: `|q| = |b| + sqrtd > 0` always (`d <= 0` returns before), and `q/a`, `c/q` are the
same two roots. All four users treat the roots alike; in the two "furthest" routines `c == 0` cannot reach the
quadratic. It cannot stop a free body or let one through. cm found no clipTraceTest case that moves; the port's
chain runs do: a vertex that rests on an epsilon plane has `c` near 0, not exactly 0, and stock's second root is then
a quotient of two rounding errors. In 3,000 chain cases fix-2 changes 5 results (4 later, 1 sooner, none at fault, 2
of stock's wrong stops gone), and in a second run it cures one case that stock lets into the model.

**fix-4 (F7, start angle). Act now. Confirmed by reading.** `:1612-1619` turn the vertices by `startRotation`,
`:1691-1712` turn the planes by the two axes only, `:1719` fits each plane through a turned vertex. The diff turns each
normal by `startRotation.ToMat3()` after the three-way branch and before the fit: the same matrix in the same order
as `RotatePoint` (`Rotation.h:227-234`). The `axisIntersectsTrm` test (`:1757-1786`) then also sees consistent
normals. Reached only by one call of 180 degrees or more (`:1884-1915`): no physics step does that.

**fix-6 (F9, furthest point). Act now. Confirmed by reading.** At the furthest point the motion is along the plane, so
the callers test a line parallel to the polygon. The diff tests the plane's normal through the stop: "is the foot of
the point inside the polygon". It belongs with the second exact test of 3.1. In the port it changes no case alone.

**fix-7 (F3, model vertex contact). Act now. Confirmed by reading.** `CollisionModel_translate.cpp:525`, `:531`: the
point is the model vertex moved back by the travel and the plane is the trace model polygon's at the start; every
other contact type gives the place at the stop. Readers: `Physics_RigidBody.cpp:130` (lever arm; the comment above
asks for "the moment of impact"), `Physics_AF.cpp:6104-6126`, `Projectile.cpp:849`, `:1060`, `Push.cpp:159`, `:897`.
Rotation: the diff turns the normal with `CM_RotatePoint( normal, vec3_origin, tw->axis, -tanHalfAngle )`, the right
way round: the routine turns the model vertex by `+tanHalfAngle` to meet the polygon as it stood (`:1013-1017`), so the
polygon as turned needs the opposite. No fraction moves. `Contacts` points move by at most the depth onto the model's
vertex, where the other two types already put theirs. `idAF::TestSolid` (`AF.cpp:1134`) reads point and plane of a
position test, which the diff does not touch. Saved contacts are values gathered anew every frame; the one network
use is a projectile's impact point (`Projectile.cpp:1088-1090`), which then carries the right place.

**fix-1 (F4, PointContents). Act now. Confirmed by reading.** `CollisionModel_contents.cpp:473-518` tests the leaf's
brushes only; `R_FilterBrushIntoTree` (`CollisionModel_load.cpp:2407-2434`) leaves a brush on an inner node when it
reaches into every child (`:2338-2361`). The diff walks from the leaf to the root. `node->parent` is set by every maker
of a tree: builder `:2466`, `:2471`; text parser `CollisionModel_files.cpp:738`; v100 reader `:4690`; v2 reader `:5273`;
`AllocNode` clears it (`:700`). The fork knew the defect: `TransformedPointContentsMask`
(`CollisionModel_contents.cpp:543-605`, "F2-01") walks every node, for the sound system only. Only an answer of 0 can
change. Callers without a trace model, all five: the player's water level and water jump
(`Physics_Player.cpp:1399`, `:1406`, `:1441`, `:1450`, `:1458`) and a projectile's water test (`Projectile.cpp:1351`).
A large water brush is exactly the kind that sits on an inner node.
- **The second step (new, by reading and a count; stock).** `PointContents` answers with the *first* brush that holds
  the point (`:512-515`), and the point path ignores the caller's mask (`:629-634`). Where two brushes of different
  contents share space, the answer is whichever stands first in the node's list, and after fix-1 a leaf's brush still
  hides one on an inner node. In alphalabs4's world 4,290 pairs of brushes of different contents share space, nearly
  all "monsterclip" over "solid,opaque" (`judge\cm_brush_overlap.py` on the rig's `alphalabs4.cm`). A water volume
  crossed by a clip brush reads "not water" there. The list order is also what a text parse reverses (F1). The cure
  is the fork's own from F2-01: OR the contents of every brush that holds the point, leaf to root. All five callers
  test bits. Worth doing with fix-1; cm's contents test then has to compare with the OR over all brushes (today it
  only asks "0 or not", cm's `CollisionModel_debug.cpp:1130-1146`).

**fix-9 (F2, combat models). Act now. Confirmed by reading.** `idClipModel::Restore` links a saved-linked model with
handle -1 (`Clip.cpp:768-775`); the owners' restores call `LinkCombat` before any entity is presented
(`AFEntity.cpp:372-373`, `:638`, `:1145-1149`, `ai\AI.cpp:764-765`); `RestoreObjects` presents afterwards
(`SaveGame.cpp:1524-1533`) and links nothing; for a model with no model `Handle()` answers 0, the world
(`Clip.cpp:798-815`; the stock comment says it "happens in multiplayer"). The diff makes every `LinkCombat` unlink
when the entity has no render entity (four of them; there is no fifth: `Misc.cpp:1205-1207` makes a combat model and
never links it) and links the combat models after the present loop. It is sound because: a hidden entity returns
before (`fl.hidden`) and hiding unlinks through `FreeModelDef` (`AFEntity.cpp:994-998`); stock itself links every
unhidden AF entity's combat model on restore whatever the save held (`:638`), so the new loop links nothing stock
would not, only with a render entity; `idActor::Show` before the first `Present` is covered by the same test. Save
layout unchanged; an old save heals on load; clip links are not network state.
One line it leaves: `idClipModel::Handle()` still answers "the world" for any clip model that has no model at all.
That answer is what turned a bookkeeping slip into a hit in mid-air; the warning there stays the tripwire.

**exp-8. Do not merge** (cm's own verdict; why, in 3.4).

### 3.4 F5: the fix to write is double precision; cm's per-edge origin is sound but larger

- **The defect, confirmed by arithmetic and by a measure of my own.** `idPluecker` holds six floats
  (`idlib\math\Pluecker.h`); three of them are differences of products of coordinates (`:278-286`). At a distance D
  from the origin each product is of size D^2 and is rounded to float before the subtraction. At D = 6,000 (where
  alphalabs4's rooms are) a product is 3.6e7 and a float there steps by 4; at 32,768 the step is 64 to 128. The
  permuted inner product (`:352-355`) inherits that error times an edge length. `judge\pluecker_precision.py`, float
  arithmetic as the engine does it against exact fractions, 2,000 edge pairs per row passing each other at 0.25:

  | offset of the pair from the origin | float: wrong sign | double from the same float inputs |
  |---|---|---|
  | (0 0 0) | 0 | 0 |
  | (4096 -2048 1024) | 10 | 0 |
  | (16384 8192 -4096) | 119 | 0 |
  | (32768 -16384 8192) | 336 | 0 |
  | (120000 -100000 30000) | 855 (a coin toss) | 0 |
  | (1000000 -800000 200000) | 959 | 0 |

  Double is exact here for a reason: the product of two floats fits a double without rounding (24 + 24 bits in 53).
  Only the six subtractions and the final sum round, at 1e-16 of D^2. It gave no wrong sign down to a passing
  distance of 0.001 at an offset of a million units.
- **Why two polygons that share an edge do not tear apart, in stock and in any fix.** Not by arithmetic: by the caches.
  `CM_SetVertexSidedness` and `CM_SetEdgeSidedness` (`CollisionModel_translate.cpp:208-235`) and the per-edge side of a
  point trace (`:453-460`) compute one sign per model edge (or vertex) and trace model feature per trace and hand the
  same bit to both polygons. A wrong sign moves the border between the two polygons; it does not open a gap between
  them. What breaks far out is that *other* edges of a polygon get wrong signs too, so a trace through the middle of
  a polygon is called outside it and nothing else claims it; and the edge-edge times (`:57-180`) come out wrong. Any
  fix must keep the cached bit the only one used.
- **cm's design (a line origin per model edge, the moving feature's line moved to it).** Sound: with the origin on
  the edge the products are small, and the cache makes the edge's sign one value whichever polygon comes first. Its
  price: every one of the seven places forms the moving feature's line anew per model edge instead of once per trace,
  so the inner loops change, not only their inputs; and it does nothing for rotations and position tests, which use
  model-space lines as well (`CollisionModel_rotate.cpp:592-599`, `:155-169`, `:1067`, `:1144`;
  `CollisionModel_contents.cpp:131-138`, `:269`): cm counts 13 failures in far rotations against 6 at the origin.
- **Double precision.** Give the collision code its own line type with six doubles (not `idPluecker` itself: idLib's
  other users need no change), for the trace work's caches and the locals of translate, rotate and contents. The
  formulas, the places where lines are formed, and the caches stay as they are. It covers translation, rotation and
  position test at once. Cost: the same number of multiplications, 4.8 KB more in the trace work. This is the one to
  write. cm's design is the fallback if double is refused for a reason I do not see.
- **exp-8 (lines from the trace's start) and its 9 flips in 1,000 long traces.** The trace's start is the wrong
  origin when the trace is long: an edge 100,000 units from the start has `vertex - start` rounded to the float step
  there (0.008 at 131,072, 0.03 at 262,144), so the edge itself is bent before any line is formed, and the products
  are as large as before. Stock is exact in just that case: a probe's edges are in its own model space, near its
  origin, and the long trace's line gains leverage from its length. The right origin is near the features compared,
  which is what cm's per-edge design says and what double makes unnecessary.
- **What stays after double.** Plane distances are float: at 120,000 units a distance is good to about 0.01, at a
  million to about 0.1 against an epsilon of 0.25. That is a limit of the map size, to be stated, not fixed here.
- **What proof the fix must bring.** (1) The far boxes at 4096, 32768, 120000: 0 translations into the box (56 and 186
  today), and each case's result equal to the same case at the origin within the coordinate step. (2) The world:
  "split" 0 (10 today), "steps" 0 (2 today). (3) Far rotations: as many failures as at the origin, case for case.
  (4) clipTraceTest's long traces: no hit turned miss or miss turned hit; ends equal within rounding. (5) At the
  origin and in alphalabs4: every case whose result moves is listed with the float product that was within its own
  error of zero; no other case moves. (6) A watertight check far out: a closed box and a concave L at 120,000 units,
  rays aimed within 0.01 of every edge and vertex from both sides, none through. (7) Cost: clipTraceTest 10000 and the
  box test timed before and after; the counters of tests made must not change at all.

### 3.5 F1 and my N-2: the ruling stands, one sentence of mine falls, the change in main is sound, and no cure at the source is better

- **What I had wrong.** In N-2 I took the "on a probe" count (12 against 36) for a difference in what is hit first.
  cm shows it is the test's own guess: `ClipTest_OnProbe` (`d3xp\physics\Clip.cpp:3635-3639`) counts a world contact as
  a probe hit when it is of the probes' material, a trace model vertex contact, and names model feature 0 and trace
  model feature 0; polygon 0 is the ceiling in one numbering and the floor in the other. 0 of 2,000 cases differ in
  result, fraction or end. The worry that the parsed model lets more through is withdrawn. Confirmed by reading:
  `AddPolygonToNode` puts each reference first (`CollisionModel_load.cpp:826-835`), `WritePolygons` writes each
  polygon once in walk order and no lists (`CollisionModel_files.cpp:125-154`), `NumberPolygons_r` numbers by walking
  the lists (`CollisionModel_load.cpp:4011-4025`).
- **The ruling stands**: one form in every session, namely what the text parses to.
- **The director's change in main, read as part of this batch** (`rbdoom-unified\neo\cm\CollisionModel_load.cpp:6444-6482`).
  Sound. The built models are set aside, the table emptied and `numModelsHashed` set to 0 (the corrected `FindModel`
  at `:6178` clears the index then); `LoadCollisionModelFile( name, mapCRC, mapCRC )` accepts only the value just
  written, and every reader fills a list of its own and appends only on success
  (`CollisionModel_files.cpp:1418-1500`), so "a failed read appends nothing" is true; on failure the built models go
  back with a warning. The game is the only caller with `ignoreOldCollisionFile` false (`d3xp\Game_local.cpp:1303`),
  the compiler the only one with true (`:6562`). No `common->Error` lies on the read-back path in
  `CollisionModel_files.cpp`, so the models set aside cannot be left behind by a throw from there. Nothing to add.
- **A better cure at the source? No.** Both candidates make the two forms more alike and neither makes them equal:
  - *The parser appends at the tail.* A polygon that lies in several nodes is written once, where the walk first
    meets it. In a later node's list it then stands by its place in the file, which need not be its place in that
    node's built list. Lists agree only where no polygon is shared out of order.
  - *The writer writes in the order that parses back.* One file order would have to be the reverse of every node's
    list at once. That holds only if no two polygons stand in opposite order in two nodes, which merges and the
    `.proc` chop do not promise.
  - Either way the values still pass through `%f`: cm's own count shows one polygon filed in another leaf because a
    bound was rounded across a split plane. Equal lists would need the text to carry them, a format change.
  And either change moves every compiled map's bytes for no gain: the compiler already writes what the text parses
  to (`ModelThroughText`, `CollisionModel_files.cpp:343-358`), the game now loads what it wrote, binary caches carry
  their lists. After the change in main no session uses a built model of a map.
- **One thing F1 touches that cm's 2,000 traces did not measure:** `PointContents`' first-brush answer depends on the
  brush list's order (3.3). With one form everywhere it is at least the same in every session.
- **Worth a line in the test:** `ClipTest_OnProbe` should know a probe by `contact.entityNum`, which the contact
  holds, not by feature 0. That makes the count exact; it loosens nothing.

### 3.6 The smaller findings: worth acting on or not

| Item | Confirmed | Ruling |
|---|---|---|
| S8 `ConvertMesh`: more than 64 indices | by reading: `CollisionModel_load.cpp:3698-3708`; `SetNumPoints` refuses above 64 and leaves the count as it was (`Winding.h:268-275`, `Winding.cpp:1782-1793`), `operator[]` checks nothing (`Winding.h:219-229`), so the loop writes up to `indexes.Num()` points into a 64-point winding on the stack; `verts[index]` is unchecked too | **act now**: refuse the face with a warning that names the map primitive when it has fewer than 3 or more than `MAX_POINTS_ON_WINDING` indices or an index outside `verts`. The code is marked `// RB begin`: RBDOOM's, not this fork's and not id's. A map from a mesh exporter can hold such a face. |
| S9 `ConvertBrush` skips the last side's contents | by reading: the loop that ORs the contents runs to `GetNumSides() - 1` (`:3613-3617`) because it also makes the bounds windings; `brush->material` is the last side looked at | **act, after one count**: cm's `clipMapContentsTest` read 0 brushes because the map's primitives were gone; make it run where they exist and count on the rig's maps. 0 brushes: merge freely. More: each is a brush that lacks a content bit its last side asks for; list them first, they change those maps' collision files. |
| S-text-materials | by reading: the text form stores a polygon's material name and takes the contents from the material at parse (`CollisionModel_load.cpp:2961`); the binary forms store the contents | **do not act on the engine.** No form notices when a material's content flags change after the file was made: text polygons follow the material, text brushes keep the names written, binaries keep everything. That is stock's rule (recompile after changing a material's collision keywords) and belongs in the owner's notes, like J5. |
| S-text-placement | from cm's count | **do not act**: a polygon filed on one side of a split only is still met by any trace within 1 unit of the plane (the tree walks with `CM_BOX_EPSILON`), and after N-2 only one form is in use. |
| S10 contents without a name | by reading: 14 names (`CollisionModel_debug.cpp:60-88`), `StringFromContents` drops other bits (`:152-172`); no material keyword sets a bit without a name today | **not now.** If a content flag is ever added, the table must grow with it; one warning in `StringFromContents` for bits left over would say so at the first write. |
| S11 `CreatePolygon` keeps edge users of a refused polygon | by reading: `GetEdge` counts the user (`:2870`, `:2892`), the returns at `:2937`, `:2946` do not undo it | **do not act**: no fault shown, and undoing it changes the built model of every map that has a refused polygon. |
| `1 << 32` | by reading: `CollisionModel_translate.cpp:210`, `:228`, `:281` with `edge->bitNum = i` up to 32 (`:1106`); `CollisionModel_contents.cpp:132`, `:303`, `:397` | **do not act.** Undefined by the language; on x64 and ARM64 a variable shift takes the count modulo 32, bit 0 is free because trace model edges count from 1, and set and test agree. Only a 32-edge trace model reaches it. |
| Rotation of 360 degrees or more | `CollisionModel_rotate.cpp:1886-1915` | **do not act**: no caller turns that far in one call. |
| `BCM_MAGIC` | `CollisionModel_load.cpp:4103` | **do not act, ever**: the stock game's `.bcm` files carry that value. |
| `TouchTriggers`' list | by reading: `d3xp\Entity.cpp:5218-5262` keeps clip model pointers across `ProcessEvent`; only `this` is checked afterwards | **do not act now**: stock since 2004, and stock's own triggers defer their removal for this reason. If it is ever cured: gather entity handles, not clip model pointers. |

### 3.7 What cm left unsettled: what must be settled, and what is the test's own limit

- **The two box rotations that still miss an edge contact (3183, 4403): must be settled.** A candidate cause is named
  in 3.2 (rows E-a and E-b) with the print that confirms or refutes it. Until an edge that goes through an edge is
  stopped in one call, rotations cannot be called sound.
- **World 2718, a point that ends inside brush 1544 through a face with no polygon: the test's limit, to be shown.**
  The build removes polygons that face the void (`PolygonFromWinding` chops by the `.proc` tree). A trace that starts
  in the void can enter a brush from behind. One check settles it: `gameRenderWorld->PointInArea( start )` for that
  case; if it is -1, the test must draw its starts inside areas, and the case is closed.
- **Three rotation edge contacts 0.66 to 0.72 off the model's edge: stock's approximation, named now.**
  `CollisionBetweenEdgeBounds` (`:125-190`) asks whether the two edges cross as seen along the line of motion, at a
  moment when the trace model edge's line touches the *epsilon copy's* line. Seen that way the edges can cross while
  the touching point is off an edge (C1638: 0.93). It stops early, it does not let through. Not a bar to calling the
  system sound; a bar to calling stops exact. Tightening it (the meeting point must lie on both edges) moved many
  other results in the port, so not in this phase.
- **Rotations far from the origin: F5.** Covered by the double fix (3.4), which cm's design left out.
- **Not on cm's list and to be added to it:** rows V-a and V-b of 3.2, and the false stops of 3.1's last bullet.

### 3.8 What the property test must change before it can judge any of this

1. Start from poses the code itself stopped in (a first trace until it stops, then the judged one), not only from
   poses 0.3 or more apart. Every physics step starts there, and E-b, V-a, the 2% of fix-3 and fix-2's real cases live
   only there.
2. Judge a stop by distance: at the stop the trace model must be within 0.25 plus a tolerance of the model (exact
   box distance), and the distance must be falling. "Never comes near in the next 180 degrees" hides a stop at
   fraction 0.
3. Turn about axes outside the body as well as through it, and print which branch made each stop.

### 3.9 The port's counts, all variants (final)

(table follows when the runs end; files `judge\rot_exp2_*_final.txt`)

## Part 4. The skinning agent's findings and its six fixes (batch 3)

Line numbers are those of `rbdoom-u7-ref\neo`. Read: `phase7\sk\answer.md` whole (710 lines, both parts), the six
diffs, and every place cited below in the source. Nothing was built or started by me.

### 4.0 The rulings in one table

| Finding | Fix | Defect in the source | Ruling | In one line |
|---|---|---|---|---|
| F1 anim of another joint count is decoded | fix-1 | confirmed | **act now** | closes the one decode stock left unguarded; it refuses nothing at load, by design, and that is right (4.2) |
| F2 `r_useGPUSkinning` switched under a kept snapshot | fix-5 | confirmed | **act now** | covers every reader of a snapshot's vertices; I found no way past it (4.2) |
| F3 synced clips of other frame rates | fix-1 | confirmed | **act now** | conforming content gets the same frames as before |
| F4 `setSyncedAnimWeight` clip number 3 | fix-2 | confirmed | **act now** | one comparison |
| F5 frame rate 0 | fix-3 | confirmed | **act now** | text only; the glTF path already clamps |
| F6 weights past the list | fix-3 | confirmed | **act now** | stock models never pass this parser (binaries only) |
| F7 time times frame rate in 32 bits | fix-4 | confirmed | **act now** | four lines, same result for every time that did not overflow |
| F8 glTF rest pose not the bind pose | fix-6 | confirmed, and checked by my own arithmetic | **do not merge as written** | it breaks every skin whose joints sit under a scaled node, which works today; the corrected form is one product (4.1) |
| F9 binding sets by joint offset | none | confirmed by reading | **the owner's call; not in this phase by default** | the proposed shape is the sound one (4.3) |
| M1 `setFrame 1` shows the base frame | (in sk's tree) | confirmed | **act after the count sk has started** | moves shipped poses by at most 0.0003 |
| M2 joint handle `>` for `>=` | (in sk's tree) | confirmed | **act** | two characters |
| M3 more than four weights dropped silently | (in sk's tree) | confirmed | **act** (the warning) | tells the author; changes no data |
| M4 glTF joint scale dropped silently | (in sk's tree) | confirmed | **act** (the warning) | and it is the key to 4.1 |
| M5 `AF_CreateMesh` unrounded joints | (in sk's tree) | confirmed; the function has no caller | **no effect today**; take it with M2 to M4 or leave it |
| R1 focus loss pauses the game | - | confirmed, and it is not the only thing focus changes | **a wider guard than the one planned** (4.5) |

None of the six diffs touches a saved game or a network message. fix-6 raises the `.bglb` cache version (4.1).

### 4.1 fix-6 must not go in as written: it breaks every skinned glTF whose joints carry a scale. NEW (in the fix). Confirmed by arithmetic on the diff's own formulas; not run in the engine.

- **The defect it is for (F8) is real.** The engine bakes each vertex with the weighted sum of `G x rest_k x IBM_k`
  (`renderer\Model_gltf.cpp:1966`, `:1254-1266`) and then skins it from the rest pose with the rigid inverse of the rest
  pose (`:1865`, `:1881-1882`). That is a blend applied to a blend; it equals the specification's one blend only when
  `rest_k x IBM_k` is the same matrix for every joint of the vertex. My check (`judge\gltf_skin_check.py`, the
  formulas in double, two joints, 200 vertices, a model 47 units tall): rest pose = bind pose 0.0000 off the
  specification; one joint turned 30 degrees in the rest pose 1.41 units off when animated. sk measured 0.81 in the
  engine on its fixture.
- **What fix-6 does.** For a joint a skin names it sets the inverted default pose to `S x IBM_j x G^-1`, with `S` the
  import scale, and takes that skin's vertices as stored (`G x v`). Skinning becomes `sum w_j x A_j x S x IBM_j x v`,
  `A_j` the engine's joint matrix.
- **Where that is wrong.** `A_j` is `OrthonormalizeToRigidJointMat( G x W_j )` (`:305-342`, used at `:1865` and for
  every anim frame at `:3155`): the joint's world matrix with every scale taken out of its rotation. `G x W_j` equals
  `A_j x ( scale of that joint's world matrix x S )`, not `A_j x S`. A joint under a node scaled by `a` has world
  scale `a`, and its inverse bind matrix holds `1 / a`. The old code never needed to know: the whole of
  `G x rest_k x IBM_k`, scale included, went into the baked vertex. fix-6 moves the bind out of the vertex and into
  the joint and takes only `S` with it; the factor `a` is lost.
- **Proof (`judge\gltf_skin_check.txt`).** Same two joints, placed under a node scaled 0.01 (an armature object
  scaled 0.01 is what an imported FBX or SMD character usually has), rest pose = bind pose:

  | form | animated pose, off the specification | rest pose |
  |---|---|---|
  | old (ref) | 0.0000 | 0.0000 |
  | fix-6 | 4,557.7 units | 4,786.7 units |
  | the corrected form below | 0.0000 | 0.0000 |

  With the node scaled 2: fix-6 is 23 units off. So a model that is right today, at rest and animated, comes out a
  hundred times too large about its joints. sk's fixtures and `riggedsimple.glb` have no scaled node above a joint
  (`sk_gltf_a`'s `sk_side` scales in the animation, not in the bind), which is why its checks passed.
- **The corrected form.** Keep what the function already has. For a joint `j` that a skin names directly, first
  naming `( u, s )`:

      inverted[j] = oldInverted[j] x oldSkinBindDoom[u][s] x G^-1

  with `oldInverted[j]` the rigid inverse of the rest pose (`:1881-1882`) and `oldSkinBindDoom[u][s] = G x jWorld x ibm`
  (`:1966`), both taken before they are overwritten. No `importScale`. And for every skin joint `( u, s )` mapped to
  engine joint `j`, named directly or mapped to an ancestor:

      skinBindDoom[u][s] = inverted[j]^-1 x oldInverted[j] x oldSkinBindDoom[u][s]

  For the first skin naming a joint this is `G`, for a later skin `G x IBM_first^-1 x IBM` (both as in fix-6), and
  for a joint mapped to an ancestor (the `-keepjoints` case, `:1922-1937`, which fix-6 leaves baked the old way against
  a joint whose binding it has just changed) it is what keeps the vertex where it was.
  What this form guarantees, by construction: **at the rest pose every vertex of every file is exactly where the old
  code put it**, whatever scales, options or skins the file has; animated, a vertex of the first skin follows the
  specification exactly when joint scales do not change during the animation (M4's limit, unchanged). For unscaled
  joints it is fix-6 to the last bit of the algebra.
- **What a fix here must prove before it goes in.** sk's two fixtures again; a third with the skeleton under a node
  scaled 0.01 and one scaled 2, rest = bind and rest turned (0.0000 at rest for all four, within the 8-bit weights
  animated); one with `-keepjoints` dropping a weighted joint; `riggedsimple` unchanged; CPU against GPU skinning
  pictures for the scaled fixture (the inverted pose's rotation part must stay unscaled, or CPU-skinned normals go
  wrong: with the corrected form it does for uniform scales).
- **The cache.** `GLMB_VERSION` goes from 108 to 109 and is the low byte of `GLMB_MAGIC` (`:52-53`), which
  `LoadBinaryModel` compares after the static part (`:2197-2203`): a cache of the other version is purged and refused,
  in both directions (a new exe with an old cache, an old exe with a new one). Where the `.glb` source is present the
  model is built again and the cache rewritten. Where only caches are shipped, the model becomes the default model:
  a packed build needs its `.bglb` files made again with the exe that reads them. The anim caches
  (`.g2.bMD5anim`) do not depend on the inverted pose and need no new version: confirmed by reading `:3148-3172`
  (joint world matrices and the rest pose only).
- **Who else reads the inverted pose.** `TransformJointsFast` (`:3726`) and the ray-traced pass for LOD siblings
  (`Passes\SsrRtPass.cpp:2263-2270`); both multiply by it and assume nothing about it. `maxJointVertDist` is changed
  by the diff itself to the vertex's distance in the joint's bind space, which is right in either form.

### 4.2 The other fixes, each read as a reviewer who expects a fault

**fix-1 (F1 and F3). Act now. Confirmed by reading.**
- The defect: `idMD5Anim::CheckModelHierarchy` (`d3xp\anim\Anim.cpp:1283-1324`) warns on another joint count in a
  development build and returns without a word in production mode; `ParseAnim` takes the clip either way
  (`Anim_Blend.cpp:3572`, called for every clip, synced or not, md5 or made from a glTF). The decode
  (`Anim.cpp:1164-1196`) sizes its two stack arrays by the anim's joints (`:1182-1183`) and writes them at the model's
  joint numbers (`:1098-1110`), and copies the anim's whole base frame into the caller's frame (`:1167`, `:1264`).
- Stock guards two of its three decodes with "different # of joints": `FinishAFPose` (`Anim_Blend.cpp:5366-5370`) and
  `ANIM_CreateAnimFrame` (`:6560-6569`). The third, `idAnimBlend::BlendAnim` (`:2642-2816`), relies on the check of
  clip 0 when a blend starts (`:2099`, `:2149`, `:2196`), which a synced clip and a `reloadanims` both get past.
  fix-1 puts the same guard there. A grep of `GetInterpolatedFrame(` and `GetSingleFrame(` over `neo` finds no fourth
  caller.
- **The director's question: does it refuse every anim that does not fit, at load, md5 and glTF, synced or not?** It
  refuses nothing at load. It makes the one unguarded decode skip a clip whose joint count is not the frame's:
  clip 0 (`return false`, the blend adds nothing) and each synced clip alone. That covers md5 and glTF anims alike
  (both are `idMD5Anim` by then) and a clip reloaded under a playing blend, which no check at load could cover. For
  memory safety the joint count is the whole condition: with equal counts every index the decode uses is the
  anim's own. Names and parents are compared at load as before; the loop now stops at the shorter list, which removes
  the read past the model's joints (the crash at load sk shows for an anim with one joint more).
- **Should the load refuse as well?** Not in this change. Doom 3 of 2004 did (an Error); the BFG code made it a
  warning on purpose, and an Error there drops the whole map for a clip that after fix-1 merely does not play. No
  stock asset loaded by the rig trips the warning: in 334 logs of this phase it appears only for sk's fixtures
  (`grep` over `phase7\logs\run-*.log`). Whether any model def of the whole game does is not known (defs are parsed on
  demand); a run that parses every def would say. The owner's call, after that count.
- What it leaves, to be known: (1) a skipped synced clip still moves the body: `BlendOrigin` and `BlendDelta`
  (`:2823-2870`, `:2882`) take every clip by weight, from joint 0, which is safe for any count. (2) A skipped synced
  clip is silent in production mode and at play time; `SetSyncedAnimWeight` (`:2062`) is where a script hands it a
  weight and could warn once. (3) The guard trusts the anim's own three counts to agree (`numJoints`,
  `jointInfo.Num()`, `baseFrame.Num()`); the text parser makes them agree (`Anim.cpp:457-458`, `:508-509`), the binary reader
  reads each from the file (`:642`, `:655-656`, `:677-678`). sk's cache work (its part 2) is where that belongs.
- F3: each synced clip now turns the shared time into its own frames. For clips of one frame count and rate, which is
  every stock alias, `ConvertTimeToFrame` gives what clip 0's gave: no pose changes (sk's `animParityTest` digest is
  unchanged). The single-frame clamp `Min( frame, NumFrames() ) - 1` is right for any clip with a frame, and both
  loaders refuse a clip without one (`Anim.cpp:427`, and fix-3's line in `LoadBinary`).

**fix-2 (F4). Act now. Confirmed by reading.** `Anim_Blend.cpp:2070`: `num > anim->NumAnims()` lets `num ==
NumAnims()` write `animWeights[ num ]`; with three clips that is the array's end and the two shorts after it. `>=` is
the whole cure. Saves are unaffected (the blend's layout does not change).

**fix-3 (F5 and F6). Act now. Confirmed by reading.**
- F5: `Anim.cpp:443` refuses a negative frame rate only; `:596` divides by it. The diff refuses 0 too, and makes
  `LoadBinary` hand a file with a frame rate, frame count or joint count below 1 back to the text. One correction to
  sk's record: `ConvertTimeToFrame` (`:853-874`) multiplies by the frame rate, it does not divide; the division is at
  `:596` alone. A glTF anim cannot bring a 0 in: its rate is clamped to 1 (`Model_gltf.cpp:2968-2981`).
- F6: `Model_md5.cpp:164-173` errors only on a count of 0; `:209-212` only warns when vertices name weights past the
  list; `:245-254` then reads them. The diff makes all three errors with the file and line. With first weight at
  least 0, count at least 1 and first plus count at most `numweights`, every read at `:250-252` is inside the list.
  What stock content rests on it: none. The stock game's md5 meshes come from `.bmd5mesh` binaries (sk counts no
  `.md5mesh` text in `_common.resources`), so this parser runs only on the owner's own files.

**fix-4 (F7). Act now. Confirmed by reading.** `Anim.cpp:853`: `time * frameRate` in 32 bits. The diff does the
product and the frame number in 64 bits; the remainder taken for `backlerp` is below 1,000 and exact in a float.
Same frames for every time that did not overflow. It is rare (24.9 hours without a load), and it is four lines.

**fix-5 (F2). Act now. Confirmed by reading.**
- The defect: a kept snapshot holds bind-pose vertices or posed ones by the cvar's value when it was built
  (`Model_md5.cpp:544-565`), and every reader asks the cvar again (`tr_frontend_addmodels.cpp:308` and 14 more
  places); `R_EntityDefDynamicModel` builds a snapshot again only on a new pose (`:193-199`).
- **The director's question: every way the mode can change while the pose stands still?** The mode is one cvar, read
  only by front-end code (a grep of `r_useGPUSkinning` finds no reader in the back end), and it changes between
  frames. So the question is whether every reader of a kept snapshot's *vertices* comes through the function the
  diff changes. A grep of `->dynamicModel` and `R_EntityDefDynamicModel(` over `renderer` says yes: the model pass
  (`tr_frontend_addmodels.cpp:795`), the occlusion pass (`tr_frontend_masked_occlusion_culling.cpp:432`), both traces
  (`RenderWorld.cpp:1973`, `:2135`: bullets against combat models), the debug and verify tools. The one reader that
  takes `def->dynamicModel` directly, the ray-traced pass (`Passes\SsrRtPass.cpp:1937`, `:2236`), uses only the
  snapshot's `jointsInverted`, which is built in both modes (`Model_md5.cpp:1418-1430`). The LOD siblings are built
  once every frame they are used (`tr_frontend_addmodels.cpp:855-860`). Interaction surfaces go with
  `R_ClearEntityDefDynamicModel` (`:80-83`). I found no way past it.
- The new field is written where `dynamicModel` is, by the one job that owns the entity that frame.

### 4.3 F9: the proposal's shape is the sound one; whether to build it now is the owner's call

- **Confirmed by reading.** A skinned layout's set 0 holds the joint buffer with a range that starts at this draw's
  offset (`NVRHI\RenderBackend_NVRHI.cpp:1026-1042`; 16 sites of `StructuredBuffer_SRV( 11, ...)`), the offset is
  where the frame's allocator put the model (`tr_frontend_addmodels.cpp:318-322`, `VertexCache.cpp:1488-1498`, in
  steps of the uniform-buffer alignment), and a set is found again only by layout and description
  (`BindingCache.cpp`, `FindIndex`), kept 600 frames, 64 entries looked at a frame. A D3D12 set holds a whole
  description, 128 items of 32 bytes (`extern\nvrhi\include\nvrhi\nvrhi.h:77`, `:2294`, `:2297`;
  `src\d3d12\d3d12-backend.h:608`). sk's counts are its own runs; I did not run them.
- **Is it a fault of today's game?** No: 0.03 new sets a frame in the 72-monster fight. It is a limit of the design
  that shows at some hundreds of animated models of several kinds (70,922 sets held, at least 291 MB).
- **The shape (one set per layout and joint buffer, the model's first joint passed with the draw).** Sound, and the
  only one that removes the cause: no set then depends on where a model's joints lie. What goes with it:
  - the first joint travels as one more render parameter in the parameter block each skinned layout already uploads.
    Layouts on push constants grow by 16 bytes; `pcEnabled` is computed from the size (`RenderProgs.cpp:455`), so a
    layout that no longer fits falls back to its constant buffer by itself. Several skinned layouts are off push
    constants already (`:481-509`).
  - every vertex shader that reads `matrices[]` adds it to the index (19 files under `shaders\` by my grep; sk
    counts 25 programs), on both APIs; the debug shaders `lightgrid.vs` and `octahedron.vs` declare the buffer too.
  - four buffers can be bound: the three frame buffers and the static joint buffer
    (`RenderBackend_NVRHI.cpp:714-717`).
  - shadow passes and overlays need nothing of their own: they draw with the same handle
    (`ModelOverlay.cpp:706`: an overlay's triangles name the model's own snapshot, so `R_SetupDrawSurfJoints` gives them
    its joint handle).
  - previous-frame joints: nothing uses them today (motion vectors are camera-only, by sk's reading of
    `motionBlur.ps.hlsl`). If a pass ever does, this shape is what it needs: last frame's buffer is still alive
    (three rotate) and only a second index per entity has to be kept.
  - ray-traced reflections skin from their own copy of the joints (`Passes\SsrRtPass.cpp:2296-2298`) on both APIs:
    untouched.
  - the 256-byte step of a model's joints stays as it is: it is a multiple of one `float4`, which is all the index
    needs. `BufferObject_NVRHI.cpp:928` asserts that step; leave it.
- **If it is built, what it must prove.** DX12 pictures of the frozen zombie and of the 300-model scene bit for bit
  as before (two DX12 runs are bit-equal by sk's table); Vulkan within its own run-to-run difference; `skinCensus`:
  0 new sets a frame once the scene stands and a held count that does not grow with the crowd; every pass drawn once
  with a skinned model in it (depth, G-buffer, each light type's shadow, interactions, translucent, refract, fog and
  blend lights, SSR twin, overlays, a weapon, a mirror, the x-ray view, a GUI model).
- **Ruling.** Not in this phase unless the owner wants crowds of hundreds soon: it changes every skinned draw on both
  APIs for a limit today's scenes do not reach. If the owner wants it, it is this shape and no half measure (a
  steadier allocation order only lowers the steady rate, not the growth while the crowd changes).

### 4.4 The minor items

- **M1** (`Anim.cpp:1266-1270`, confirmed): frame 0 is never decoded, the base frame stands in for it. Right to
  decode it. It also feeds the ragdoll's base pose (`Anim_Blend.cpp:5373`). In shipped anims the two differ by at most
  0.000306 (sk), so poses move by that. Act after sk's count of af_pose anims over every model def says how many
  differ and by how much; the owner's own exporter is the reason to do it.
- **M2** (`Anim_Blend.cpp:4239`, `:4260`, confirmed): `>` for `>=`. Act.
- **M3** (`Model_md5.cpp:290-291`, confirmed: two statics counted and never printed): a warning per mesh. Act.
- **M4** (`Model_gltf.cpp:305-342`, confirmed): a warning for a scaled rest pose or frame. Act; and the same rest
  scale is what 4.1 turns on, so the warning should say whether the scale is uniform (harmless once 4.1 is right)
  or not.
- **M5** (`AFEntity.cpp:3443`, confirmed): the allocation breaks the rule at `RenderWorld.h:111`, but `AF_CreateMesh`
  has no caller (sk, part 2). No effect today.

### 4.5 R1: the planned cvar stops one of three things that follow the focus

- **Confirmed.** `sys\win32\win_wndproc.cpp:295-299`, on `WM_ACTIVATE`: the sound is muted, `com_pause` is set to
  "not active", `com_activeApp` likewise. `com_pause` stops the tics in single player
  (`framework\common_frame.cpp:1291-1294`).
- **What the planned cvar leaves.** `com_activeApp 0` alone changes the run as well: the engine drops to 15 tics a
  second (`common_frame.cpp:1350-1355`, "slow down engine in background"), frame pacing is switched off (`:1320`),
  the mouse is not grabbed and game pads are not polled (`win_input.cpp:453`, `:1001`). A run that lost the focus with pausing off would tick at
  15 Hz with the sound muted: every count "a frame", every timing and every sound test would be taken at another
  rate than the one meant. sk's `heavy3` run (un-paused by hand while other games had the focus) is such a run.
- **The guard I would build.** One cvar, default as today, that makes `WM_ACTIVATE` leave all three alone
  (`SetMute`, `com_pause`, `com_activeApp`): the game then runs in the background exactly as in front, input apart.
  `rigrun.py` sets it for every run, so no cfg can forget it.
- **And a tripwire, because a cvar can be forgotten or a build can lack it.** At `quit` (or in each census command)
  print how many frames of the run had `com_pause` set or `com_activeApp` clear, and how many tics ran. A census taken
  on a frozen or a 15 Hz game then says so in its own log, which is how sk found this one ("0 poses built").
- Earlier censuses of this and earlier phases that counted game work per frame are worth one look for runs whose
  tic count stood still or ran at 15 a second; I did not audit them.

### 4.6 Not read, not run, not proven (batch 3)

- Nothing was run. fix-6's fault is shown by arithmetic on its formulas (`judge\gltf_skin_check.py`), not by a
  fixture in the engine; the corrected form likewise.
- sk's part 2 (damaged caches, the trailer, the Vulkan checks) was read as a record and is not ruled on here: it was
  open when I read it.
- F9's counts and memory are sk's; I confirmed the mechanism and the sizes of the types.
- Whether any model def of the whole game has an anim of another joint count than its model (4.2).
- `reloadanims` with more frames than before under a playing blend (frame commands are sized at def parse): seen in
  passing, not followed.

## Scripts and files of mine (all in `phase7\judge\`, all read-only towards everything else)

| File | What it does | Result |
|---|---|---|
| `sim_findmodel.py` | `idHashIndex`, `FindModel` and the roll-back, line for line | J1: 100 of 103 lookups wrong; with the correction 0 |
| `res_toc.py`, `res_pairs.py` | read a `.resources` table and the names stored in its collision caches | 248 caches in six archives, names all match; no base with two sources there |
| `bcm_crc.py` | the map checksum in the stock `.bcm` and in loose collision files | stock alphalabs4: 0xb7606677, equal to the fork's plain value |
| `pe_stack.py` | an exe's stack reserve and its largest frames, named from the `.map` | reserve 1,048,576; `WriteResourcePacks` 1,312,064; `idRenderProgManager::Init` 747,704 |
| `def_models.py` | meshes named by defs, and which of them no def uses for collision | at most 84 of 1,107 |
| `text_float.py` | does a float survive the text `.cm` | yes from 0.00098 up; mostly not below |
| `asan_locate.py`, `gtao_asan_disasm.txt`, `gtao_release_disasm.txt` | the reported call site in the sanitizer exe; both builds' code for `GtaoPass.cpp:221` | N-7 |

## Not read, not run, not proven

- Nothing was run in the game: J1 by simulation, J2 by reading and by the stored checksums, J6 by the exe's prologue. Each has its check written out above.
- N-2's one cause: narrowed (not float rounding on the director's test map), not named.
- Whether upstream RBDOOM's own build sets a stack size (the stock values are in a stock comment, see J6; no upstream tree here).
- `CollisionModel_translate.cpp`, `_rotate.cpp`, `_contents.cpp`: not read; nothing in the diff touches them.
- The other 457 sanitizer sites were not disassembled one by one; one site in both builds, the rest by the same source pattern.
- `rbdmap`'s exe was not scanned for large frames (none in `phase7\bin`).
- Whether any def of the owner's reaches `LoadModel` before the collision map is loaded (J3).
- The stock archives beyond the six in the rig.
- The trees of `cm`, `sk` and `dx`: not looked at; their findings come later.
