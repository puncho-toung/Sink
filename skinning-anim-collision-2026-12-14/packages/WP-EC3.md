# `WP-EC3` — Engine-Only Bakes Started from the Editor: Direct Map-Jump Shortcut

**Track:** 7 (Editor-Owned Compile; drafted as cluster E)  
**Priority / Order:** **3rd in Cluster E** (plugs Rows 6-8 of `WP-EC1`'s Compile dialog into `RBDoom3BFG`; depends on `WP-EC1`'s progress protocol and `WP-EC2`'s missing-`.cm` refusal contract)  
**Primary Owners:** `rbdoom-j91m/neo/framework/Common.cpp`, `neo/framework/Common_local.h`, `neo/framework/Common_frame.cpp`, `neo/framework/Common_load.cpp`, `neo/sys/win32/win_main.cpp`, `neo/sys/posix/posix_main.cpp` *(not read; see Section 8)*, `neo/renderer/RenderWorld_lightgrid.cpp`, `neo/renderer/RenderWorld_envprobes.cpp`, `neo/tools/compilers/dmap/acoustic_bake.cpp`, `TrenchBroom-lf/lib/TbUiLib/src/CompilationRunner.cpp`

---

## 1. Purpose

Implement the user ruling (`review/design2/RULINGS.md:35-37`): *"Lightgrid and environment probe baking work from within the engine like normal, but can also be run from the editor, using a hacky shortcut in the engine game path that skips all of menu stuff and jumps straight into the map (if compiled through the editor)."* Acoustic bake (Stage B, skipped by `rbdmap` at `dmap.cpp:924`) uses the same shortcut cleanly without even needing to load the map. Normal player launches and interactive console bake commands remain completely unchanged.

---

## 2. Engine Startup and Bake Commands Today

### Startup Sequence and the 64-Word Command-Line Limit
- **Command-line tokenization:** On Windows, `WinMain` (`sys/win32/win_main.cpp:2249,2316`: `common->Init( 0, NULL, lpCmdLine );`) hands the raw string to `Common.cpp:1231` (`args.TokenizeString( cmdline, true );`) then `ParseCommandLine( argc, argv );` (`:1234`). `idCmdArgs` hard-caps one tokenization at **`MAX_COMMAND_ARGS = 64`** (`idlib/CmdArgs.h:81`: `static const int MAX_COMMAND_ARGS = 64;`, enforced silently at `idlib/CmdArgs.cpp:153`: `if( argc == MAX_COMMAND_ARGS )`). Separately, `ParseCommandLine` caps `+`-commands at `#define MAX_CONSOLE_LINES 64` (`Common.cpp:269,308-311`). Passing many `+set` / bake flags on the command line therefore silently truncates trailing commands on Windows (`review/design2/RULINGS.md:101-102`).
- **Config, instance mutex, intro, and menu:**
  - `StartupVariable( NULL );` runs before `fileSystem->Init()` (`Common.cpp:1263`) and again after `exec default.cfg` / `CONFIG_FILE` / `autoexec.cfg` (`:1304-1320`), just before `renderSystem->InitBackend();` (`:1326`).
  - `if( Sys_AlreadyRunning() ) { Sys_Quit(); }` (`Common.cpp:1267-1270`): on Windows release builds (`win_main.cpp:1743-1756`), if another engine holds the `"DOOM3"` mutex and `win_allowMultipleInstances` is `0`, the new process silently exits with code **`0`** (`win_main.cpp:392`: `ExitProcess( 0 );`).
  - Intro/splash/retail delay: `const bool showVideo = ( !com_skipIntroVideos.GetBool() && fileSystem->UsingResourceFiles() );` (`Common.cpp:1361`), `RenderSplash();` (`:1366-1376`), retail 4000 ms wait (`:1360,1465-1472`).
  - Menu: `CreateMainMenu();` (`Common.cpp:1454`), `AddStartupCommands();` (`:1461`), `StartMenu( true );` (`:1463` -> `Common_menu.cpp:146-161`: `game->Shell_Show( true );`).
  - Map load side effects (`Common_load.cpp:1105-1301`): `game->Shell_CreateMenu( true );` (`:1105`), 100 initial settle frames (`:1202-1209`), `SaveGame( "autosave" );` (`:1225`), `StartWipe( "wipe2Material" );` (`:1296`), and `WriteConfiguration();` every frame (`Common_frame.cpp:1191`).
- **Windows pipe / error traps:** `Sys_Printf` (`win_main.cpp:402-418`) writes only to `OutputDebugString` and `Conbuf_AppendText` — **nothing goes to `stdout`**. `Sys_Error` (`win_main.cpp:293-305`) blocks forever in a `GetMessage` loop when `com_productionMode == 0`. `Common_frame.cpp:1723-1764` catches `idException` (`ERP_DROP`), calls `LeaveGame()`, and opens the console instead of exiting.

### Requirements of the Three Engine-Only Bakes
1. **`bakeAcoustics [fast] <map>` (`acoustic_bake.cpp:2412-2612`):** Needs **no loaded map** (`:2555`: *"It needs no loaded map and does not disconnect."*). Reads `maps/<map>.sndmesh`, validates materials against `acoustics/rows.txt` and `SURF_NOACOUSTIC` (`:2455-2502`), writes `maps/<map>.sndbake` atomically via `.sndbake.tmp` (`:2349`: `SndFile_Finish`, removes stale `.tmp` at `:2421`), prints `bakeAcoustics: <map> wrote ...` (`:2357`) or `bakeAcoustics: <map> FAILED: ...` (`:2377`).
2. **`bakeLightGrids [<switches>...]` (`RenderWorld_lightgrid.cpp:3183-4702`):** Requires `tr.primaryWorld` (`:3532`: `if( !tr.primaryWorld )`) and `tr.primaryView` (`:3538`: `if( !tr.primaryView )`, populated only after 1 rendered 3D frame in `Common_frame.cpp:1587-1613`). `rays` requires Vulkan and startup `+set r_bakeRayTracing 1` (`:3506`) before `InitBackend()`. Writes `env/<map>/area<i>_lightgrid_amb.exr` (staged `.tmp` + atomic rename when light sets > 0 at `:4601-4665`, **direct in-place `R_WriteEXR` per area/bounce when light sets == 0 at `:4510`!**) and `<map>.lightgrid` last (`:4628,4682-4683`). Reports `bake world: game time ... lights hash ...` (`:3749`) and `Baked light grid irradiance in ... minutes` (`:4690`).
3. **`bakeEnvironmentProbes` (`index-compile.txt:14,21`):** Requires a loaded map (`InitFromNewMap` spawns default `env_probe` entities per area when none are authored, `Game_local.cpp:1684-1745,1803`) and `tr.primaryView->renderView` (`index-compile.txt:14`). Writes `<map>.shprobes`, `env/maps/<map>/area*_envprobe_*_amb.exr`, and `generated/images/env/maps/<map>/area*_envprobe_*_spec#*.bimage` (`run_openmap.py:114`), reporting `Baked SH irradiance and GGX mip maps in ...` (`p04a.py:206`, `run_openmap.py:90`). *(Full `RenderWorld_envprobes.cpp` body unread; see Section 8.)*
4. **Why disabled `bakemap` (`Common_load.cpp:2605-2625`, `#if 0`) failed:** It buffered `disconnect`, `devmap <map>.map`, and `bakeEnvironmentProbes` via `CMD_EXEC_NOW` (`:2617-2623`), so `bakeEnvironmentProbes` ran before `ExecuteMapChange` and before the first 3D frame populated `tr.primaryView`.

---

## 3. Design of the Editor Bake Shortcut

### Job-File Launch (Immune to the 64-Word Limit)
TrenchBroom writes a temporary UTF-8 key/value job file (e.g. `<temp>/tb_bake_<pid>.job`) and launches `RBDoom3BFG` with only **10 words** on the command line (leaving 54 words of margin below `MAX_COMMAND_ARGS = 64`):

```text
RBDoom3BFG +set fs_basepath "<GAME_DIR_PATH>" +set fs_game <MOD> +set com_editorBake "<job_path>"
```

Job file keys (**proposed**, strict parser — **never executes arbitrary console commands**):
- `map <maps-relative-name>` (e.g. `test_room` or `_test/test_room`)
- `acoustics <skip|fast|final>`
- `lightgrid <skip|args...>` (validated tokens from `WP-EC1` Row 7; `rays` automatically enables `r_bakeRayTracing 1`)
- `envprobes <skip|args...>` (validated tokens from `WP-EC1` Row 8)
- `cancelFile <temp_cancel_path>` (created by TrenchBroom on Stop)

### Shortcut Path Inside `Common::Init` and `Common::Frame`
1. **Early job parse (`Common.cpp:1264`, right after first `StartupVariable( NULL )`):** If `com_editorBake` is non-empty, **`EditorBake_ParseJob()`** (**proposed**) reads the job file and sets in-memory startup overrides before `Sys_AlreadyRunning()` and `renderSystem->InitBackend()` (`:1326`):
   - `com_progressLines 1` (`WP-EC1`), `com_skipIntroVideos 1`, `r_fullscreen 0`, `r_windowWidth 640`, `r_windowHeight 360`, `r_swapInterval 0`, `s_noSound 1`, `com_disableAutoSaves 1`, `win_allowMultipleInstances 1` (prevents silent exit `0` when another game instance is open!), and `r_bakeRayTracing 1` if `lightgrid` uses `rays`.
   - Set **`com_editorBakeActive = true`** (**proposed**): suppresses `WriteConfiguration()` (`Common_frame.cpp:1191`) for the entire process so the player's `D3BFGConfig.cfg` is never touched.
   - Skip `RenderBink`, `RenderSplash`, retail `legalMinTime` (`Common.cpp:1360-1377,1465-1472`), `CreateMainMenu()` (`:1454`), `consoleHistory.LoadHistoryFile()` (`:1459`), and `StartMenu( true )` (`:1463`).
2. **Acoustic-only fast exit (no map load):** If `lightgrid == skip && envprobes == skip && acoustics != skip`, after `declManager->Init2()` / `InitCommands()` (`Common.cpp:1411`) call `BakeAcoustics( map, fast )` directly, emit `@@PROGRESS step=acoustic_bake result=<ok|failed>`, and exit (`0` or `1`) without loading the game DLL or opening the map.
3. **Map-loaded bake state machine (`proposed`, driven in `Common::Frame()`):** When `lightgrid` or `envprobes` is enabled:
   - At end of `Common::Init` (in place of `StartMenu( true )`), call `StartNewGame( job.map, true, GAME_MODE_SINGLEPLAYER )`.
   - In `ExecuteMapChange`: skip `game->Shell_CreateMenu( true )` (`Common_load.cpp:1105`), skip `SaveGame( "autosave" )` (`:1225`), skip `StartWipe( "wipe2Material" )` (`:1296`). **Keep** the 100 initial settle frames (`:1202-1209`) so world lighting/entity state matches an interactive `devmap` load.
   - Wait for `mapSpawned == true` AND one completed 3D frame (`tr.primaryWorld != NULL && tr.primaryView != NULL`, after `Common_frame.cpp:1613`).
   - Run enabled bakes in order: `bakeAcoustics` (if requested) -> `bakeLightGrids` -> `bakeEnvironmentProbes`.
   - Emit `WP-EC1`'s `@@PROGRESS step=<id> label="..." done=<n> total=<m>` and `result=<ok|failed|canceled>` lines from `BakeAcoustics`, `bakeLightGrids` (replacing/mirroring `CmdlineProgressbar` per area/bounce), and `bakeEnvironmentProbes`.
   - Exit via **`Sys_QuitWithCode( int code )`** (**proposed**; `win_main.cpp:387-393` `Sys_Quit()` hardcodes `ExitProcess( 0 )`): `0` = success, `1` = load/bake error, `2` = invalid job or missing Vulkan/ray-tracing support, `3` = canceled by editor.

### Cross-Platform Output, Errors, Window Behavior, and Stop Safety
- **Windows `stdout` mirroring:** While `com_editorBakeActive` is true, `Sys_Printf` (`win_main.cpp:402-418`) writes formatted output and `@@PROGRESS` lines to `GetStdHandle( STD_OUTPUT_HANDLE )` / `stdout` with `fflush( stdout )`, matching Linux `stdout` piping to `QProcess`.
- **Missing/stale `.cm` (`WP-EC2`) and fatal errors never hang:** In `com_editorBakeActive`, both `Sys_Error` (`win_main.cpp:270-309`, bypassing the `GetMessage` infinite loop at `:296-304`) and `Common_frame.cpp:1723-1764`'s `catch( idException& )` (which catches `WP-EC2`'s missing/stale `.cm` `ERP_DROP`) print the error message + `@@PROGRESS step=<cur> result=failed detail="<msg>"`, flush `stdout`, run `R_BakeEndAfterError()`, and call `Sys_QuitWithCode( 1 )`.
- **Window behavior:** Light grid capture, Vulkan ray tracing, and envprobe rendering require a live graphics context and swapchain (`RenderWorld_lightgrid.cpp:3548` refuses `noPreviewBlit` on Vulkan). The engine creates a small windowed surface (`640x360`, `r_fullscreen 0`, mouse ungrabbed via `Common_load.cpp:1068`) showing live bake preview frames until exit *(Owner Decision 1)*.
- **Stop safety (closing the non-light-set EXR gap):**
  - `bakeAcoustics` already commits atomically via `.sndbake.tmp` (`acoustic_bake.cpp:2344-2352`).
  - `bakeLightGrids` **with light sets** already stages EXRs + `.lightgrid` as `.tmp` and renames `.lightgrid` last (`RenderWorld_lightgrid.cpp:4601-4665`), **but** when `setBake.sets.Num() == 0`, `:4510` writes `area<i>_lightgrid_amb.exr` directly in-place before `:4682-4683` writes `<map>.lightgrid`.
  - **Required fix:** Apply the same `.tmp` staging + final rename commit to `bakeLightGrids` when `setBake.sets.Num() == 0` (and verify/apply `.tmp` staging to `bakeEnvironmentProbes`). On Stop, TrenchBroom creates `cancelFile` (and closes child `stdin`); bake loops poll cancel between areas/probes, run `R_BakeEndAfterError()`, remove `.tmp` files, emit `result=canceled`, and exit `3` (editor escalates to `m_process->kill()` only after 5 s; because writes target `.tmp`, prior valid bake files remain intact).

### Corrections and Additions from Review r2 (reviewer A, `review/r2/opusA/report-part1.md`; each line checked by the director)

1. **Where the job's settings are applied (A-4, MAJOR as drafted).** Section 3 set the overrides (`r_fullscreen 0`, the window size, `s_noSound 1`, `com_skipIntroVideos 1` and the rest) right after the first `StartupVariable( NULL )`. After that point the engine runs `exec default.cfg` (`Common.cpp:1304`), the player's config (`:1310` `exec " CONFIG_FILE "`) and `autoexec.cfg`, and only then re-applies what came from the command line (`:1320` `StartupVariable( NULL );`). The player's saved settings would win, and the bake would open as the player's game window, full screen if that is their setting. **Rule:** the job's settings are appended to the start-up command lines as `set` lines, so the engine re-applies them at `:1320`, before `:1323` `cvarSystem->ClearModifiedFlags( CVAR_ARCHIVE );`, which also leaves nothing for the config writer to write. In addition the editor passes `+set fs_savepath <a temporary folder>` (two words), so the config, the console history and any save are never the player's. The job file is read with the operating system's file calls: the engine's file system does not exist yet at that point (`fileSystem->Init()` comes later).
2. **The start-up command limit is not silent (A-3).** More than 64 `+` commands stop the engine with an error (`Common.cpp:310` `Sys_Error( "Too many startup commands (maximum %d)", MAX_CONSOLE_LINES );`), which on Windows then waits in its message loop. Only the split of Windows' one command string into words cuts silently at 64; Linux passes the words as given.
3. **The probe bake, read (A-14).** Switches and needs are in `WP-EC1`'s review section, item 7. It writes each probe's images as it goes (`RenderWorld_envprobes.cpp:3328`) and `<map>.shprobes` last (`:3379-3426`), **nothing staged**: the staging this package requires for the light grid applies to it as well, with the same cancel file. Progress comes from the same bar the light grid uses (`:2739`, `:2933`).
4. **Focus and the first frame (A-16).** When the bake's window does not have focus, both platforms pause the game and drop the frame loop to 15 Hz (`win_wndproc.cpp:298-299`, `sdl_events.cpp:461-463`, `Common_frame.cpp:1315-1320`). The 100 settle frames and the bakes themselves still run to the end (they do not go through that loop), so the route works unfocused, slower in the wait for the first drawn frame; whether a paused game still produces the view the bakes need was **not read** and is checked by Gate EC3-A with the window in the background. The autosave needs no code change: `Common_load.cpp:1690` already skips it under `com_disableAutoSaves`. The 100 settle frames advance game time before the bake, as a typed `devmap` does, so lights driven by time are baked at that moment in both routes.
5. **Linux differs, and the draft had not read it (A's question 6).** `neo/sys/posix/posix_main.cpp`: there is no single-instance check (`:1164-1167`); `Sys_Error` prints and exits and does not wait (`:1796-1806`); `Posix_Exit( code )` is the way to an exit code (`:216-218`); the terminal input switches itself off when standard input is a pipe (`:1215-1220`); prints go to standard output and need a flush (`:1757-1775`). On Windows no print of the engine reaches a pipe today, as Section 2 says; the existing log file (`logFile 2`, flushed at every print) is an alternative the test kits already read, and a fallback if the pipe route proves fragile.
6. **Who can reach the route.** The cvar cannot be set from a config file or the console (`CVarSystem.cpp:482-485`, `:949`); a player can set it on the command line. The job parser accepts only its fixed fields (Section 3), so that reaches nothing a player could not type as bake commands; Owner decision 2 stands.
7. **One stop protocol with `WP-EC1`** (its review section, item 2): the cancel file, one waiting time.
9. **What the temporary save folder changes (second part of the review, A-23).** Every bake output is written under the game's base path whatever the save path is (`RenderWorld_lightgrid.cpp:769`, `:4624`, `:4628`; `RenderWorld_envprobes.cpp:3328`, `:3381`; the acoustic bake's file), so the outputs land where they belong. But the save path is also searched before the base path (`FileSystem.cpp:3848-3850`): the bake no longer sees the player's saved config (intended) nor anything else the player keeps there, and files the engine writes to the save path by default land in the temporary folder, the shader and pipeline caches among them, so each bake run starts with cold caches (slower start, not a break; the editor may keep one bake folder between runs instead of a new one each time). Two gates change with it: Gate EC3-A's check that the player's config file is unchanged proves nothing once the save path is elsewhere, so it also checks that no config is written into the bake folder; Gate EC3-B's typed bake runs with the same `fs_savepath`, or the comparison would be between two sets of settings.
8. **The acoustic bake does not exist on Linux** (`neo/CMakeLists.txt:92-95`): Gate EC3-A runs it on Windows only and the dialog says so.

---

## 4. Isolation from Normal Player Starts

- **Never triggers on normal launch:** `com_editorBake` defaults to `""` and uses `CVAR_SYSTEM | CVAR_TOOL | CVAR_INIT` (**never `CVAR_ARCHIVE`**), so it can never be saved into `D3BFGConfig.cfg`. When empty, `com_editorBakeActive` is `false` and every startup, menu, save, and config-write path is byte-for-byte unchanged.
- **No command injection:** The job parser accepts only the fixed bake fields above and passes them to typed internal entry points — never through `cmdSystem->BufferCommandText` on arbitrary lines.
- **Retail build gating:** Wrap the shortcut behind `#if !defined( ID_RETAIL )` *(see Owner Decision 2 if retail builds ship modding/editor tools)*.

---

## 5. Proposed CVars and Exit Codes

| Name (all **proposed**) | Flags / Location | Default | Meaning |
|---|---|---|---|
| `com_editorBake` | `CVAR_SYSTEM \| CVAR_TOOL \| CVAR_INIT` (`Common.cpp`) | `""` | Path to TrenchBroom's temporary bake job file; enables direct map-jump bake mode when non-empty. |
| `Sys_QuitWithCode( int code )` | `sys/sys_public.h`, `win_main.cpp`, `posix_main.cpp` | — | Clean shutdown exiting with explicit status (`0` ok, `1` error, `2` bad job/unsupported GPU, `3` canceled). |

---

## 6. Verification Gates & Rollback

- **Gate EC3-A (End-to-End from Editor, Windows & Linux):** On a small sealed map compiled via `WP-EC1`, run (1) Acoustic Bake (`fast` & `final`; **Windows only**: the bake is not built on Linux, review item 8), (2) Light Grid (`capture` & `rays` on Vulkan), and (3) Environment Probes from the editor dialog on both Windows and Linux, once with the bake's window in front and once behind another window (review item 4). Verify: no intro/menu shown, `D3BFGConfig.cfg` SHA-256 unchanged before vs after, `@@PROGRESS` drives the editor loading bar live, exit `0`, expected `.sndbake` / `.lightgrid` + EXRs / `.shprobes` + probe EXRs/bimages created.
- **Gate EC3-B (Byte-Equivalence Against In-Engine Console):** On a small sealed map with static (non-animated) lights, bake once via the editor shortcut and once by launching `RBDoom3BFG`, running `devmap <map>`, and typing the identical `bakeAcoustics` / `bakeLightGrids` / `bakeEnvironmentProbes` command in the console. Verify identical `lights hash` (`RenderWorld_lightgrid.cpp:3749`) and byte-for-byte identical `.sndbake`, `.lightgrid` and light grid EXRs. **Corrected in review (A-20):** the probe files cannot be asked to match byte for byte: the bake's own blur on the graphics card is not repeatable bit for bit, and the bake itself counts "probes differed between two GPU runs" (`RenderWorld_envprobes.cpp:1930`). Probes are compared with `cpuBlur` or `exactGgx` set in both routes, or by the difference the bake's own compare switches report. *(Note: on maps with time-animated/flickering lights or moving movers, `tr.primaryView->renderView.time[0]` at `:3749` varies with interactive console typing delay, explaining any delta if `lights hash` differs.)*
- **Gate EC3-C (Error, Missing `.cm`, and Multi-Instance Resilience):** (1) Delete `<map>.cm` and launch Light Grid bake from editor -> verify exit `1` within seconds (no Windows `Sys_Error` dialog hang, no Linux menu idle) and `WP-EC2`'s exact missing-`.cm` note shown in editor. (2) Keep a normal `RBDoom3BFG` game window running on Windows and launch a bake from editor -> verify bake still runs (does not exit `0` via `Sys_AlreadyRunning`).
- **Gate EC3-D (Clean Stop, No Partial Bake Files):** Press **Stop** mid-`bakeLightGrids` (with `noLightSets`) and mid-`bakeAcoustics` -> verify exit `3` <= 5 s, no `.tmp` files left, and prior valid `.lightgrid`/EXRs/`.sndbake` remain intact.
- **Gate EC3-E (Normal Player Start Unchanged):** Launch `RBDoom3BFG` normally without `com_editorBake` -> verify intro, main menu, saves, and interactive console bakes behave identically and `com_editorBake` is absent from `D3BFGConfig.cfg`.
- **Rollback:** Remove `com_editorBake` checks in `Common.cpp` / `Common_frame.cpp` / `Common_load.cpp` and disable Rows 6-8 in `WP-EC1`'s dialog; interactive console bakes remain untouched.

---

## 7. Owner Decisions

1. **Engine window presentation while baking from the editor:**
   - *(a) Recommended:* Small borderless/windowed `640x360` non-focused window (`r_fullscreen 0`, no mouse grab) so Vulkan/DX12 swapchain preview blits work on both OSes (`RenderWorld_lightgrid.cpp:3548`) and the mapper can see live bake progress without stealing keyboard/mouse focus.
   - *(b)* Launch minimized / iconic (needs testing on Windows/Linux Vulkan drivers to confirm minimized swapchain acquisition never stalls `Present`).
2. **Retail build availability of `com_editorBake`:**
   - *(a) Recommended:* Strip `com_editorBake` from `#ifdef ID_RETAIL` builds so retail player binaries have zero shortcut entry point (dev/modding builds keep it).
   - *(b)* Keep `com_editorBake` in retail builds too if retail ships TrenchBroom/mod tools to players (still strictly opt-in, non-archived, no arbitrary command execution).

---

## 8. Not Verified

- **Target branch line numbers:** All citations are from `rbdoom-j91m` (`join-91m`, `5d1c353f`) and `TrenchBroom-lf` (`2C.r`, `8582ce6b1`); re-verify line numbers on `UnifiedRenderer0.92` (`daa03cbc`).
- **`neo/renderer/RenderWorld_envprobes.cpp`:** the drafter could not read it (bytes that are not UTF-8). Reviewer A read it as Latin-1; its switches, what it writes and that nothing is staged are in the review block of Section 3, item 3, and in `WP-EC1`'s review block, item 7.
- **`neo/sys/posix/posix_main.cpp`:** Not named in `index-compile.txt` and not read; verify its `Sys_Quit`, `Sys_Error`, and `Sys_Printf` stdout flushing behavior when implementing `Sys_QuitWithCode` and bake-mode error exits on Linux.
