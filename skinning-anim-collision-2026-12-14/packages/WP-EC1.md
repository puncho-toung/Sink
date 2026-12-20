# `WP-EC1` — Editor-Owned Compile: Dropdown Dialog, Direct `rbdmap`, Progress Bar, and Leak Display

**Track:** 7 (Editor-Owned Compile; drafted as cluster E)  
**Priority / Order:** **1st in Cluster E** (lands before `WP-EC2` removes in-engine collision building so mappers already have the editor compile route; `WP-EC3` plugs engine-only bake rows into this dialog)  
**Primary Owners:** `TrenchBroom-lf/lib/TbMdlLib/include/mdl/CompilationTask.h`, `lib/TbMdlLib/src/CompilationConfig.cpp`, `lib/TbMdlLib/src/ParseCompilationConfig.cpp`, `lib/TbUiLib/include/ui/CompilationDialog.h`, `lib/TbUiLib/src/CompilationDialog.cpp`, `lib/TbUiLib/src/CompilationRunner.cpp`, `lib/TbUiLib/src/MapWindow.cpp`, `app/TrenchBroom/resources/games/Doom3BFG/CompilationProfiles.cfg`, `rbdoom-j91m/neo/tools/compilers/main.cpp`, `neo/tools/compilers/main_posix.cpp`, `neo/tools/compilers/dmap/dmap.cpp`, `neo/framework/File.cpp`

---

## 1. Purpose

Implement the user ruling (`review/design2/RULINGS.md:33-35`): *"The editor get's hooked up to dmap directly, and the compile runs from within the editor for everything, with a dialogue full of dropdown bars with compilation options for each thing you can do with baking."* The editor runs `rbdmap` as a separate child process (so a compiler crash or OOM cannot kill the editor or lose unsaved work, `review/design2/RULINGS.md:124-126`), parses structured progress lines into a small loading bar and step label, automatically loads or clears `<map>.lin` on leak/seal, and keeps all existing user-authored free-form compile profiles working.

---

## 2. How Compile Works Today

- **Menu and dialog:** `Run -> Compile Map...` (`ActionManager.cpp:2594`: `"Compile Map...",`) opens a modeless `CompilationDialog` (`MapWindow.cpp:4573`: `void MapWindow::showCompileDialog()`, `:4599`: `showModelessDialog(m_compilationDialog);`). `Run -> Re-run compilation...` re-opens the dialog and invokes `m_compilationDialog->runSelectedProfile();` (`MapWindow.cpp:4611`).
- **Profile and task model:** `CompilationConfig` (`ParseCompilationConfig.cpp:226`: `if (const auto version = root.at(context, "version").numberValue(context);`, `version == 1`) holds named `CompilationProfile` entries serialized by `CompilationConfig.cpp` and `GameManager.cpp`. Tasks are stored in `CompilationTask` (`CompilationTask.h:97-103`: `using CompilationTask = std::variant<CompilationExportMap, CompilationCopyFiles, CompilationRenameFile, CompilationDeleteFiles, CompilationRunTool, CompilationLaunchEngine>;`).
- **Shipped profiles (`app/TrenchBroom/resources/games/Doom3BFG/CompilationProfiles.cfg:1-170`, 7 profiles):**
  1. `"dmap (rbdmap)"` (`:4-20`): export `${GAME_DIR_PATH}/${MODS[-1]}/maps/${MAP_BASE_NAME}.map`, run `${rbdmap}` with `"-nogui +set fs_basepath \"${GAME_DIR_PATH}\" +set fs_game ${MODS[-1]} ${MAP_BASE_NAME}"` (`:14`).
  2. `"AAS preview, all types..."` (`:23-39`): export, run `${rbdmap}` with `"+set aas_routerBake 0 runAAS ${MAP_BASE_NAME}"` (`:33`).
  3. `"AAS preview, aas48 only..."` (`:42-58`): export, run `${rbdmap}` with `"+set aas_routerBake 0 runAAS -aasType aas48 ${MAP_BASE_NAME}"` (`:52`).
  4. `"dmap (in engine)"` (`:61-77`): export, run `${rbdoom3bfg}` with `"+set fs_basepath \"${GAME_DIR_PATH}\" +set fs_game ${MODS[-1]} +dmap ${MAP_BASE_NAME} +quit"` (`:71`) — **breaks under `WP-EC2`**.
  5. `"dmap (rbdmap) and run"` (`:80-102`): export, `${rbdmap}`, then `"type": "launchEngine"` (`"engineProfileId": "doom3bfg-rbdoom3bfg"`, `:97`).
  6. `"test: dmap noAAS and run"` (`:105-134`): export to `maps/_test/${MAP_BASE_NAME}.map` stripping `"info_player_start"` (`:110`) and adding one at camera, `${rbdmap}` with `noAAS _test/${MAP_BASE_NAME}` (`:122`), launch `"doom3bfg-rbdoom3bfg-test"` (`:129`).
  7. `"test: dmap and run"` (`:137-166`): same as profile 6 without `noAAS` (`:154`).
- **Runner, output, stop, and failure:** `CompilationDialog::startCompilation` (`CompilationDialog.cpp:205`) saves the profile, awaits `if (const auto saveRes = m_document.map().waitForPendingSaves(); !saveRes)` (`:209`), and runs `CompilationRun` -> `CompilationRunner` (`CompilationRunner.cpp:566-718`), executing enabled tasks sequentially (`taskEnd`, `:702-718`). `CompilationRunToolTaskRunner::startProcess` (`:369-437`) spawns `QProcess` and pipes stdout/stderr via `m_context << QString::fromLocal8Bit(bytes);` (`:488,497`) through `TextOutputAdapter` into `m_output` (`QTextEdit`). **Stop** calls `m_process->kill();` (`CompilationRunner.cpp:364`), terminating immediately. Failure or non-zero exit (`if (exitCode == 0 || !m_task.treatNonZeroResultCodeAsError)`, `:467`) emits `error()` -> `CompilationRunner::taskError()` (`:692-700`), halting remaining tasks and emitting `compilationEnded()`.
- **Data returning to the editor:**
  - **Leak file (`.lin`):** `dmap.cpp:764-765` removes prior `<map>.lin` (`fileSystem->RemoveFile( path );`) and writes `<map>.lin` on leak (`dmap.cpp:248`: `LeakFile( e->tree );`). Today the mapper manually chooses `File -> Load Point File...` (`ActionManager.cpp:1087`: `"Load Point File...",`, `MapWindow.cpp:2773`: `"Point files (*.pts *.lin);;Any files (*.*)"`, `:2777`: `m_document->loadPointFile(pathFromQString(fileName));`) and `Unload Point File` (`:2793`: `m_document->unloadPointFile();`).
  - **Visportal `.pts` & AAS overlay (`.aasvis`):** `dmap.cpp:766` clears stale visportal files (`PortalCheckStaleFiles();`) and `:278` writes new ones (`PortalCheck( e );`). `AASBuild_vis.cpp:53` defaults `aas_visFile` to `1`. `AasPanel` watches both the map directory and `directories.push_back(gamePath / mod / "maps");` (`AasPanel.cpp:1016`, `:1043`: `m_watcher->addPath(pathAsQString(directory));`) and auto-reloads overlays.

---

## 3. New Dropdown Compile Dialog

The Compile dialog presents one row per bake step, each with a dropdown of source-verified choices (and compact sub-controls / collapsed Advanced drawer for secondary flags):

| Row | Step | Program | Dropdown Choices & Exact Command Words |
|---|---|---|---|
| 1 | **Map Geometry & Visibility (`.proc`)** | `rbdmap` | Primary dropdown: **Standard** *(default)*; **Fast (no optimize)** `noOpt` (`dmap.cpp:640`: `else if( !idStr::Icmp( s, "noOpt" ) )`); **No T-junctions** `noTjunc` (`:670`, forces `dmapGlobals.noOptimize = true;` `:675`); **No flood (allow leak)** `noFlood` (`:625`); **Light carve** `lightCarve` (`:635`; default `dmapGlobals.noLightCarve = true;` `:543`); **Skip `.proc` (run later steps only)**. Sub-dropdowns (`dmap.cpp:559-669`): `chunkGrid` (`Default`, `0`, `128`, `256`, `512`, `1024` -> `chunkGrid <N>`, `:598-612`); geometry options (`Full carve` default, `noCarve`, `noMerge`, `altsplit`, `noCurves`, `noModels`, `noClipSides`); debug exports (`None`, `glview`, `obj`, `asciiTree`, `verbose`, `verboseentities`, `draw`); optional `blockSize <x> <y> <z>` (`:586-596`). `inlineAll` is excluded because `dmap.cpp:618` refuses it (`common->Error( "dmap inlineAll is refused: set inlineAllStatics 1 on the map's worldspawn, the one switch the game reads too" );`). |
| 2 | **Collision (`.cm`)** | `rbdmap` | **Build** *(default)*; **Skip** `noCM` (`dmap.cpp:678`: `else if( !idStr::Icmp( s, "noCM" ) )`). |
| 3 | **Navigation (AAS)** | `rbdmap` | **Auto (types used in map)** *(default)*; **Skip** `noAAS` (`dmap.cpp:693`); **All 6 types** `aasTypes aas48+aas96+aas_guardian+aas_mancubus+aas_sabaoth+aas_cyberdemon` (types from `base/def/aas.def:2-9`; `dmap.cpp:684`: `else if( !idStr::Icmp( s, "aasTypes" ) )`); **Custom types** (multi-check of the 6 `aas.def` types -> `aasTypes <t1+t2>` inside `dmap`, or `runAAS -aasType <t>` / `runAAS -aasTypes <t1+t2>` when Row 1 = Skip, `AASBuild.cpp:1553-1610`). Sub-options (`AASBuild.cpp:1499-1518`, `AASBuild_vis.cpp:53`): `-usePatches`, `-writeBrushMap`, `-playerFlood`, `-noOptimize` (`:1514`: `else if( str.Icmp( "noOptimize" ) == 0 )`), and `+set aas_visFile 1|0`. |
| 4 | **Router Lists** | `rbdmap` | **Bake with AAS** `+set aas_routerBake 1` (`AASBuild.cpp:43`: `static idCVar aas_routerBake( "aas_routerBake", "1", ... )`); **Skip (AAS preview only)** `+set aas_routerBake 0` (`CompilationProfiles.cfg:33,52`); **Rebuild from existing AAS** `routerMap <map>` (`dmap.cpp:519`: `if( args.Argc() > 1 && !idStr::Icmp( args.Argv( 1 ), "routerMap" ) )`, `AASBuild.cpp:2206`). Spawns `aasrouterbake` from `fs_basepath`. |
| 5 | **Acoustic Mesh (Stage A, `.sndmesh`)** | `rbdmap` | **Build** *(default)*; **Skip & delete old** `noAcoustic` (`dmap.cpp:699,781-784`); **Build + dump OBJ** `+set dmap_acousticDump 1` (`dmap.cpp:88`); **Build (verbose)** `+set dmap_acousticVerbose 1` (`dmap.cpp:87`). |
| 6 | **Acoustic Bake (Stage B, `.sndbake`)** | Engine (`WP-EC3`) | **Skip** *(omit engine step)*; **Fast** `bakeAcoustics fast <map>` *(also passes `acousticFast`, `dmap.cpp:712`, so `.sndmesh` header records fast mode)*; **Final** `bakeAcoustics <map>` (`acoustic_bake.cpp:2569`: `else if( args.Argc() == 3 && idStr::Icmp( args.Argv( 1 ), "fast" ) == 0 )`). `rbdmap` always skips Stage B (`dmap.cpp:924`: `common->Printf( "acoustics: bake skipped in rbdmap\n" );`). |
| 7 | **Light Grid (`.lightgrid` + EXRs)** | Engine (`WP-EC3`) | Mode: **Skip**; **Capture (GPU)** `capture` (`RenderWorld_lightgrid.cpp:3361`); **Ray Traced (Vulkan)** `rays` (`:3357`, plus startup `+set r_bakeRayTracing 1`, `:3506`). Sub-dropdowns (`RenderWorld_lightgrid.cpp:3192-3528`): Bounces `bounce1`..`bounce8` (default `r_lightGridBounces`=3, `:3192`); Grid `Default (64 64 128)`, `grid( 128 128 128 )`, `grid( 256 256 256 )`, `Custom`; Light sets `Auto (with rays)` vs `noLightSets` (`:3427`) + `lightSetWindow<0..1>` (`:3288`). Collapsed Advanced drawer: `bounceGain<f>`, `dirGain<f>`, `limit<n>`, `mt<n>`, `harmonics`, `rayFace32|64|128|256`, `raySub1..8`, `rayValid`, `rayBounceBC6H`, `rayNoShortcut`, `rayNoFilter`, `rayNoSky`, `raySeeClosedPortals`, `raySeeWorldBackFaces`, `rayWorldBackAll`, `rayNearZero`, `rayBatch<n>`, `exactHalf`, `exactSh`, `exactStream`, `fastReadback`. `noPreviewBlit` is disabled on Vulkan (`:3548`: `if( noPreviewBlit && deviceManager->GetGraphicsAPI() == nvrhi::GraphicsAPI::VULKAN )`); `rayInfo`, `rayCompare`, `rayCompareAt` stay console-only. |
| 8 | **Environment Probes (`.shprobes`)** | Engine (`WP-EC3`) | **Skip**; **Bake** `bakeEnvironmentProbes` (`index-compile.txt:21`: `CONSOLE_COMMAND_SHIP( bakeEnvironmentProbes, "Bake environment probes", NULL )`). *(Extra switches pending readable inspection of `RenderWorld_envprobes.cpp`; see Section 9.)* |

### Step Dependencies and Blocked-Row Display

- **Compiler leak gate (`dmap.cpp:811-820, 877`):** If `ProcessModels()` fails (`leaked = true;`, `:819`), `WriteOutputFile()` does not run, Stage A is skipped (`if( !leaked && !failed && !region && dmapAcousticMode != DMAP_ACOUSTIC_OFF )`, `:824`), `.cm` and AAS are skipped (`if( !leaked && !failed )`, `:877`), and the editor skips all `WP-EC3` engine bakes.
- **Live dependency badges in the dialog:**
  - **Row 2 (Collision):** disabled (`"Requires .proc compile"`) when Row 1 = Skip.
  - **Row 3 (AAS):** when Row 1 = Skip, runs `rbdmap -nogui runAAS ... <map>`, which needs an existing `<map>.proc`; warns `"No .proc on disk"` if absent.
  - **Row 4 (Router):** disabled (`"Requires AAS"`) if Row 3 = Skip and no `.aas*` exists on disk.
  - **Row 5 (Acoustic Mesh):** disabled if Row 1 = Skip or `noFlood` (`dmap.cpp:826`: `if( dmapGlobals.noFlood )`), or warned if non-base `_extra_ents` layer patches are mounted (`dmap.cpp:832-847`).
  - **Row 6 (Acoustic Bake):** disabled (`"Requires .sndmesh"`) if Row 5 = `noAcoustic` or if Row 5 is skipped with no `.sndmesh` on disk.
  - **Rows 7 & 8 (Light Grid / Probes):** load the map in the engine (`WP-EC3`) and require valid `.proc` + matching `.cm` (`WP-EC2`); warn `"Needs up-to-date .cm"` if Row 2 = Skip and `.cm` is absent or older than `.map`.
  - **Post-leak / failure:** blocked downstream rows show status `"Skipped (map leaked)"` or `"Skipped (compile failed)"`.

---

## 4. Direct `rbdmap` Execution and Profile Compatibility

- **Task model vs separate dialog:** Adding a dedicated dialog would duplicate `CompilationDialog`'s output log, `waitForPendingSaves()`, test-export camera spawn, and `Run -> Re-run compilation...`. Instead, add a new structured task **`CompilationBakeMap`** (**proposed**, `type: "bakeMap"`) to `mdl::CompilationTask` (`CompilationTask.h:97-103`) storing typed options for Rows 1-8 plus an optional post-compile Launch Engine toggle, backed by **`CompilationBakeTaskRunner`** (**proposed**). `CompilationDialog` renders the structured **Bake Steps** dropdown UI directly for profiles containing `CompilationBakeMap`, and provides an **Advanced Tasks** tab showing the existing `CompilationTaskListBox` for free-form profiles *(Owner Decision 1)*.
- **Separate process:** `CompilationBakeTaskRunner` invokes `rbdmap` via `QProcess` (one `rbdmap -nogui` process for `.proc`+`.cm`+AAS+Stage A, or `runAAS`/`routerMap` when `.proc` is skipped), then one `WP-EC3` engine process if any of Rows 6-8 are enabled. Compiler code is never linked into TrenchBroom.
- **Paths from existing config:** `${rbdmap}` and `${rbdoom3bfg}` come from `GameConfig.cfg:243-245` (`"compilationTools"`) via `CompilationVariables.cpp:60,64` (`const auto toolPath = pref(tool.pathPreference);` / `set(tool.name, el::Value{toolPath.string()});`); `${GAME_DIR_PATH}` from `CompilationVariables.cpp:43` (`const auto gamePath = pref(map.gameInfo().gamePathPreference);`); `${MODS[-1]}` from `:45-56`. If `${rbdoom3bfg}` is empty, fall back to the `path` of `"doom3bfg-rbdoom3bfg"` in `GameEngineProfiles.cfg:4`. Missing executables show an inline warning banner with a `"Configure..."` button before launch.
- **Existing user profiles preserved:** `CompilationConfig` writes `version: 2` (**proposed**) only when saving a `CompilationBakeMap` task, while `ParseCompilationConfig.cpp:226` continues accepting `version: 1` and all 6 existing task types unchanged. Shipped `CompilationProfiles.cfg` replaces `"dmap (in engine)"` (broken by `WP-EC2`) with structured `CompilationBakeMap` presets while keeping existing user-saved profiles untouched.

---

## 5. Structured Progress Lines and Loading Bar

- **Today under `-nogui`:** `DmapPacifierFilename` (`main.cpp:1264`: `stateUI.statusWindowHeader.Format( "%s | %s", filename, reason );`), `DmapPacifierInfo`, `DmapPacifierCompileProgressTotal`, and `DmapPacifierCompileProgressIncrement` (`main.cpp:1262-1331`, `main_posix.cpp:1223-1292`) update `stateUI` and skip `UpdateScreen` because `Dmap_NoGui` sets `commonLocal.com_refreshOnPrint = false;` (`main.cpp:1349`, `main_posix.cpp:1310`; POSIX always enters `Dmap_NoGui` via `#if 1` at `main_posix.cpp:1352,1360`). Progress dots are commented out (`main.cpp:1308`, `main_posix.cpp:1269`: `//common->Printf( "*" );`), so **`-nogui` prints zero progress lines today**. Also `Sys_Printf` (`main.cpp:211`: `fputs( msg, stdout );`) does not flush, so piped stdout block-buffers on Windows and Linux.
- **Proposed machine-readable progress protocol (shared by `rbdmap`, `WP-EC3`, and Cluster F):** Enabled only when invoked with **`-progress`** or `+set com_progressLines 1` (**proposed**) so existing scripts and human logs stay byte-identical. Each record is one UTF-8 line on `stdout`, immediately followed by `fflush( stdout )`:

```text
@@PROGRESS step=<id> label="<text>" done=<int> total=<int>
@@PROGRESS step=<id> result=<ok|leak|failed|canceled> detail="<text>"
```

- **Step IDs (proposed):** `export`, `proc`, `acoustic_mesh`, `cm`, `aas`, `router`, `acoustic_bake`, `lightgrid`, `envprobes`. `total=0` renders an indeterminate pulse bar; `total>0` drives determinate percentage `done / total`. Cluster F passes report through the existing `idCommon::DmapPacifier*` virtuals (`Common.h:562-565`).
- **Compiler write sites (proposed):**
  - `main.cpp:1262-1331` & `main_posix.cpp:1223-1292`: emit `@@PROGRESS` from all four `DmapPacifier*` methods (throttled to <= 50 ticks per phase via the existing `ticsNeeded`/`nextTicCount` check at `main.cpp:1302-1312`).
  - `dmap.cpp`: existing entity loop (`:346`: `common->DmapPacifierCompileProgressTotal( dmapGlobals.numEntities );`, `:350-365`) drives `proc`; add `DmapPacifierFilename` calls for Stage A (`:850`), `RunAAS` per type (`AASBuild.cpp:1667`), and `RouterFilesAfterAAS` (`:1694`); emit `result=leak` at `dmap.cpp:248` and final `result=ok|failed` at `:942-946`. Existing `AASReach.cpp:2333,2425,2440` (`DmapPacifierCompileProgressTotal` / `Increment`) feed AAS reachability automatically.
  - `CollisionModel_load.cpp:5126`: wrap the entity loop in `DmapPacifierCompileProgressTotal( sourceMap->GetNumEntities() )` and per-entity increment.
- **Editor progress bar, failure, and stop:** `CompilationBakeTaskRunner` (**proposed**) splits partial stdout chunks on `\n`, intercepts `@@PROGRESS ` lines for the progress bar + step label, and forwards all other lines to `m_output`. `MapWindow` already owns a status-bar progress widget (`MapWindow.cpp:1307-1308`: `m_progressBar = new QProgressBar{};` / `m_progressBar->setFixedWidth(160);`, `:1322`: `statusBar()->addPermanentWidget(m_progressContainer);`) with Cancel button, and `CompilationDialog` has `m_currentRunLabel = new QLabel{""};` (`CompilationDialog.cpp:128`). Show the compact progress bar + step label in `CompilationDialog`'s bottom bar and mirror to `MapWindow`'s status bar *(Owner Decision 2)*. On failure/crash, mark label `"Failed: <step> — <detail>"` and leave the log open; on Stop, mark `"Stopped by user"`.

---

## 6. Leak Display and Export Step

- **Automatic leak load/clear:** On `result=leak` (or `<export_dir>/<map>.lin` present after `rbdmap` exits), `CompilationDialog` notifies `MapWindow` to call `m_document->loadPointFile(linPath)` (`MapWindow.cpp:2777`) and displays `"Map leaked — loaded <map>.lin"`. On a later compile ending with `result=ok` (sealed; `dmap.cpp:764-765` deleted `<map>.lin`), if `m_document->isPointFileLoaded()` (`MapWindow.cpp:2799`) matches this map's `.lin`, `MapWindow` calls `m_document->unloadPointFile()` (`MapWindow.cpp:2793`).
- **Sharelocked prefabs:** Cluster F expands copies into world-space brushes before flood-fill (`review/design2/RULINGS.md:110-112`), so a leak path may traverse a placed copy; existing point-file rendering draws it with no special handling.
- **Export step:** `CompilationExportMap` (`CompilationTask.h:33-48`) writes the `.map` into `${GAME_DIR_PATH}/${MODS[-1]}/maps/` (or `maps/_test/`). Under Cluster D (`WP-SL1`), that file carries `func_sharechunk` and `info_shareplace` entities (`review/design2/RULINGS.md:132-139`), which Cluster F (`WP-SL2`/`WP-SL3`) expands in `rbdmap`. Nothing else in `CompilationExportMap` changes.

### Taken Over from the Engine Packages (added at merge by the director)
- **Three more compiler phases** report through the same pacifier calls and need no new step id: the expansion of copies (`WP-SL2`) and the area census of copies (`WP-SL3`) run inside step `proc`; the collision encode and its verify (`WP-SL4`, a full decode and compare on a large map) run inside step `cm`. Their labels are the compiler's.
- **The reference compile** (`dmap_shareExpand 2`, every copy compiled as unique brushes; `WP-SL2`, `WP-SL3` Owner decision 3) is not a row of the dialog; it stays a command-line option unless the owner rules otherwise.
- **Order of bakes.** A light grid belongs to the compile it was baked on (its file is checked against the areas' bounds, `WP-SL6` 2.3). Rows 7 and 8 therefore run after rows 1 to 5 of the same run, and the dialog marks a light grid or probe set older than the last `.proc` as out of date.

### Corrections and Additions from Review r2 (reviewer A, `review/r2/opusA/report-part1.md`; each line checked by the director)

1. **A stop must also end the router bake (A-9, MAJOR as drafted).** The AAS step starts `aasrouterbake` through the shell (`neo/tools/compilers/aas/AASBuild.cpp:2031` `int result = system( command.c_str() );`). Killing `rbdmap` leaves the shell and the bake running on Windows, and they can write router lists for an AAS file the next compile replaces; the function's own rule (`:1952-1953`) is that the game must never read lists that do not belong to the AAS file beside them. **Rule:** the editor starts `rbdmap` in a Windows job object that ends its children when it closes, and in its own process group on Linux, and a stop ends the whole group.
2. **One stop protocol, and it must work on Windows (A-10, A-18).** `QProcess::terminate()` does nothing to a Windows console program, and `rbdmap` has no handler for a terminate signal, so on Linux it would end like a kill. Both `rbdmap` and the engine's bake route (`WP-EC3`) use the same channel: a cancel file named on the command line, looked for at the pacifier calls; the editor creates it, waits, then ends the process group. The waiting time before the hard end is a number the drafters chose (3 s here, 5 s in `WP-EC3`): one value for both, shown to the owner in Owner decision 4.
3. **Staging covers every output, not three (A-10, MAJOR as drafted).** Written straight to their final names today, beside `.proc` (`output.cpp:1285`), `.cm` (`CollisionModel_files.cpp:270`) and `.aas*` (`AASFile.cpp:782`): the router graph `.rtg` (`AASBuild.cpp:2124`), the overlay file `.aasvis` (`AASBuild_vis.cpp:175`; the editor's AAS panel reads it 500 ms after a change, `AasPanel.cpp:86`), the router lists, `.lin` and `.pts`. Each is written to a temporary name and renamed when complete. The rename exists (`FileSystem.cpp:2457`, `MoveFileExW` with replace); it fails while another program holds the target without delete sharing (an indexer, a virus scanner), so it retries. `dmap` deletes the old `.cm` and `.bcm` before it starts (`dmap.cpp:773-778`): a stopped compile always leaves a map without collision, which `WP-EC2` turns into the refusal note: stated here so it is not a surprise.
4. **`-progress` would be read as the map name (A-11).** `Dmap_NoGui` passes every word except `+set`, `-t` and `-nogui` on to `Dmap_f` (`tools/compilers/main.cpp:1365-1383`), and `dmap` strips a leading `-` and takes the first word it does not know as the map (`dmap.cpp:550-552`). The switch is taken out in both `Dmap_NoGui` functions (Windows and Linux) before the rest is passed on.
5. **A leak ends with exit code 0 today (A-12)** (`dmap.cpp:819` `leaked = true;` does not set `failed`; `:956`; `main.cpp:1388` `return 0;`). It stays 0: a leak is a verdict, and scripts that read the code keep working. The editor learns of a leak from the `result=leak` line and the `.lin` file.
6. **Progress lines can start in mid-line (A-13).** `rbdmap` prints counters without a line end (`AASCluster.cpp:1350` `common->Printf( "\r%6d", file->portals.Num() );`) and the engine's bakes print runs of `*` (`CmdlineProgressbar.cpp:52-63`). The writer puts a line end first when the last byte it wrote was not one; the reader splits on both line end characters and looks for `@@PROGRESS ` anywhere in a line.
7. **Row 8's switches, which the draft left open (A-14).** `bakeEnvironmentProbes` (`renderer/RenderWorld_envprobes.cpp:2427`; the file holds bytes that are not UTF-8 and was read as Latin-1) takes: `mt<n>`, `exactHalf`, `exactGgx`, `noPreviewBlit` (refused on Vulkan, `:2612-2614`), `exactStream`, `cpuBlur`, `compareBlur`, `serialEncode`, `compareEncode`, `noBounce`, `dumpFaces<probe>`, `testAbort1|2`. Everyday choices for the row: Skip, Bake, Bake without bounce light (`noBounce`); the rest go where Owner decision 3 puts expert switches. It needs the light grid baked first (its own message, `:2011`), so row 7 runs before row 8.
8. **Row 6 on Linux (A-21).** The acoustic bake is built for the Windows 64-bit Microsoft compiler only (`neo/CMakeLists.txt:92-95`). On Linux the row shows "not available in this build". This is today's limit of the bake, not a new one; it is a kit gap on Linux to be closed outside this package.
9. **A test pins the removed profile (A-8).** `lib/TbMdlLib/test/src/tst_ParseCompilationConfig.cpp:718-725` expects the profile "dmap (in engine)" with `+dmap ${MAP_BASE_NAME} +quit`; it changes with the shipped profiles. The manual's sentence on Stop (`index.md:1998`) and `GameConfig.cfg:245` ("used for the in-engine dmap profile") change too.
10. **Gate EC1-D by a switch, not by timing (A-22).** Stopping "mid-write" by hand depends on luck. `rbdmap` gets a test switch that stops it at a named point (the probe bake's `testAbort1|2` is the existing pattern).

---

## 7. Stop Safety, CVars, Verification Gates & Rollback

### What a Stop Leaves Behind (and How `WP-EC1` Prevents Half-Written Files)
At startup, `dmap.cpp:748-785` removes `.reg` (when non-region, `:753`), `.lin` (`:765`), visportal `.pts` (`:766`), `generated/<map>.bproc` (`:770`), `generated/<map>.bcm` (`:774`), `<map>.cm` (`:778`), and acoustic files when `noAcoustic && !region` (`:783`). It does **not** remove `<map>.proc` upfront. Crucially, `idFile_WriteBuffer` (`File.cpp:74-297`) writes directly to the final destination file whenever its buffer flushes (`File.cpp:102`: `written = dst->Write( buffer, len );`) and deletes incomplete files only in `Abort()` / `AbortAll()` (`File.cpp:244,293-296`) on clean unwind. Because `CompilationRunToolTaskRunner::doTerminate()` calls `m_process->kill();` (`CompilationRunner.cpp:364`), stopping mid-write today leaves a **half-written `.proc`, `.cm`, or `.aas*` on disk** that the game would attempt to load!

**Fix required in `WP-EC1`:**
1. **Atomic `.tmp` staging (`proposed`):** Extend `idFile_WriteBuffer` (or the `.proc`, `.cm`, and `.aas*` writers, matching `acoustic_bake.cpp:2349`: `SndFile_Finish`) to write to `<target>.tmp`, flush, and atomically rename `<target>.tmp` -> `<target>` only in `Close()`; remove stale `*.tmp` outputs at `Dmap` startup.
2. **Graceful stop before hard kill (`proposed`; the channel was corrected in review, see "Corrections and Additions" items 1 to 3 above, which are the design):** On Stop, the editor creates the cancel file. `rbdmap` looks for it at pacifier/phase boundaries, invokes `idFile_WriteBuffer::AbortAll()`, emits `result=canceled`, and exits; the editor ends the whole process group only after the waiting time of Owner decision 4. (The draft's closed `stdin` and terminate signal are dropped: neither works for a Windows console program.) With `.tmp` staging, even a hard kill leaves zero half-written files the game can load (at worst, `<map>.cm` was deleted at startup so the game cleanly refuses the missing `.cm` with `WP-EC2`'s note).

### Proposed CVars and Schema Additions

| Name (all **proposed**) | Location | Default | Meaning |
|---|---|---|---|
| `-progress` / `com_progressLines` | `rbdmap` & engine (`CVAR_TOOL \| CVAR_BOOL`) | `0` | Emit `@@PROGRESS` lines to `stdout` with immediate `fflush(stdout)`. |
| `CompilationBakeMap` (`type: "bakeMap"`) | `CompilationTask.h`, `CompilationConfig` `version: 2` | — | Typed dropdown bake settings for Rows 1-8. |

### Verification Gates & Rollback
- **Gate EC1-A (Option Matrix, Windows & Linux):** On a small sealed map with 1 `monster_*`, compile every dropdown choice of Rows 1-5 (`rbdmap` steps) from the dialog on Windows and Linux; verify exit 0, exact command words logged, and valid `.proc`, `.cm`, `.aas48`, router lists, and `.sndmesh`. (Rows 6-8 gated in `WP-EC3`.)
- **Gate EC1-B (Live Progress Bar):** Compile a medium map with AAS; verify the loading bar advances smoothly during `.proc`, `.cm`, and AAS (not jumping 0->100% at exit) and `@@PROGRESS` lines stay out of the main text log.
- **Gate EC1-C (Auto Leak Display & Clear):** Open a leak, compile -> verify `<map>.lin` auto-loads in viewport and Rows 2-8 show `"Skipped (map leaked)"`. Seal leak, recompile -> verify `<map>.lin` auto-unloads.
- **Gate EC1-D (Clean Stop, Zero Partial Outputs; rewritten in review, A-22):** with `rbdmap`'s test switch that stops it at a named point, stop in the middle of each output (`.proc`, `.cm`, each `.aas*`, `.rtg`, `.aasvis`, the router lists while `aasrouterbake` runs): the program and every child have ended within the waiting time, no output file is truncated, no temporary file is left, and no router list exists beside an AAS file it was not made from. One run by hand with the Stop button confirms the button does the same.
- **Gate EC1-E (Legacy Profile Compatibility):** Load an existing `version: 1` `CompilationProfiles.cfg` with custom `tool` tasks; verify identical parsing and execution.
- **Rollback:** Revert `CompilationDialog` to `CompilationProfileManager`-only UI; `-progress` defaults to `0` so `rbdmap` CLI output is unchanged.

---

## 8. Owner Decisions

1. **Dialog layout for structured Bake Steps vs custom profiles:**
   - *(a) Recommended:* Single `CompilationDialog` with a **Bake Steps** dropdown view as default for `CompilationBakeMap` profiles and an **Advanced Tasks** tab keeping `CompilationTaskListBox` for custom `version: 1` profiles.
   - *(b)* Two separate menu commands (`Compile Map...` = dropdown dialog; `Custom Compile Profiles...` = old dialog).
2. **Loading bar placement while compiling:**
   - *(a) Recommended:* Compact progress bar + step label in **both** `CompilationDialog`'s bottom button bar (beside `m_currentRunLabel`) and `MapWindow`'s existing status-bar `m_progressContainer` (`MapWindow.cpp:1300-1322`), so progress and Stop/Cancel stay visible if the dialog is minimized or hidden.
   - *(b)* Only inside `CompilationDialog`.
   - *(c)* Only in `MapWindow`'s status bar.
3. **Low-level debug/benchmark flags in the dropdown dialog:**
   - *(a) Recommended:* Primary rows show everyday mapper options; diagnostic/expert flags (`glview`, `asciiTree`, `blockSize`, `noClipSides`, `exactHalf`, `exactSh`, `rayNoShortcut`, `rayNearZero`, etc.) sit inside a collapsed **Advanced** section per row.
   - *(b)* Show all flags flat in the main dialog.
   - *(c)* Omit expert flags from the dropdown dialog (leave them to Advanced Tasks custom profiles).
   - *Note from review:* the "Custom types" multi-check of row 3 and the per-row Advanced drawer follow no existing convention of this editor that the reviewer could find; whichever option is taken, their form is the owner's to confirm.
4. **How long a stop waits before it ends the programs by force** *(added in review: a number the drafters chose)*: 3 seconds was drafted here and 5 in `WP-EC3`. One value for both; recommendation 5 seconds.

---

## 9. Not Verified

- **Target branch line numbers:** All citations are from `rbdoom-j91m` (`join-91m`, `5d1c353f`) and `TrenchBroom-lf` (`2C.r`, `8582ce6b1`); re-verify line numbers on the plan's target branch `UnifiedRenderer0.92` (`daa03cbc`).
- **`neo/renderer/RenderWorld_envprobes.cpp`:** Unreadable via text tool due to non-UTF-8 byte(s) in file (`127909` bytes). Command registration (`bakeEnvironmentProbes`, `index-compile.txt:21`) and `tr.primaryView` usage (`index-compile.txt:14`) are verified, but its CLI switch list was not read and must be inspected before finalizing Row 8's sub-dropdowns.
- **`AASFile::Write` internals:** Not read directly; verify whether it uses `idFile_WriteBuffer` before enabling atomic `.tmp` staging for Gate EC1-D.
