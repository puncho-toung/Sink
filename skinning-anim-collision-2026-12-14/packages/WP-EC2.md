# `WP-EC2` — Engine Stops Building Collision: Console `dmap` Scope, Load Refusal, and Kit Migration

**Track:** 7 (Editor-Owned Compile; drafted as cluster E)  
**Priority / Order:** **2nd in Cluster E** (after `WP-EC1` so mappers already have the editor compile workflow; recommended **after `WP-CQ6`** to avoid touching the same `cm/` writer lines twice, see Section 6)  
**Primary Owners:** `rbdoom-j91m/neo/tools/compilers/dmap/dmap.cpp`, `neo/cm/CollisionModel_load.cpp`, `neo/cm/CollisionModel_files.cpp`, `neo/cm/CollisionModel.h`, `neo/framework/Common_load.cpp`, `TrenchBroom-lf/app/TrenchBroom/resources/games/Doom3BFG/CompilationProfiles.cfg`, plus affected test scripts under `TOOLS/` and `plans/`

---

## 1. Purpose

Implement the user ruling (`review/design2/RULINGS.md:30-33`): *"dmap called from within the engine's console can only recompile existing data/half bake data unrelated to collision, and works there only for debugging. Collision/anything related to collision compiling from within the engine gets commented out, and note telling the user where to compile (in the editor)."* Standalone `rbdmap` continues building `.cm` from the same source tree via `DMAP`.

---

## 2. Every Engine Collision-Build / Write Route Today

| # | Route & Exact Source Lines | Today (`RBDoom3BFG`) | After `WP-EC2` (`!defined( DMAP )`) |
|---|---|---|---|
| 1 | **Console `dmap` collision step:** `dmap.cpp:879-899` (`if( !noCM )`, `:881`: `#if !defined( DMAP )`, `:883`: `cmdSystem->BufferCommandText( CMD_EXEC_NOW, "disconnect" );`, `:892`: `failed = !CM_CompileMap( dmapGlobals.dmapFile ); //puncho - TC1`) **and startup delete** `dmap.cpp:773-778` (`generated = va( "generated/%s.bcm", dmapGlobals.mapFileBase );`, `fileSystem->RemoveFile( generated.c_str() );`, `idStr::snPrintf( path, sizeof( path ), "%s.cm", dmapGlobals.mapFileBase );`, `fileSystem->RemoveFile( path );`) | Deletes old `.bcm` and `.cm` at startup, disconnects active game, builds collision from `dmapFile`, writes `<map>.cm`. | Both `:773-778` and `:879-899` guarded by `#if defined( DMAP )`. Engine `dmap` **never deletes** `.cm`/`.bcm` and never calls `CM_CompileMap`; if `!noCM`, prints the editor-compile note (Section 4) and continues remaining debug steps. |
| 2 | **Map load silent rebuild:** `Game_local.cpp:1295` (`collisionModelManager->LoadMap( mapFile, false );`) -> `CollisionModel_load.cpp:5234-5303` (`LoadMap` -> `LoadMapChecked`) -> `BuildModels` (`:5085-5166`, `:5094`: `if( ignoreOldCollisionFile \|\| !LoadCollisionModelFile( mapFile->GetName(), mapFile->GetGeometryCRC() ) )`, `:5103`: `CM_FoldedTerrainMap`, `:5130`: `CollisionModelForMapEntity`, `:5161`: `written = WriteCollisionModelsToFile( mapFile->GetName(), 0, numModels, mapFile->GetGeometryCRC() );`) | On missing or CRC-mismatched `.cm`, folds terrain, builds every entity's collision model in memory, and writes `<map>.cm` silently. | Rebuild body (`:5096-5165`) guarded by `#if defined( DMAP )`. In `#else` (engine), releases partial setup (`loaded = true; FreeMap();` matching `:5110-5112`) and calls `common->Error(...)` with the missing/stale note (Section 3). |
| 3 | **Entity export helper:** `CollisionModel_files.cpp:314-366` (`bool idCollisionModelManagerLocal::WriteCollisionModelForMapEntity( const idMapEntity* mapEnt, const char* filename, const bool testTraceModel )`, declared `CollisionModel.h:185`) | Builds collision for one `idMapEntity` and writes `<filename>.cm`. No callers found in `index-compile.txt` E7 (legacy Radiant export hook). | Body guarded by `#if defined( DMAP )`; in `#else` (engine), prints `"WriteCollisionModelForMapEntity is disabled in the engine; compile collision in TrenchBroom (Run -> Compile Map...) or with rbdmap.\n"` and returns `false`. |
| 4 | **Standalone render-model collision (STAYS):** `CollisionModel_load.cpp:5447-5543` (`LoadModel`: `:5504`: `if( LoadCollisionModelFile( modelName, 0 ) )`, `:5534`: `models[ numModels ] = LoadRenderModel( modelName );`, `:5510`: `WriteBinaryModel( cm, generatedFileName, sourceTimeStamp );`) | Converts standalone render assets (`.ase`/`.lwo`/`.glb`/`.gltf`/`.obj`) or prop `.cm` files and caches `generated/collision/<model>.bcmodel`. | **Unchanged.** This is runtime asset loading/caching of standalone models, not map collision compiling; it stays active in the engine. |
| 5 | **Legacy ASCII `.cm` read cache (STAYS until `WP-CQ6`):** `CollisionModel_files.cpp:794-804` (`idFile* outputFile = fileSystem->OpenFileWrite( generatedFileName, "fs_basepath" );`) | Transcodes an already-compiled ASCII `<map>.cm` into `generated/<map>.bcm` on read. | **Unchanged by `WP-EC2`** (does not compile from `.map`); superseded by direct binary `.cm` in `WP-CQ6`. |

---

## 3. Map Load Without a Valid Collision File

### Missing vs Stale `.cm` and Exact Note Text
`LoadCollisionModelFile` (`CollisionModel_files.cpp:655-856`) currently returns a plain `bool`, returning `false` both when `<map>.cm` does not exist (`:756-759`: `if( !src->IsLoaded() )`) and when the file CRC differs from `mapFile->GetGeometryCRC()` (`:703`: `crc == mapFileCRC`, `:784-788`: `if( mapFileCRC && crc != mapFileCRC ) { common->Printf( "%s is out of date\n", fileName.c_str() ); ... }`). Extend it with an optional out-parameter **`cmLoadFailReason_t`** (**proposed**: `CM_LOAD_OK`, `CM_LOAD_MISSING`, `CM_LOAD_CRC_MISMATCH`, `CM_LOAD_CORRUPT`, plus `foundCRC`) so the engine emits an actionable error:

- **Missing `.cm` (proposed exact note):**  
  `"Cannot load '%s': collision file '%s.cm' is missing. Map collision compiling is disabled in the engine; compile the map in TrenchBroom (Run -> Compile Map...) or with rbdmap."`
- **Stale `.cm` / CRC mismatch (proposed exact note):**  
  `"Cannot load '%s': collision file '%s.cm' is out of date (file CRC 0x%08x != map CRC 0x%08x). Map collision compiling is disabled in the engine; recompile the map in TrenchBroom (Run -> Compile Map...) or with rbdmap."`
- **Corrupt / version-mismatch `.cm` (proposed exact note):**  
  `"Cannot load '%s': collision file '%s.cm' is invalid or unreadable. Recompile the map in TrenchBroom (Run -> Compile Map...) or with rbdmap."`

### Runtime Unwind and Mapper Workflow on Stale `.cm`
- **No crash, no leaked tables:** Before calling `common->Error(...)`, `BuildModels` runs `loaded = true; FreeMap();` (the exact cleanup proven at `CollisionModel_load.cpp:5110-5112`: `loaded = true; FreeMap(); common->Error(...);`) so the model table, hash, and trace model allocated by `LoadMapChecked` (`:5277-5286`) are released cleanly. `Common_frame.cpp:1723-1764` catches `idException`, deletes `loadGUI`, clears `mapSpawnData`, calls `LeaveGame()` (`:1759`), and opens the console (`:1762`) displaying the note.
- **How the mapper meets a stale file:** Editing a brush/patch in TrenchBroom changes `mapFile->GetGeometryCRC()`. Running `devmap <map>` in the engine without compiling first drops cleanly to the console with the stale-CRC note above. The mapper runs `Run -> Compile Map...` (or `Re-run compilation...`, `WP-EC1`), which invokes `rbdmap` to write a matching `.cm`, and then reloads the map.
- **`ignoreOldCollisionFile` caller audit (`index-compile.txt` E6/E7):** Only **two** callers exist in the tree:
  1. `Game_local.cpp:1295`: `collisionModelManager->LoadMap( mapFile, false );` (passes `false`).
  2. `CollisionModel_load.cpp:5241` inside `CM_CompileMap`: `const bool written = collisionModelManagerLocal.LoadMapChecked( mapFile, true );` (passes `true`; called only from `dmap.cpp:892`). In `!defined( DMAP )`, `CM_CompileMap` is compiled out and `ignoreOldCollisionFile` is always `false`.

---

## 4. What Console `dmap` Still Does & Keeping `rbdmap` Building Collision

### Remaining In-Engine Console `dmap` Capabilities (Debugging Only)
- **Geometry / visibility `.proc` recompilation (`dmap.cpp:545-735`):** `noOpt`, `noTjunc`, `noFlood`, `lightCarve`, `noLightCarve`, `noCarve`, `noMerge`, `altsplit`, `noCurves`, `noModels`, `noClipSides`, `chunkGrid <0|128|256|512|1024>`, `blockSize <x> <y> <z>`, `glview`/`debug`, `obj`, `asciiTree`, `v`/`verbose`, `verboseentities`, `draw`.
- **Acoustics (`dmap.cpp:699-716, 824-854, 911-927`):** Stage A `.sndmesh` (`default`, `noAcoustic`, `noAcousticBake`, `acousticFast`, `dmap_acousticVerbose`, `dmap_acousticDump`) and Stage B `.sndbake` (`BakeAcoustics`, `:920`, plus standalone `bakeAcoustics [fast] <map>`, `acoustic_bake.cpp:2561`).
- **When asked for collision (i.e. `!noCM`):** Engine `dmap` does **not** delete `.cm`/`.bcm` and prints (**proposed**):  
  `"dmap: collision (.cm) compiling is disabled in the engine; compile collision in TrenchBroom (Run -> Compile Map...) or with rbdmap. Existing .cm left untouched.\n"`  
  (If the `.map` geometry did not change, the untouched `.cm` keeps matching CRC; if `.map` geometry changed, loading the map cleanly prints Section 3's stale-CRC note. See Owner Decision 2.)
- **AAS independence from `.cm`:** `idAASBuild::Build` (`AASBuild.cpp:1070-1396`) parses the `.map` directly (`:1105`: `if( !mapFile->Parse( name ) )`), reads map brushes (`:1145`), and clips against `.proc` (`:1159`); `WP-CQ6.md:116` independently confirms zero `.cm` file dependency (`CM_TerrainMaterialTest` at `AASBuild.cpp:1100` only inspects material surface flags). Whether the engine console keeps `runAAS` / `runAASDir` / `runReach` (`Common.cpp:1786-1788`) is listed in **Owner Decision 1**.

### Keeping `rbdmap` Building Collision Without Diverging Copies
`neo/tools/compilers/CMakeLists.txt:2` defines `add_definitions(-DDMAP -D__DOOM_DLL__)` and compiles the shared `dmap/*.cpp`, `aas/*.cpp`, and `cm/*.cpp` (`:15,27,30`) into `rbdmap`. The engine binary compiles those exact same files **without** `DMAP` (`dmap.cpp:505,518,881,919`). Literal `//` comments would break `rbdmap` or force duplicated source files. Instead, `WP-EC2` compiles out engine-side collision building with `#if defined( DMAP ) ... #else /* disabled in engine; print note */ #endif` at:
- `dmap.cpp:773-778` (skip deleting `.bcm`/`.cm` in engine),
- `dmap.cpp:879-899` (skip `CM_CompileMap` and print note in engine),
- `CollisionModel_load.cpp:5030-5082, 5096-5165, 5239-5244` (`CM_FoldedTerrainMap`, `BuildModels` rebuild branch, `CM_CompileMap`),
- `CollisionModel_files.cpp:260-366` (`WriteCollisionModelsToFile`, `WriteCollisionModelForMapEntity`).

`LoadRenderModel`, `SetupHash`, `PolygonFromWinding`, and `LoadCollisionModelFile` remain compiled in both targets so standalone render-model collision and `.cm` loading keep working identically.

---

## 5. Everything That Breaks, and Its Replacement

### Sampled Scripts from `index-compile.txt` E14 (15 scripts across 12 folders; plus `s1/run_s1.sh` and `s1/s1drive.py` read for context)

| Script | Exact Invoking Line | Uses | Status & Replacement |
|---|---|---|---|
| `TOOLS/aiharness/bench.py` | `:383`: `return cmd + [ "+dmap", mapname, "+runAAS", mapname, "+quit" ]` | Engine `+dmap` | **Breaks.** Change `--compile` mode to launch `rbdmap -nogui +set fs_basepath <basepath> <mapname>` (builds `.proc`, `.cm`, AAS in one run). |
| `TOOLS/lit-preview/capture_fixtures.py` | `:469`: `f"dmap noCM noAAS {MAP}"`, `:473`: `f"map {MAP}"` | Engine `dmap noCM` + `map` | **Breaks subtly!** Even with `noCM`, `map lp1b_geometry` (`:473`) relied on `LoadMap` auto-building `.cm`. Pre-run `rbdmap -nogui noAAS lp1b_geometry` in sandbox before `RBDoom3BFG` (or run `rbdmap` then `RBDoom3BFG`). |
| `TOOLS/lit-preview/parity.py` | `:26,32` (dmaps staged maps in engine shot/bake processes) | Engine `dmap` | **Breaks.** Run `rbdmap -nogui` on staged fixture maps before launching `RBDoom3BFG` for shots and `bakeEnvironmentProbes`. |
| `plans/map-graph/gates-2b/gates/gproc.sh` | `:60`: `run_send "$RD" "$lb" "dmap maps/s2b0proc/$m.map; ..."` | Engine FIFO `dmap` | **Breaks** for tip binary. Switch tip compile to `rbdmap -nogui` (old base lacks `rbdmap` per `:14`; compare tip `rbdmap` against frozen baseline). |
| `plans/map-graph/gates-2b/gates/p04a.py` | `:180`: `['+set', 'dmap_phaseTimes', '1', '+dmap'] + ... + [m, '+quit']` | Engine `+dmap` | **Breaks.** Replace `do_compile` engine call with `rbdmap -nogui +set fs_basepath ... +set dmap_phaseTimes 1 ... <m>` under `.engine.lock`. |
| `plans/map-graph/gates-2b/s2/c16/gates.sh` | `:75-76`: `... +dmap "$map" +runAAS "$map" +quit` | Engine `+dmap` | **Breaks.** Switch `w4_dmap()` to invoke `rbdmap` directly under `.engine.lock`. |
| `plans/map-graph/gates-2b/runs/r5-matrix/chain-t7b.sh` | `:20`: `--post "set aas_routerBake 0" --post "runAAS _test/spd_om8k"` | Engine `runAAS` | **OK** if Owner Decision 1 keeps console `runAAS`; otherwise switch to `rbdmap -nogui +set aas_routerBake 0 runAAS`. |
| `plans/map-graph/gates-2b/c0-probe-2026-11-10/scripts/compile_probe.py` | `:12,41`: `BIN = G/'sm/r5/bin/rbdmap-e2199807'` | `rbdmap` | **Unchanged** (already uses `rbdmap`). |
| `plans/map-graph/gates-2b/openmap/run_openmap.py` | `:128,187-190`: `--dmap-binary .../rbdmap`, `run_dmap.sh` | `rbdmap` | **Unchanged** (already uses `rbdmap` for compile, `RBDoom3BFG` for load/bakes). |
| `plans/map-graph/gates-2b/s2/c00/dmap.sh`, `s2/c14/dmap.sh`, `s2/fixtures/dmap_cover.sh` | `:21` / `:21` / `:38`: `timeout -k 10 600 "$bin" +set fs_basepath ...` (`rbdmap`) | `rbdmap` | **Unchanged** (already use `rbdmap`). |
| `plans/map-graph/gates-2b/s3/c03/smoke/smoke.py` | `:8,10`: `BIN=ROOT/'build-linux-p2b-s3/tools/compilers/rbdmap'` | `rbdmap` | **Unchanged** (already uses `rbdmap`). |
| `TOOLS/linux-build/necro.sh`, `TOOLS/windows-build/necro.ps1` | Exposes separate `run` and `rbdmap` subcommands | Both | **Unchanged** (no hardcoded `+dmap`). |

*(Note: `TOOLS/astra-engine/run.py` per `AGENTS.md` allows `RBDoom3BFG` and test runners under `gates-2b`; scripts that switch from `eng.sh` to invoking `rbdmap` inside an outer runner keep working under the outer runner, while direct `run.py .../rbdmap` would need `rbdmap` added to its allowlist if ever invoked directly.)*

### Other Engine and Content Call Sites
- **Shipped editor profile (`CompilationProfiles.cfg:61-77`):** `"dmap (in engine)"` breaks -> removed/replaced by `WP-EC1`'s structured `rbdmap` profiles.
- **Engine `testmap` command (`Common_load.cpp:2542-2595`):** Runs `dmap ...` (`:2590-2591`) then `devmap <map>` (`:2593-2594`). If `.map` geometry changed, `devmap` now refuses the stale `.cm` with Section 3's note. Replacement: use TrenchBroom's Compile + Launch (`WP-EC1`); `testmap` continues working only when `.cm` already matches (e.g. re-testing `.proc` lighting/acoustics/scripts).
- **Dedicated servers:** Execute `Game_local.cpp:1295` (`LoadMap( mapFile, false )`). Refusing missing/stale `.cm` cleanly avoids stalling a server or failing writes to a read-only `fs_basepath`.
- **Save games made before a recompile:** `idGameLocal::InitFromSaveGame` (`Game_local.cpp:1887`: `LoadMap( mapName, 0 );`) enters `Game_local.cpp:1295`. If `.map` was edited without recompiling in the editor, loading the save cleanly fails with the stale-`.cm` note (`Common_frame.cpp:1755-1756` clears `mapSpawnData.savegameFile`/`stringTableFile`). If recompiled in the editor, `.cm` CRC matches and collision loads normally (subject to existing inline brush-model save compatibility).
- **Multiplayer joins:** Host and client each parse `.map` (`Game_local.cpp:1200`) and verify `<map>.cm` against their local `mapFile->GetGeometryCRC()`. The host-to-client comparison exists (found in review, A-2; see "More Routes and Users" above): `Game_network.cpp:450`.
- **Mods & `_extra_ents` layer patches (`dmap.cpp:832-847`):** `rbdmap` supports `+set fs_game <mod>` (`main.cpp:1365-1370`), so mod maps compile via `rbdmap` cleanly. `_extra_ents` layer patches (`layer != 0`) already skip Stage A acoustics (`:843-847`) and do not alter world brush geometry; any mod shipping a modified `.map` must ship its matching `rbdmap`-compiled `.cm`.
- **Regions (`.reg`, `dmap.cpp:748-758`):** `dmap` accepts `<map>.reg` (`passedName.Right( 4 ) != ".reg"`). Region compiles requiring `.cm` must run through `rbdmap -nogui <map>.reg` rather than engine console `dmap`.

### Maps That Exist Today (added at merge; corrected in review, A-1 and A-5)
Every map whose collision file is missing or stale is repaired silently at its next load today (Section 2, route 2). After this package the same maps refuse to load until they are compiled once. What that means for the maps on hand, as reviewer A read it from the files (no game was run):
- **Stock maps.** The 45 loose `.map` files in `NecroGameBuild/base/maps/game/` are layer patches (`admin_extra_ents.map` and so on), not maps (the director's first wording here was wrong). The stock maps and their collision are inside the `.resources` archives: `base/maps/admin.resources` lists `maps/game/admin.map` and `generated/maps/game/admin.bcm`, and no stock archive holds a text `.cm`. Those `.bcm` files are the old binary form (`CollisionModel_load.cpp:4057` `static const byte BCM_VERSION = 100;`). Today the game loads one when its CRC matches the map (`CollisionModel_files.cpp:703`) and otherwise rebuilds and writes a loose `.cm` (`:269` `common->Printf( "writing %s\n", name.c_str() );`); no loose `.cm` exists in that folder, so no stock map has been rebuilt there, and an earlier build's log shows the archive's collision accepted (`plans/map-graph/gates-2b/s1/runs/c16/inline/engine/engine.log:604,617`, 524 models in 9 ms). Whether `join-91m` accepts every one of them is **not proven** without loading them: Gate EC2-F.
- **The trap with `WP-CQ6` (A-5, MAJOR as the two packages stood).** `WP-CQ6` section 4 says "Reject legacy `BCM_VERSION = 100` files cleanly so `.bcm` caches upgrade automatically". The upgrade it counts on is the silent rebuild this package removes. With `WP-CQ6` then this package, **every stock map would refuse to load.** And a recompile is not a clean answer: `dmap` has no collision-only mode (the `.proc` is always written before the `.cm`, `dmap.cpp:798-821`), so compiling a stock map also writes loose `.proc` and `.aas*` files, which are found before the archive's (`fs_resourceLoadPriority 0`, `FileSystem.cpp:415`, `:4443`) and replace the shipped ones.
- **What the plan therefore needs:** `WP-CQ6` keeps a **read-only** path for a version 100 `.bcm` whose CRC matches the map (it stops writing that form; it does not stop reading it). This is now written into `WP-CQ6` itself, as its Section 8 item 1 (the first fold of this review named a contract only; reviewer A's second part, A-24, found it had not reached `WP-CQ6`).
- **A collision-only run is not the answer (corrected in review, A-24).** The first fold also proposed an `rbdmap` run that writes the `.cm` alone. It is possible in the code (parse with the terrain fold, strip the compiler-only helpers, call `CM_CompileMap`), but the collision build reads the text `.proc`'s node tree to drop polygons the BSP puts in solid (`CollisionModel_load.cpp:5123` `LoadProcBSP( mapFile->GetName() );`, used at `:2944` `if( ChoppedAwayByProcBSP( *w, plane, contents ) )`). The stock archives hold only the binary `.bproc`, so such a run on a stock map would chop nothing and write a collision file with more polygons and another tree than a full compile: the same-trace-speed fixed point would be unproven. With a text `.proc` left from older geometry it could remove polygons that are needed: holes. A `.proc` carries no geometry CRC that could refuse it. **So no collision-only run is proposed.** A stock map whose archive collision Gate EC2-F finds refused gets a full compile, and its loose `.proc` and `.aas*` then replace the shipped ones: that list goes to the owner before this package lands.
- **Other loose maps.** Under `base/maps` there are 62 loose playable maps (autosave and prefab folders left out); 7 have neither a `.cm` nor a `.bcm` (6 in `_test/mg/` and `zoomaps/zoo_models.map`); the CRC of the other 55 was not checked.
- **The batch route (proposed; an owner decision, Section 8 item 5):** the editor's Compile gains "all maps in a folder" (one `rbdmap` run a map, the structured step of `WP-EC1`), and the same loop exists as a script under `TOOLS/` for the kits. A check command lists every `.map` under a folder whose `.cm` is missing or whose CRC differs, without loading it.

### More Routes and Users Found in Review (reviewer A, `review/r2/opusA/report-part1.md`; each line checked by the director)
- **`testmap`, a reload after an edit, and the editor's Launch Engine (A-7).** `testmap` runs `dmap` then `devmap` (`Common_load.cpp:2590`, `:2593`): its whole purpose is the edit-and-test loop, and after this package it refuses after every geometry edit. A map saved in the editor while the game runs and then reloaded refuses the same way (`CollisionModel_load.cpp:5265` `common->DPrintf( "Reloading modified map\n" );`). The editor's engine profiles start `+devmap ${MAP_BASE_NAME}` with no compile (`GameEngineProfiles.cfg:6`). Owner decisions 3 and 4.
- **The multiplayer check exists (A-2; the draft said "not found").** `d3xp/Game_network.cpp:450` `digests.global[ CONTENT_DIGEST_WORLD ] = mapGraphDirector.WorldDigest();` hashes the CRC word of every graph map's `.cm` (`MapGraphDirector.cpp:1252`); a missing `.cm` hashes as `0xffffffff`. This reader must keep working; `WP-CQ6` already changes how it finds the CRC.
- **An error text that sends the mapper the wrong way.** `CollisionModel_load.cpp:5112` ends "Compile the map with dmap, which writes the .cm": it must name the editor.
- **Kits and bakes that rely on the engine writing collision (A-6, MAJOR as drafted: Section 5's table read 15 scripts).** Confirmed by reading the lines: `TOOLS/aiharness/bench.py:383` (`+dmap`); `TOOLS/lit-preview/capture_fixtures.py:469,473` and `TOOLS/lit-preview/parity.py:5165,5192,5196,6331` (`dmap noCM noAAS <map>` then `map <map>`: the rebuild at load is their only source of a `.cm`), with 13 frozen copies `plans/lit-preview/director-kit/parity-<commit>.py`; `plans/join-91/bake/bake.sh:30` (`send $L "dmap game/$MAP"`, by its own header the one route that does BSP, collision, AAS, the acoustic mesh and the full acoustic bake in one process); `plans/physx-valve-shape/bench-d3sink/run_case.sh:34`; `plans/camera-relative/g0/g3_chain15.sh:4` and its siblings (chain 7, 9, 11, 12, 13, far2, far3, scanoff). `TOOLS/*`, the gates-2b kit and the join-91 bake are live; `plans/lit-preview` is a closed stage and its copies are frozen per commit. The batch compile does not cover a kit: **each live kit gets its own `rbdmap` step**, and join-91's bake becomes `rbdmap` plus `bakeAcoustics` in two processes. The count of 34 scripts in `review/design2/RULINGS.md` section 3 was the director's grep and was not confirmed by the reviewer, whose wider search was mostly false hits; the migration starts with a fresh list.
- **The launcher on the Linux computer.** `TOOLS/astra-engine/run.py:13`, `:60-68` accepts as its target only `RBDoom3BFG` or a script inside `plans/map-graph/gates-2b` or `plans/camera-relative/g0`. `rbdmap` cannot be its target, so a migrated kit calls `rbdmap` from a script inside those folders; the kits under `TOOLS/aiharness`, `TOOLS/lit-preview` and `plans/join-91` cannot run through it as they stand.
- **It links (A's question 2).** Nothing outside `neo/cm` and `dmap.cpp` calls what is compiled out; `CM_TerrainMaterialTest` (`CollisionModel_load.cpp:5011`, used by the AAS compiler and dmap) lies outside the guarded range; the static `CM_FoldedTerrainMap` is guarded together with its call. Brush entities and movers find their models by name in the loaded file.

---

## 6. Fit with `WP-CQ6` (Compiled Binary `.cm`)

Both packages touch `dmap.cpp:773-778,879-899`, `CollisionModel_load.cpp:5085-5303`, and `CollisionModel_files.cpp:260-366,655-856`:
- **Recommended order:** Land **`WP-CQ6` before `WP-EC2`**. `WP-CQ6` upgrades `WriteCollisionModelsToFile`, `WriteCollisionModelForMapEntity`, and `LoadCollisionModelFile` to `CMBF` v2 / `CMBM` v2; `WP-EC2` then wraps the write/rebuild sites in `#if defined( DMAP )` once with no merge churn.
- **What the second package must NOT undo:**
  1. `WP-EC2` must keep `LoadCollisionModelFile` (`CollisionModel_files.cpp:655`), `CMBF` v2 reading, legacy ASCII `.cm` reading, and `LoadModel` / `CMBM` v2 `.bcmodel` caching active in both engine and `rbdmap`.
  2. `WP-CQ6` (if landed second) must preserve `WP-EC2`'s `#if defined( DMAP )` guards on `dmap.cpp:773-778,879-899`, `BuildModels`'s rebuild branch, `CM_CompileMap`, `WriteCollisionModelsToFile`, and `WriteCollisionModelForMapEntity`.
  3. **Gate update:** `WP-CQ6.md:133` Gate CQ6-A requires compiling *"through BOTH in-engine `dmap` and standalone `rbdmap`"*. Once `WP-EC2` lands, Gate CQ6-A narrows to standalone `rbdmap` plus verifying the engine loads the `rbdmap`-built binary `.cm`.

---

## 7. Verification Gates & Rollback

- **Gate EC2-A (Editor-Compiled Map Loads & CRC Parity):** Compile a sealed map (with brushes, patches, terrain if present, and a func_mover) via `WP-EC1` (`rbdmap`); load in `RBDoom3BFG` with `devmap` on Windows and Linux. Verify identical `mapFile->GetGeometryCRC()` in `rbdmap` and game, zero rebuild logs, and passing `cm_selfTest` / `clipSelfTest`.
- **Gate EC2-B (Stale `.cm` Refusal, Zero Crash):** Modify one brush vertex in `.map` without recompiling; run `devmap <map>`. Verify clean drop to menu/console (zero crash/leak), exact stale-CRC note naming TrenchBroom/`rbdmap`, and `.cm` timestamp unchanged on disk. Recompile in editor -> loads cleanly.
- **Gate EC2-C (Missing `.cm` Refusal & Save-Game Refusal):** Delete `<map>.cm` and `generated/<map>.bcm`; test both `devmap <map>` and loading a pre-existing savegame of `<map>`. Verify exact missing-`.cm` note, zero crash, and no `.cm` created on disk.
- **Gate EC2-D (Console `dmap` Preserves `.cm` & Standalone Models Stay Working):** Run console `dmap <map>` on an already-compiled map; verify the disabled-collision note prints, `<map>.cm` is untouched (same SHA-256 and mtime), `.proc` updates, and loading a map with `.lwo`/`.glb` static props still generates/loads `generated/collision/<model>.bcmodel`.
- **Gate EC2-E (Updated Kit Scripts):** Run each migrated script's own check (`bench.py --selftest` + `--compile`, `capture_fixtures.py`, `p04a.py compile`, `gproc.sh` tip check) and verify pass.
- **Gate EC2-F (Existing maps, run BEFORE the package lands; added at merge, corrected in review A-19):** With the unchanged engine and no code change, load each stock map and each kit fixture map once and read the log: the engine already prints `writing <map>.cm` (`CollisionModel_files.cpp:269`) only when it rebuilds, and `is out of date` (`:786`) for a stale text `.cm`. The maps that print either are the list. The package lands only when every map on the list has a valid collision file by the routes above and loads with no rebuild, **and** the stock maps load with `WP-CQ6` in place.
- **Rollback:** Remove `#if defined( DMAP )` guards in `dmap.cpp`, `CollisionModel_load.cpp`, and `CollisionModel_files.cpp` to restore in-engine collision building.

---

## 8. Owner Decisions

1. **Does the engine console keep `runAAS`, `runAASDir`, and `runReach` (`Common.cpp:1786-1788`)?**
   - *(a) Recommended:* **Keep** them in the engine console for debugging (and keep `dmap`'s AAS pass available unless `noAAS` is passed). Verified from `AASBuild.cpp:1070-1396` that AAS does not touch `.cm`, and existing regression script `r5-matrix/chain-t7b.sh:20` exercises in-engine `runAAS`.
   - *(b)* Disable `runAAS` / `runAASDir` / `runReach` in the engine console with a note pointing to TrenchBroom/`rbdmap`, leaving only `.proc` and acoustics in engine console.
2. **When a user runs console `dmap <map>` without `noCM`:**
   - *(a) Recommended:* Print the note that collision compiling is disabled in the engine, leave existing `.cm` untouched, and continue `.proc`/acoustics debugging.
   - *(b)* Refuse console `dmap <map>` with an error unless the user explicitly types `noCM`.
3. **`testmap`** *(added in review, A-7, A-15)*: (a) it stays and says, when the collision is stale, that the map must be compiled in the editor; (b) it is removed, since the editor's compile-and-launch does its job. Recommendation: (a).
4. **The editor's Launch Engine when the map's collision file is stale or missing** *(added in review, A-7, A-15)*: (a) the editor checks before launching and offers to compile first; (b) it launches and the game shows the note. Recommendation: (a): the mapper is told where they can act.
5. **"All maps in a folder" in the Compile dialog** *(added in review, A-15: a new control the owner did not describe)*: (a) in the dialog; (b) a script under `TOOLS/` only. Recommendation: (b) first; (a) if the owner wants it.

---

## 9. Not Verified

- **Target branch line numbers:** All citations are from `rbdoom-j91m` (`join-91m`, `5d1c353f`) and `TrenchBroom-lf` (`2C.r`, `8582ce6b1`); re-verify line numbers on `UnifiedRenderer0.92` (`daa03cbc`).
- **Remaining 63 scripts in `index-compile.txt` E14:** 17 scripts across 14 folders were read (15 compile/launcher scripts tabled above plus `s1/run_s1.sh` and `s1/s1drive.py`); the remaining historical `s1`/`s2`/`s3` archive scripts were not read individually and should be grepped for `+dmap`/`dmap ` during migration if still actively invoked.
- **Multiplayer `.cm` comparison:** No direct client/host `.cm` CRC comparison was found in the read files (`Common_load.cpp`, `Game_local.cpp`, `CollisionModel_*.cpp`); network lobby/snapshot handshake files were not read.
