# dx: the DX12 renderer faults, and the second read of the pacing fix (2026-12-17)

State of this file: 14:32 (clock read). The session was stopped at 12:32 and taken up at 13:55. Everything reached before the stop is in the sections below. What is still to do is marked **OPEN** in its place and listed once more under "Open" at the end; an OPEN line is replaced as soon as its work is done.

## Where things are

- Tree `D:\NecroGame\claudespace\rbdoom-u7-dx`; exes `phase7\bin\dx-NN.exe` (table below); scripts, cfg generators and run outputs in this folder (`phase7\dx`); cfgs `testrig\save-dx\base\dx_*.cfg`; run logs `phase7\logs\run-dx-*.log`; screenshots `testrig\base-dx\base\dxshots`, `dxpic`.
- Every result so far is a Release exe on Release-built shaders. No Debug build of my tree has been made yet (**OPEN**: the Debug round).
- After the stop (13:56): no process, no lock and no temporary code of mine was left; `edit_final1.py` had been applied whole; one comment edit had not (applied now); the tree builds (dx-17, 13:57); `tools\changed.py dx` lists the 31 source files of "Files changed" below and nothing else (plus `bin\Release\ShaderMake.exe` and `.map`, which every build rewrites, and two `.git` files of NVRHI's submodules that the copy never had). My save folder's settings file and profile had been left changed by the run that was cut; both are the rig's originals again.

| Exe | What it is |
|---|---|
| dx-01 | the tree as copied (the pace-8 state) |
| dx-02 | dx-01 with more fields in the `r_dxPaceReport` lines: the "before" exe of item 1 |
| dx-03 | the refresh clock with its remainder; the tic rate set before the pacing's word; `r_dxPaceTest`; the display frequency read again; `dxTestRemoveDevice`; `PresentFailed` |
| dx-05, dx-06 | the pipeline keeper, first forms (dx-05 crashed in its warm-up: my fault, a framebuffer made of textures already freed; fixed in dx-06) |
| dx-07 | the keeper's list holds every shader and layout asked for; NVRHI's null root signature guarded |
| dx-08 | Optick's ended-thread entries; `dxMemInfo`. The "before" exe of item 4 |
| dx-09 | the image manager's upload list; the heat haze flag; `R_SlowCreate` at 0.5 ms; the `showAgeToPicture` column |
| dx-11 | temporary counters (NVRHI's upload chunks, Optick's dead writes). Not delivered |
| dx-12 | counters out; the removal's log line; the frame list's upload chunk at 1 MiB (taken back in dx-17) |
| dx-14 | `listBindingSets`, `vkMemInfo`; NVRHI's message no format string; the joystick thread's clock |
| dx-15 | the static sets start at 16 MiB and grow by about their own size |
| dx-16 | dx-15 with temporary counters for the frame list's chunks. Not delivered |
| dx-17 | counters out; the frame list's chunk as it was (NVRHI's own); the keeper's warm-up makes its whole list (no 3 s end) |

The frozen exe of the state all trees started from is `rbdoom-unified\build-mx\keep\RBDoom3BFG-pace-8.exe` ("pace-8" below).

## 0. A fault in NVRHI's own source, changed in my tree (said first, as the brief asks)

- **Place:** `neo\extern\nvrhi\src\d3d12\d3d12-resource-bindings.cpp:752` to `:762`, `Device::getRootSignature`. **Stock NVRHI** (the tree's copy, header version 14). The state of NVRHI upstream today was not looked up: no network.
- **What is wrong:** `buildRootSignature` (`:632`) answers null when the device refuses the signature (its error goes to the message callback, `:729`), and the next line was `rootsig->hash = hash;`. A null pointer is written through wherever the callback returns.
- **When the callback returns:** in this engine an NVRHI error is a fatal error (`sys\DeviceManager.cpp:148`), which never returns, except between `BeginSoftErrors` and `EndSoftErrors`: the growth of a static set, and since this phase my pipeline warm-up (a pipeline the device refuses is passed over and made, or refused, at its draw). So the fault was unreachable in the reference tree and became reachable through my own code.
- **Seen once:** dx-05, second launch, exit `0xC0000005`. Windows event log: fault offset `0xb578ce` = `nvrhi::d3d12::Device::getRootSignature+0x23e` (`mapsym.py` on the exe's map), after the log line "CreateRootSignature call failed, HRESULT = 0x887a0005". The device had been removed by a fault of my own (a warm-up framebuffer made of textures already freed, fixed in dx-06); the crash on top of it was NVRHI's.
- **Change (four files, each block marked `// DX12 ( D3-Sink ):`):** `getRootSignature` takes the cache's empty entry out again and answers null; `createGraphicsPipeline` (`d3d12-graphics.cpp:185`), `createComputePipeline` (`d3d12-compute.cpp:85`) and `createMeshletPipeline` (`d3d12-meshlets.cpp:162`) answer null for a null root signature instead of handing it to `createPipelineState`. Vulkan: not touched.
- **Check:** by reading; the removed device of item 3 (`dxTestRemoveDevice`) ends in the fatal error before a root signature is asked for, so no run of mine reaches the line again. **Confirmed** (read, and the one crash record).
- **Seen beside it, not changed:** `buildRootSignature` lets go of nothing it made when the D3D call fails (a `new RootSignature` on the error paths): a leak on a device that is already lost.

## Findings and fixes, most serious first

### 1. Pipelines, shaders and layouts made at their first draw (brief item 2). The fork's. Fixed for both APIs.

- **Place:** 29 `createGraphicsPipeline` and 73 `createComputePipeline` calls in 26 files of `neo\renderer` outside `PipelineCache.cpp` (counted in my tree; `Passes\AvboitPass.cpp:1171`, `RenderBackend.cpp:11492` are two of them), each made by its pass at first use.
- **Measured before** (counter of the new code with `r_pipelineKeep 0`, which passes every request to the driver as before; `dx_p2_fight.cfg`: a fight with plasma fire, a `vid_restart`, a second fight, a second map with a fight; dx-07): 119 objects reached the driver after the level's load had ended by the end of the first fight, 354 after `vid_restart` and the second fight, 432 after the second map (128 graphics and 174 compute pipelines, 48 shaders, 81 binding layouts, 1 input layout); 1,138 ms in the driver in play, 196.5 ms in the worst frame.
- **The mechanism (`renderer\PipelineCache.h:176`, `PipelineCache.cpp:843` on): the "pipeline keeper", a device in front of the device.** `idPipelineKeeperDevice` (`PipelineCache.cpp:1668`) implements `nvrhi::IDevice` and is what `deviceManager->GetDevice()` hands to the whole engine (`sys\DeviceManager_DX12.cpp:619`; on Vulkan `sys\DeviceManager_VK.cpp:1532`, returned first by `GetDevice`, `:111`). It forwards every call, and for six of them it keeps what the inner device made, by content: `createShader` (key: a 128-bit digest of the bytecode, plus stage and entry), `createInputLayout`, `createBindingLayout`, `createBindlessLayout`, `createGraphicsPipeline` (`:2086`; key: its parts' own keys, every field of the render state written out one by one, the framebuffer's formats and sample count) and `createComputePipeline` (`:2136`). A second request with the same content is handed the same object. A pass cannot go round it: there is no other device to ask. A pass added next month needs to know of no list.
- **The list:** at shutdown, and when the caches are cleared, the keeper writes what was asked for to `generated/pipelines2_dx12.txt` or `pipelines2_vulkan.txt` (`WriteList`, `:2337`; about 160 KB for the two test maps): every shader with the name the render program manager loaded it under (`NoteShader`, `renderer\NVRHI\RenderProgs_NVRHI.cpp:256`: stage, file, suffix, macros), every layout, every pipeline as indices of its parts plus its state. A line no run has asked for in ten runs leaves the list. The list is found through the file system's search (`ReadFile`, `:2586`), so a list shipped in the game's base folder would serve a first launch (**OPEN**: run that once).
- **The warm-up** (`idPipelineKeeper::WarmUp`, `:2705`; called at the end of a level's load, `RenderSystem_init.cpp:4361`, and after the framebuffers are made again, `NVRHI\Framebuffer_NVRHI.cpp:712`): loads the list's shaders through the render program manager (`LoadShadersByIdentity`, `RenderProgs_NVRHI.cpp:282`), makes the layouts from their keys and every pipeline against a 4x4 framebuffer of the same formats. What the device refuses is passed over (soft errors) and is made, or refused, at its draw as before.
- **A shader whose file changed** gives another digest: its old lines are not made and age out; the new pipeline is made at its first draw once and is on the list from then on. **NVRHI changing** a state struct stops the build (`static_assert` on NVRHI's header version and on three struct sizes, `:852`, `:853`), and the list carries a version (`:851`): an old list is not read.
- **Proof by count (dx-07, the same cfg; objects that reached the driver in play):**

| | `r_pipelineKeep 0` | keep 1, first launch (no list) | second launch | third launch |
|---|---|---|---|---|
| by the end of the first fight | 119 | 118 | **0** | 1 |
| after `vid_restart` and the second fight | 354 | 118 | 4 | 3 |
| after the second map and its fight | 432 | 118 | 4 | 3 |
| time in the driver in play (worst frame) | 1,138 ms (196.5) | 85.5 ms (73.7) | 0.3 ms (0.3) | 1.8 ms (1.7) |

  The 4 and 3 of the later launches are pipelines no earlier run had asked for (a blend state of `texture_color`, the blood stage into a single-sampled target): the fight is not the same twice. Each is named in the log (`r_pipelineReport 1`) and is on the list from then on. These four runs were made while my settings file held `com_engineHz 20` by a mistake of mine (see "Traps"); the counts stand, and the table is taken again on the last exe (**OPEN**).
- **Vulkan** (dx-12, `+set r_graphicsAPI vulkan`, `run-dx-vk-fight-12a.log`, `-12b.log`): first launch 168 / 175 / 178 made in play, 7,859 ms in the driver in play, 5,131 ms in one frame (a new exe name: the driver's own cache was empty); second launch "the keeper made 127 before play in 172 ms", 0 / 1 / 1 in play (0.5 ms).
- **Found in my own mechanism at 12:25 and changed (dx-17): the warm-up had a time limit of 3 s**, copied from the fork's older warm-up (`PipelineCache.cpp:345`: "the driver's own cache is cold: the rest at their first draws"). First launch of dx-16 (a new exe name, so the driver's cache was empty; the list was there; `run-dx-p4-fm-64.log`): 3,022.8 ms in the warm-up, then **19 pipelines made in play, 354.9 ms of waits in draws, 258.6 ms in one frame**. That is the hitch the list exists to prevent, on the launch after every driver update and every new exe. The limit is gone (`PipelineCache.cpp:2793`): the whole list is made before play, and the loop keeps the load screen and the session going as every long loop of a level load does (`UpdateLevelLoadPacifier`, `:2890`, with the keeper's lock open and the device's errors fatal again for that call). **After, the same case** (first launch of dx-17, a new exe name again, the same list, the hold form of the same cfg, `run-dx-p2h-cold-17.log`): "the keeper made 131 before play in 3381 ms, 0 of its list passed over"; made in play **0 / 0 / 0** (after the first fight, after `vid_restart` and the second fight, after the second map); in the driver 1,517 ms while loading, 3,354 ms in the warm-up, 0.0 ms in play.
- **Left as it is:** the fork's older warm-up (`PipelineCache::WarmUp`, `:285` to `:351`, the list `pipelines_<api>.txt`) keeps its 3 s end. It runs after the keeper's and is handed what the keeper made; its limit can only matter where the keeper has no list (the first run of this build on an old install, or `r_pipelineKeep 0`).
- **What else it touches:** two cvars, `r_pipelineKeep` (default 1; 0 = as before) and `r_pipelineReport` (0/1/2); a console command `listPipelineCreates` (its last line, "pipelines: made in play: N", is the test's figure); one new file per API in `generated`. No saved game, no network state. Both APIs share all of it.
- **`idRenderProgManager::Init` (the director's N-4):** not touched. `renderer\RenderProgs.cpp` is byte-equal to the reference; the keeper hooks `LoadShader` and adds `LoadShadersByIdentity`, both in `NVRHI\RenderProgs_NVRHI.cpp`, and one bool to `renderProg_t` (`RenderProgs.h:2355`).
- **Confirmed** (counts above). Not settled: nothing of the mechanism; the final table is OPEN.

### 2. The game ran slow on a monitor of 3 or 4 refreshes a tic whenever frames were late (item 1). New (the pacing fix). Fixed.

- **Place:** `framework\common_frame.cpp` (in dx-02 at `:1480`): the tics of a paced frame were the wait's length rounded to whole tics, each frame by itself; what the rounding dropped was lost. A 240 Hz monitor at 60 tics takes sync interval 4; a frame one refresh late is 1.25 tics, rounded to 1.
- **Proof by counts** (`dx_p1_late2.cfg`, the 60 Hz monitor, the tic rate lowered so that the present takes interval 2, 3, 4; `com_sleepRender` makes every frame one refresh late; every present of these segments locked; `pace_read.py`):

| Segment | refreshes a tic | due | dx-02 (before) | dx-03 (after) | dx-09 |
|---|---|---|---|---|---|
| hz30_late | 2 | 30 tics a second | 30.16 (tics a frame 0: 3, 1: 62, 2: 64) | 30.08 (1: 68, 2: 61) | 30.00 |
| hz20_late | 3 | 20 | **15.49** (1: 107, 2: 2) | 19.95 (1: 76, 2: 33) | 19.49 (6 frames without the focus in the segment) |
| hz15_late | 4 | 15 | **12.25** (1: 89) | 15.00 (1: 69, 2: 20) | 14.80 (one stall of 183 ms) |

  Logs: `run-dx-p1-late2-02q.log`, `-03.log`, `-09.log`. Also in dx-09: hz60_late 60.00; hz60_hitch 57.82, the same as before (the clamp on tics a frame, `com_deltaTimeClamp`); `com_engineHz 120` on the 60 Hz monitor 119.45, timed.
- **The change:** the present counts refreshes, not tics (`sys\DeviceManager_DX12.cpp:1128` to `:1147`: how many refreshes this wait ended after the last locked one, on a grid that follows the earliest wait ends; a wait never ends before its refresh), and the frame loop adds them up and runs one tic for each `refreshesPerTic` of them, keeping the remainder (`common_frame.cpp:1473`, `:1500`). `GetFramePacing` hands both numbers over (`DeviceManager_DX12.cpp:132`, `sys\DeviceManager.h:255`, `renderer\RenderSystem.cpp`, `RenderSystem.h`, `RenderCommon.h`). All blocks `// DX12 pacing:`. Vulkan: `GetFramePacing` answers "off" as before.
- **The count is right:** in every undisturbed segment it equals DXGI's own refresh count for the same pair of presents (`pace_n.py`; dx-03: 292 of 292, 137 of 137, 127 of 127, 99 of 99, 107 of 107, 74 of 74, 37 of 37 pairs; dx-09: 1,094 pairs, 0 unequal).
- **Also cured by the grid:** a wait that ended more than half a tic late (8.3 ms at 60 Hz; the builder measured up to 10.6 ms) made two tics of one refresh. Now a wait may end three quarters of a refresh late (12.5 ms at 60 Hz) and still count for its own refresh; beyond that the count is one refresh over once and one under at the next. Not seen in any run.
- **Why not DXGI's own count as the clock:** it stands still while the window is covered or minimised, and runs one present behind at sync interval 3 and 4 and whenever the compositor shows the window (seen in the logs); and what it counts on a variable-refresh monitor nobody here can test.
- **Check:** `dx_p1_late2.cfg` with `+set r_swapInterval 1 +set r_dxPaceReport 2`, read with `pace_read.py`: hz20_late and hz15_late read 20 and 15, not 15.5 and 12.3. **Confirmed.** OPEN: the same run on the last exe.

### 3. Optick's crash on quitting (item 5). Stock Optick. One cause, proven; fixed.

- **The one crash on record:** Windows event log, 2026-12-16 14:35:50, `RBDoom3BFG.exe` time stamp `0x6b22e661` (= `keep\RBDoom3BFG-1428.exe`), access violation at offset `0x65fb7c`. Disassembled from the kept exe (`dumpbin /disasm`): `mov rax, [rsi+2E0h]` / `test rax, rax` / `je` / **`mov qword ptr [rax], r14`** with r14 = 0, inside the loop of `Optick::Core::Shutdown` over its thread entries: `~ThreadEntry`'s `*threadTLS = nullptr` (`libs\optick\optick_core.h:343`).
- **Cause:** `threadTLS` is the address of the registering thread's own thread-local storage pointer. A thread that ends while a capture runs keeps its entry (`Core::UnRegisterThread`, `optick_core.cpp:1530`: the entry is deleted at once only when no capture runs), and its thread-local block is freed with the thread. The entry is deleted later, by `CleanupThreadsAndFibers` after the capture or by `Shutdown` at quit (`OPTICK_SHUTDOWN`, `sys\DeviceManager_DX12.cpp:718`), and the destructor writes through the dead pointer: into freed heap memory (silent), or into nothing (the crash).
- **Threads that end in play:** the save file's `SGF_Compress` and `SGF_WriteThread`, made for every save. So: a save while a capture runs, then the capture's end or a quit.
- **Fix (`optick_core.cpp:1554`):** the ending thread clears its own pointer in `UnRegisterThread`, where it is still good, and the entry forgets it.
- **Proof by count** (dx-11, a build with a counter in the destructor; a capture, one save, quit): 12 entries deleted with the pointer of an ended thread still set with Optick's code as it was; 0 with the change.
- **`GPUStorage::Stop`** (`optick_core.cpp:2092`) wrote to a command buffer it never checked; it now returns when there is none (`:2078`), as `Start` does.
- **Other crash records of the last four days, none on quitting:** five on 2026-12-16 06:39 to 06:43 in `GPUProfilerD3D12::InitNodeInternal` (an earlier session's start), one on 12-15 21:33; today's at `0x153279` of pace-8 are `idCollisionModelManagerLocal::TrmFromModel+0x399`, agent `cm`'s known reproduction.
- **How often in 20 quits:** no run of mine has crashed on quitting (every exit code 0 but for my own dx-05 fault and runs I stopped). **OPEN:** the counted 20 on the last exe.
- **Confirmed** (the disassembly, the code path, the count).

### 4. The level's texture uploads were never freed (item 4, first half). The fork's. Fixed, shared with Vulkan.

- **Place:** `renderer\ImageManager.cpp`: `LoadLevelImages` (`:1079`) and `reloadImages` (`:82`) recorded every texture of a level into one command list that was kept for the life of the game and executed once. NVRHI's upload manager gives a chunk back to its pool only when its list has been executed and the GPU is done, and frees none before the list dies; on D3D12 with NVRHI's own 64 KiB chunk every mip over 64 KiB got a buffer of its own.
- **Measured before** (dx-08, `dx_p4_mem.cfg`: seven level loads, a `vid_restart`, two `reloadImages`; DXGI's non-local segment, the system memory the device holds for the game): 569.8 MB after the first load, 603.5 after the second, 623.4, 623.4, 630.7 after the fifth, 630.7, 638.0, then 638.0, 644.8, 644.8. NVRHI's chunks counted in dx-11 with the old list: 2,647 alive (345.5 MB) after the first load, 2,750, 2,759, and 4,025 (529.8 MB) after `reloadImages all`.
- **Change:** the list lives for one load (`BeginUploads` `:750`, `EndUploads` `:792`, which lets it go); while it lives it is executed, and the finished chunks collected, each time 32 MiB wait in it (`CountUpload` `:774`; the same rule and figure the static sets' uploads use). On D3D12 its chunk is `r_vkUploadBufferSizeMB` (64 MiB), as the model manager's list already had on both APIs; on Vulkan the chunk line is as it was. `reloadImages` uses the same list, no longer the frame's (`tr.commandList`).
- **Measured after** (dx-09, same cfg): 297.3, 298.4, 298.5 five times, 298.5, 298.4, 298.4 MB: **the fifth load equals the second** (+0.1 MB), and `vid_restart` and `reloadImages` add nothing. Chunks (dx-11, new list): 61 alive, 72.6 MB, at every point. "the upload list executed 14 times before its last" for the 3,561 images of alphalabs4.
- **Again at 12:25 from outside the game** (`memwatch.py`: Windows' own counters once a second; dx-15, the hold form of the cfg): system memory held by the device 298.7 MB after the first load, 299.9 after each of the next six, 299.9 after `vid_restart`, 299.7 after each `reloadImages`.
- **What is left on D3D12:** 64 of the 72.6 MB are one chunk of the model manager's own list (`renderer\ModelManager.cpp:420`), which is kept for the game's life on both APIs by an earlier decision that is written there with its measurements. Letting that list go after a load is possible but touches the static sets' upload bookkeeping (`idVertexCache::staticUploadList` compares list pointers, `VertexCache.cpp:1026`, `:1303`): not done, the owner's call.
- **Vulkan:** the same list, so the same change. Thirteen level loads, measured from outside with the same instrument for three exes (`memwatch.py`, `dx_p4h_mem13.cfg`, `+set r_graphicsAPI vulkan`; the outside watch had no sample from a Vulkan game at first because a Vulkan game has a counter instance for each adapter it opened and my reader took one only; it sums them now):

| Vulkan, MB | pace-8 | dx-08 (before the change) | dx-17 |
|---|---|---|---|
| system memory held by the device, after load 1 | 1,112.8 | 1,110.8 | 854.8 |
| after load 2 | 1,182.7 | 1,180.7 | 862.7 |
| after load 3 | 1,188.8 | 1,188.8 | 862.8 |
| after load 5 | 1,188.8 | 1,188.8 | 868.8 |
| after load 9 | 1,196.8 | 1,194.8 | 874.8 |
| after load 13 | 1,196.8 | 1,196.8 | 886.8 |
| the card's memory (alphalabs4 / admin) | 1,439 / 1,430 | 1,439 / 1,430 | 1,059 / 1,049 |
| process committed, after load 13 | 3,628 | 3,600 | 2,972 |

  So on Vulkan the change takes about 310 MB of system memory off, the step of 70 MB at the second load is gone, and the card's 380 MB less are the static sets of finding 8 (348 MiB) and 32 MB that go with the allocator's block sizes (not broken down).
- **Vulkan does not meet "the fifth load equals the second", in either exe: its system memory climbs for a number of loads and then stays.** Forty loads each (`dx_p4h_mem40.cfg`; the driver's own figure for the heaps that are not the card's, `vkMemInfo`, and for pace-8 the outside watch):

| Vulkan, 40 loads | climb | last step at load | flat after it for |
|---|---|---|---|
| pace-8 | 84 MB (66 of them at the third load: its upload buffers) | 22 | 18 loads |
| dx-17, upload chunk 64 MiB (the default) | 42 MB (854.7 to 896.7) | 30 | 10 loads |
| dx-17, `r_vkUploadBufferSizeMB 8` | 40 MB (688.7 to 728.7) | 10 | 30 loads |
| dx-17, `r_vkUploadBufferSizeMB 256` | 40 MB (1,432.7 to 1,472.7) | 21 | 19 loads |

  Every step is 2, 4 or 6 MiB. The climb is bounded (the same 40 MB at three chunk sizes) and ends; it is no leak by the load.
- **Its cause, found: command buffers that NVRHI's Vulkan queue never gives back.** `extern\nvrhi\src\vulkan\vulkan-queue.cpp:81` to `:100`: a command list that is opened while no finished command buffer waits in the queue's pool gets a new one, with a command pool of its own (`:55` to `:79`), and a finished one goes back into the pool (`:274` to `:279`) for the life of the device. The driver keeps each at the size of the largest recording it has held, and the pool is served first in, first out, so each takes its turn at a level's uploads once. My upload list executed its fourteen parts of a level one behind the other without waiting, so every part still in flight took another command buffer. **Proof** (dx-18, a temporary switch that makes the list wait for the GPU after each execution; 40 loads, `run-dx-p4h-mem40-vk-18-wait.log`): 854.7, 854.7, 860.7, 866.7, 866.7, 870.7, then 870.7 for 34 loads: the climb is 16 MB instead of 42 and over at the sixth load instead of the thirtieth. The 16 MB that stay are what pace-8 has too (its climb without its upload buffers is 18 MB).
- **Fix (after dx-18):** `CountUpload` (`ImageManager.cpp`) waits for the part executed before, and collects it, before it executes the next: one part in flight, two upload buffers and two command buffers go round, and the GPU still copies while the next images are read. Waiting after each execution instead (the temporary switch) cost 13 % of the load time (3.35 s against 2.97 s a load, 39 loads each); waiting before the next one should cost nothing unless the GPU is a part behind. **OPEN:** the 40 loads and the load times with the final form.
- **Seen in the per-second samples (before this fix):** while a level loads, the list holds one to three upload buffers (64 to 190 MB for a second or two on both APIs), all gone afterwards.
- **Confirmed** on D3D12 (bytes and chunk counts) and on Vulkan (the level; the climb's cause by the switch). Vulkan still does not hold "the fifth equals the second" to the megabyte: 16 MB come in the first six loads, in pace-8 as well, from the same pool by the code (each command buffer the frames ever needed at once takes its turn at an upload); I did not count the pool.

### 5. `Present`'s result was ignored; a removed device (item 3). The fork's (the pacing fix read the result for its own purpose only). Fixed.

- **Place:** `sys\DeviceManager_DX12.cpp`, `Present` (`:987`).
- **Before** (dx-11 with the check switched off, `dxTestRemoveDevice` at frame 240, which calls `ID3D12Device5::RemoveDevice`): the failed `Present` passes unseen; the engine ends one step later through NVRHI's "Device Removed!" as a fatal error at the next submit, shuts the renderer down and waits in the error window. No crash record. So the old behaviour was an orderly end without the reason.
- **Now** (`PresentFailed`, `:918`, called at `:1053`): device removed, reset, hung or a driver error, or `GetDeviceRemovedReason` not `S_OK`: the log gets "DX12: the graphics device was removed at frame N: Present 0x..., reason 0x..., <name>", then a fatal error whose text says the game must be started again. Any other failure: a warning "DX12: Present failed with 0x... ( frame N ): the picture is not shown", at most once a second. `DXGI_STATUS_OCCLUDED` is a success code and takes the pacing's path as before (the present counts as refused, the frame is timed).
- **Check:** `dx_p3_remove.cfg` (`run-dx-p3-remove-09.log`: "dxTestRemoveDevice: the device is removed at frame 240", then the renderer's shutdown lines). The fatal error's own text never reaches `qconsole.log`, which is why dx-12 prints the reason as a log line first. **OPEN:** that line on the last exe.
- **Alt+Enter and `MakeWindowAssociation`: not settled, and why.** I did not press Alt+Enter: my one run that sent the key (a posted message and `SendInput`) took the game out of its window and was refused by the session's safety rules, and the order is windowed runs only. I did not try again in any form and took the key-sending code out of my launcher. What I can say without the key: the window's procedure is the game's own before and after the swap chain is made and at frame 240 (`DX12_PrintWindowProcedure`, `:285`: DXGI has not subclassed the window; `run-dx-p4-mem3-12.log`); no `MakeWindowAssociation` call exists and I added none, because a call whose need and effect I cannot show is not a fix. What settles it: one Alt+Enter by hand with `r_dxPaceReport 2`. The report line's `fse` field (DXGI's own full-screen state) then reads 1 if DXGI took the window; in that case the cure is `MakeWindowAssociation( hwnd, DXGI_MWA_NO_ALT_ENTER )` on the factory after `CreateSwapChainForHwnd` (`:582`).
- **Confirmed** (removal). **Not settled** (Alt+Enter).

### 6. The first frame after the focus came back was presented with sync interval 4 (item 1). New (the pacing fix). Fixed.

- **Place:** `framework\common_frame.cpp`: the pacing's word was given (`SetFramePacing`, now `:1355`) before the tic rate was put back from the background's 15 Hz, and `Present` divided 60 by 15.
- **Proof:** dx-02's logs have one `interval 4` line at every return of the focus; dx-08 and dx-09 have none (`run-dx-p1-statesA-09.log`: intervals `{0: 1, 1: 239}` in the segment).
- **Change:** the tic rate block ("RB: slow down engine in background", `:1322`) stands before the pacing's word. **Confirmed.**

### 7. `glConfig.displayFrequency` went stale (item 1). The fork's; matters since the pacing fix. Fixed, not run on a second monitor (there is none).

- Read at window creation and `vid_restart` only. A window dragged to a slower monitor kept the old sync interval (half the pictures); to a faster one, waits that end more than once a tic (the frame loop's guard bounds that).
- **Change:** `GLimp_UpdateDisplayFrequency` (`sys\win32\win_glimp.cpp:1013`) reads it again when the window comes to be on another monitor (`WM_WINDOWPOSCHANGED`, `win_wndproc.cpp:211`) and at `WM_DISPLAYCHANGE` (`:219`), and prints "The monitor's refresh rate is N Hz ( was M )". The number is also the HUD's frame rate cap, on Vulkan too.
- **Confirmed by reading; not run:** needs a second monitor or a mode change.

### 8. The static buffers held 380 MB of video memory for 8.6 MB of data (item 6). The fork's. Fixed for both APIs, after the growth was forced.

- **Place:** `renderer\VertexCache.h:53`, `:54`: the two static sets were made at 256 MiB (indexes) and 124 MiB (vertices) when the renderer starts. alphalabs4 puts 3.8 and 6.1 MB into them, admin 2.6 and 4.4.
- **The growth path was there** (`GrowStaticSet`, by copy on the GPU, inside a level load or an interaction slice) with its author's test instruments, and had "growths 0" in every ordinary run. **Forced first with the code as it was** (dx-12; the sets started at 8 MiB by the caps at launch, `r_staticArenaTestPadMB` and `r_staticArenaTestFillMB` then made each load overflow; `r_staticVerify 1` keeps a checksum of every block and reads the sets back from the device): 5 growths on each API through three level loads and two fights; every block read back after each load and each fight, 13,834 / 7,387 / 13,834 of the same number, 0 unequal; then `testStaticDamage` overwrote 16 bytes and the same check found it (1, then 2 unequal): the check can fail. `run-dx-p6-grow-dx-12.log`, `run-dx-p6-grow-vk-12.log`.
- **Change (dx-15):** both sets start at 16 MiB (`STATIC_SET_START_MB`, `VertexCache.h:97`; `VertexCache.cpp:326`). A set grows to the next multiple of its step that holds what is asked, the step being the largest power of two the set holds now, from 16 to 256 MiB (`StaticGrowTarget`, `VertexCache.cpp:1326`, used by both growth sites, `:1091`, `:1308`): a small set about doubles, and from 256 MiB on a set grows by 256 MiB as it always did. Before, the one step was 256 MiB, so a level one byte over would have brought the waste back.
- **`r_staticArenaSplit 1` (not the default) is as it was:** there a set cannot grow while a level loads and is sized when the load begins, with the old 256 and 124 MiB as its least size (`VertexCache.cpp:536`, untouched). The two constants stay for that.
- **Forced again with the change** (dx-15, `dx_p6_g2_grow_*.cfg`, seven level loads, two fights, DX12 and Vulkan): **12 growths on each API**: 10 while a load uploads (16 to 32, 64, 128, 256, 512 MiB, both sets), 1 while a load makes its interactions (the index set full after the uploads), 1 in play (the index set full, then `reloadModels all`: "static index grow (slice, ...)"). Every block read back after every load, every `testStaticVerify` and the slice: 0 unequal each time (13,834 / 7,387 blocks; 25,656 after the reload); the damage control found both times. `run-dx-p6-g2-grow-dx-15.log`, `run-dx-p6-g2-grow-vk-15.log`.
- **Pictures** (the same view after loads with and without growth, time stopped, `imgdiff.py`): two plain runs of the same exe differ by 0.03 to 0.5 in the static view and 2.6 in admin's start view (a fan's moving shadow); grown against plain: 0.22, 0.24, 0.17 (DX12, views c, e, g), 0.33, 0.02, 0.18, 0.24 (Vulkan, c, e, g, h), admin 2.6 (DX12) and 0.4 to 0.7 (Vulkan). The alphalabs4 view takes one of two states in any run, 1.14 apart (where the time stop lands in a pulsing light; plain run against itself after `reloadModels`: 1.15), which accounts for views a and h.
- **What a growth costs** (the engine's own line): 16 to 32 MiB: 4.5 ms to make the buffer and 2 ms to copy on D3D12, 0.1 and 4 to 7 ms on Vulkan; 256 to 512 MiB: 45 and 22 ms, 1.3 and 43 ms. All while a level loads.
- **Memory** (`memwatch.py`, the card's memory the game holds, dx-14 against dx-15, D3D12): 1,374.3 to 1,397.5 MB before, 1,025.8 to 1,048.8 MB after: **348.5 MB less**, at every one of ten points.
- **What else it touches:** nothing in a saved game or on the network; both APIs alike. A stock level never grows a set (growths 0 in the plain runs). `f_dbg.cfg` (the Debug round) runs `reloadModels all`, which now has less room before a set grows; the growth in play is the path forced above.
- **Risk I see and could not remove:** with `com_transitionStrip` bit 2 (not the default) interactions are made in slices after a level transition, in play; a set that is full then grows in play (a wait for the GPU, a buffer and a copy: 5 to 100 ms once), where 250 MB of slack used to hide it. The load's top-up reserves the most such use seen in earlier loads of the same run, not in the first.
- **Confirmed** (read-back counts on both APIs, bytes).

### 9. NVRHI's message text was `Printf`'s format string. Stock (RBDOOM). Fixed (dx-14).

- **Place:** `sys\DeviceManager.cpp:136`, `:139` (in the reference `:134`, `:137`): `common->Printf( messageText )` and `common->Warning( messageText )` for NVRHI's information and warning messages. The text holds the game's own resource names; a `%` in it reads arguments that were not passed.
- **Change:** `"%s"`. Both APIs. **Confirmed by reading; not run** (no message with a `%` was made to happen).

### 10. The joystick thread kept the microsecond clock in an `int`. Stock (id, 2012). Fixed (dx-14).

- **Place:** `sys\win32\win_input.cpp:795` (reference `:791`): `int now = Sys_Microseconds();`. The clock counts microseconds since the PC started; as an `int` it changes sign every 35.8 minutes. `nextCheck[i]` is a `uint64`: set from a negative time it is `2^64 - x`, and after the sign comes back the test `now >= nextCheck[i]` fails until the next change, 35.8 minutes later.
- **Effect:** a controller slot that was empty is not asked again in those 35.8 minutes of every 71.6: a controller plugged in then is not seen. A connected controller is not affected (`nextCheck` 0).
- **Change:** `now` and `prevTime` are `uint64`. **Confirmed by the arithmetic; not run:** no controller here, and the window depends on the PC's uptime.

### 11. Three small ones of item 6. Fixed (dx-09).

- **`CurrentProgramIsBuiltInHeatHaze`** (`renderer\RenderBackend.cpp:8036`): up to three string compares a post-process stage draw. Now one bool of the program, set where the program is loaded (`RenderProgs_NVRHI.cpp:498`); a Debug build asserts that it equals the old compares (`RenderBackend.cpp:8056`). OPEN: the Debug round runs that assert.
- **`showAge`** is a column of the map rows log (`com_mapRowsLog`), not a HUD figure. It ends at the `Present` call. On D3D12 with the present locked to the refresh that call ends at the refresh that shows the frame; in every other case it does not. A second column says which (`usShowAge,showAgeToPicture`, `common_frame.cpp:359`, `:558`, set at `:1465`), and the comment at `:219` says what the number is.
- **`R_SlowCreate`** (`renderer\PipelineCache.cpp:54`): 2 ms to 0.5 ms. In the logs of dx-09 and later: 55 "a draw waited" lines, 23 of them between 0.5 and 2.0 ms, which the old threshold hid.

## Looked at and not changed, with the reason

- **The frame list's 64 KiB upload chunks (item 4, second half; phase 6 finding 10): measured, nothing to fix; my change taken back.** Counted inside NVRHI (dx-16, a temporary counter of every upload chunk made and alive on D3D12; the fight cfg; `run-dx-p4-fm-64.log`, `-1024.log`): with the 64 KiB chunk 61 chunks alive (72.6 MB), 71 made in all before the fight, 71 after the first fight, 71 after `vid_restart` and the second fight, 75 after the second map's load. With a 1 MiB chunk: 61 alive (76.3 MB), 72, 72, 72, 76. **No chunk is made in a fight with either size**, the number alive is the same, and the 3.7 MB between them are four chunks grown from 64 KiB to 1 MiB: the frame's list uses about four chunks, one a frame in flight. The mechanism phase 6 named is real: a draw whose constants changed writes its parm set through the frame list's upload manager (`RenderProgs_NVRHI.cpp:807`, NVRHI's `writeBuffer` for a volatile buffer, `d3d12-buffer.cpp:508`), and a full chunk is followed by the next one from the pool. But the pool is filled once and then serves: in this scene (a dozen monsters, 720p, 180 to 600 draws a frame) a frame's constants stay within one 64 KiB chunk, and nothing is made in play. A heavier scene was not counted; by the code each further 64 KiB of constants a frame costs one buffer once, the first time. dx-12 to dx-15 carried a 1 MiB chunk on my reading of that finding; dx-17 has NVRHI's own again (`RenderBackend_NVRHI.cpp:332` to `:341` is the reference's code).
- **`r_clear 2`, the frame's "debug" clear (item 6):** it is not only a debug clear. `RenderBackend.cpp:12322` to `:12349` reads its colour for the multisampled target's own clear and for whether the depth-only prepass is allowed ("the prepass without a colour target leaves the clear's colour, which must then be the black it would have drawn"), and the seed blit at `:12337` reads `_hdr` before the main view overwrites it. A view need not cover the target (subviews, `r_screenFraction`, a GUI with a 3D view in it), and the menu and the load screen have no 3D view at all. "A later pass writes every pixel" would have to be proven at `SetBuffer` (`RenderBackend_NVRHI.cpp:4605`) for the whole command chain of the frame, and any new reader of `_hdr` would silently break it. The saving is 0.01 ms at full clock to 0.3 ms in the lowest power state. Not changed.
- **The blood colour chain built when no blood draws (item 6):** the chain is asked for by the front end when it adds a surface with an active blood stage (`tr_frontend_addmodels.cpp:2113`), and the back end draws a stage for every such surface (`RenderBackend.cpp:873`): the two say the same thing, so "build it the frame after a stage drew" (phase 6) saves nothing. The frames in which the pass costs nothing are frames whose blood is behind something, and only a query of the pixels drawn knows that, a frame late: newly seen blood would show its probe form for a frame or two. That changes the picture: the owner's call. Not changed.
- **`BindingCache` forgetting a set after 600 frames (item 6): correct, cheap, not changed.** No pointer to a freed set: the cache hands out counted handles and all 24 callers hold one for the draw; NVRHI's command list takes its own reference when it binds a set (`d3d12-resource-bindings.cpp:978`, `:1104`, `vulkan-resource-bindings.cpp:926`; `trackLiveness` is never turned off in the engine); `EndFrame` runs after `executeCommandList` (`RenderBackend_NVRHI.cpp:3938`) and lets go only what no draw asked for in 600 frames; both back ends forget their cached state at `close` (`d3d12-commandlist.cpp:320`, `vulkan-commandlist.cpp:74`), so no pointer is compared across frames. Cost, counted with new counters (`listBindingSets`: `BindingCache::PrintCost`, `BindingCache.cpp:254`; dx-15, `run-dx-p6h-bind-15.log`): the level's first view makes 153 sets in 0.87 ms (71 in the first frame, 0.45 ms); turning round after 700 frames away: 5 and 11 sets in the frame of the turn, 0.02 and 0.05 ms. The limit is in frames, not seconds (2.5 s at 240 frames a second); at these costs that does not matter. **For the director's point (c):** I changed nothing about how sets live or die: the 600-frame rule, the sweep of 64 entries a frame and `Clear` are as they were; only counters and one console command were added. `sk`'s numbers are not moved by my work.
- **The fork's older pipeline warm-up keeps its 3 s end** (see 1).
- **The model manager's 64 MiB upload chunk** (see 4).

## The second read of the pacing fix (item 1): what was read and what was run

Found: findings 2, 6 and 7 above, and outside the fix 9 and 10. The rest:

- **States run on the 60 Hz monitor** (dx-09, `dx_p1_statesA.cfg`, `dx_p1_statesB.cfg`, `r_swapInterval 1`, `r_dxPaceReport 2`): plain, covered by a topmost window, uncovered, minimised (the waits still end at every refresh), restored, moved, after `vid_restart`, after two size changes, `r_swapInterval 2`, paused, `com_smp 0`, `com_drawEarly 1`: 60 tics a second (59.3 to 61.0 round the changes), one tic a frame. Focus lost (a posted message and a real change of the foreground window): about 15.3 to 15.6 frames a second, unpaced as designed, the lock back 7.5 to 14.1 ms after the focus. `r_swapInterval 0` and `r_dxPaceByRefresh 0`: the timed loop, 60. `r_dxPaceAssumeHz 30` at 30 tics: 30.60 tics a second, 146 of 299 frames with no tic (the count itself, no guard needed). A map change and the menu (`disconnect`): paced after their loads.
- **The two branches the builder could only read are run now** (`r_dxPaceTest`, `DeviceManager_DX12.cpp:60`, `:1045`, `:1104`): a locked wait that runs out, and a present that is refused (`DXGI_STATUS_OCCLUDED`): 60 presents timed at about 59.7 tics a second, then the lock again.
- **Is the lock in step after a change?** Probe: `com_sleepRender 20` makes every frame a refresh late; were the lock one present early, the wait would find its signal there already and the present would count as timed. After the start, `vid_restart`, two size changes, the focus back, `r_swapInterval` 0 and back, a map change, both test branches (`run-dx-p1-step-09.log`) and eight more focus cycles (`run-dx-p1-step2-09.log`): every probe 100 % waits at the refresh, 60.00 tics a second (59.92 once). The state "one signal too many after a lost count" was not seen. `notShown 1` in the report goes with the window being covered or overlapped (the compositor), not with the lock being early: the probe is in step in those segments too.
- **Read and found right:** `Sys_Microseconds` (64 bits; the tick product overflows after about 28 years of uptime at 10 MHz); the spin wait is bounded by the wait's own time-out (`WaitFrameLatency` treats `WAIT_FAILED` as run out); `com_deltaTimeClamp` of 0 or less; threads: every new variable is read and written on the main thread only (`Present` and the frame loop), with `com_smp` 0 and 1; `m_windowVisible` is never false (dead code, not removed).
- **Noted, not changed:** making the lock costs one frame of 8 to 46 ms at each change of state (the builder's design: the queue is emptied).
- **Not reachable here:** a second monitor, a refresh rate that is not a multiple of the tic rate, 120 to 240 Hz, variable refresh; borderless and full screen (the director's).

## Report only (item 7)

- **The blood stage's reflection march** (`shaders\builtin\legacy\bumpyenvironment2.ps.hlsl:357`): the two picture-keeping bounds the brief offers are already in the tree: the loop leaves when its pixel leaves the view (`:361` to `:366`, "TRACK K ( WP-K6 )"), the ray is clipped to the near plane (`:232` to `:236`) and ends at `r_ssrMaxDistance` (`:357`, the `end` test). A further bound that leaves every pixel as it is would have to know that nothing lies ahead of the ray, which is the Hi-Z walk phase 6 priced at a week. Everything cheaper changes the picture (`r_ssrMaxSteps`, one march a pixel however many layers): the owner's call. Nothing built.
- **NVIDIA Reflex / NVAPI:** nothing done, as ordered. One fact from my runs that bears on it: a new exe name starts with an empty driver cache (see "Traps"), so any A/B of two exes for timing must run each twice.
- **GTAO per power state:** settings; nothing done.
- **Skinned draws' descriptor sets** (`RenderBackend_NVRHI.cpp:783` on): left alone, the 21 binding sites untouched. See the `BindingCache` entry above for what my counters add: `listBindingSets` prints the sets held, made and let go and the most made in one frame, which is the figure `sk`'s 300-model case needs watched.

## New since the brief (the director's message of 13:55)

- **N-4** (`idRenderProgManager::Init`'s stack frame): my work does not touch that function (`RenderProgs.cpp` equals the reference byte for byte). Nothing to do.
- **N-6** (shader debug data must not follow the C++ configuration): **built; the director's check passes.**
  - `neo\compileshaders.cmake`: the three `$<CONFIG:Debug>` choices are gone; every configuration passes the flags Release passed. A CMake option `SHADER_DEBUG_DATA` (default OFF) builds a second set with the flags Debug used to pass (`--embedPDB` for DXIL, `--PDB` for DXBC and SPIR-V) into a folder of its own, `base\renderprogs2_debug\<api>`; `neo\shaders\CMakeLists.txt` names that folder for the game's three shader targets (`Shaders`, `ShadersBake`, `ShadersRT`); the development blobs (`ShadersDev`) get none, the game never loads them by name.
  - The game: `+set r_shaderDebugBlobs 1` (`renderer\NVRHI\RenderProgs_NVRHI.cpp`, `R_ShaderBlobName`, the one place a blob's file is named, also for the keeper's `LoadShadersByIdentity`) loads a shader from `renderprogs2_debug` where its file is there and from `renderprogs2` where it is not, prints once that it does, and warns once naming the first file it missed. It is read whenever a shader is loaded, so it is a command-line cvar (`CVAR_INIT`).
  - **The check** (`n6cycle.sh`, outputs in `phase7\dx\n6`): (0) the folder as the old script's Release builds left it kept (427 files, 128,709,110 bytes); (1) blobs deleted, Release build with the new script (dx-19): **EQUAL** byte for byte; (2) blobs deleted, **Debug build writes them** (dx-20-dbg, the tree's first Debug build): **EQUAL**; (3) Release build after it (dx-21): **EQUAL**. Before the change step 2 left blobs up to seven times larger that step 3 did not replace.
  - `build-mx` was not configured by hand: the build regenerated its project files by itself when it saw the changed script ("CMake is re-running", `logs\build-dx-18.log`), with its cache as it was.
  - **OPEN:** the option ON once (in a build folder of my own, `phase7\dx\n6test`, which adds the tree's `neo\shaders` as it is and writes to `<tree>\content`, so neither `build-mx` nor the blobs the game runs on are touched), and the game with the cvar.
  - **What it touches besides:** with the debug set loaded the keeper's list learns a second set of shader keys (the bytes differ), so the first run with it makes its pipelines at first draw like a first launch; the stripped set's lines stay for ten runs.
- **(b) the pause when the window loses the focus: built, OPEN: its run.** `com_pauseInBackground` (default 1 = as today), defined once in `framework\Common.cpp`. With 0 the loss of the focus is not passed on: neither `com_pause 1` nor `com_activeApp 0` is set, so the game is neither paused nor slowed to the background's 15 Hz (`sys\win32\win_wndproc.cpp`, `sys\sdl\sdl_events.cpp`); getting the focus is as it was, and the sound's mute and the mouse follow the window in either case. It covers both cvars on purpose: a rig run that is not paused but runs at 15 frames a second still counts its cfg's frame waits four times too long. The SDL file is not compiled on Windows: that edit is by reading only.
- **(c)** `sk`'s binding sets: answered under `BindingCache` above.

## Traps of the rig found on the way (they bear on every agent's runs)

1. **A game that loses the foreground is paused** (`win_wndproc.cpp:315` sets `com_pause`), while a cfg's `wait N` goes on counting frames at 15 a second: a fight that does not fight, a `setviewpos` that shows nothing, a `ui_` cvar that never arrives. Seen at 12:14 in a picture run (the wrong view from the third load on, the run twice as long). `holdcfg.py` rewrites a cfg so that every wait sets `com_activeApp 1` and `com_pause 0` again every 10 frames; all my runs since use it, and the pacing runs always did. The cvar the director asks for is OPEN.
2. **A cvar set with `+set` on the command line comes back.** The profile, read when the first map signs the player in, applies the command line's `+set` again (`framework\PlayerProfile.cpp:203`, stock): a value changed in the console after the start is put back at that moment. My first growth run died of it (the cap back at 8 MiB).
3. **A new exe name starts with an empty driver shader cache** (D3D12 and Vulkan): its first launch compiles every pipeline anew (1.5 to 7 s on this PC), its second does not. Every first launch of a `dx-NN.exe` is that case.
4. **A run that is stopped from outside leaves its settings in the save folder** (`rigrun.py` puts the settings file and the profile back only at a normal end). After each such stop I copied both from `testrig\save\base`.
5. **Two games of one agent in one save folder** (before `rigrun.py` serialised them): one of mine saved the other's changed settings as "the one to put back", and `save-dx`'s settings file carried `com_engineHz 20` from about 10:50 to 11:25. Runs touched: the dx-07 pipeline table (counts stand), `statesA-08`, three digest runs (digests equal).

## Tests written and run

| Script or cfg | What it covers | Result |
|---|---|---|
| `dx_p1_late.cfg`, `dx_p1_late2.cfg` + `pace_read.py`, `pace_n.py` | tics a second with late frames at 1 to 4 refreshes a tic; the refresh count against DXGI's | finding 2: fails on dx-02, passes on dx-03, dx-09 |
| `dx_p1_statesA.cfg`, `dx_p1_statesB.cfg` + `dxrig.py` (window actions: minimise, cover, move, focus; no key is ever sent) | every window and swap chain state reachable here | 60 tics a second in each; finding 6 |
| `dx_p1_step.cfg`, `dx_p1_step2.cfg` | is the lock in step after each change | in step, 17 probes |
| `dx_p2_fight.cfg`, `dx_p2h_fight.cfg` | pipelines made in play: a fight, `vid_restart`, a second map | finding 1 |
| `dx_p3_remove.cfg` | a removed device | finding 5 |
| `dx_p4_mem.cfg`, `dx_p4h_mem.cfg`, `dx_p4_mem3.cfg`, `dx_p4h_mem13.cfg` + `memwatch.py` | memory over 7 and 13 level loads, `vid_restart`, `reloadImages`, from inside and outside the game | finding 4; Vulkan OPEN |
| `dx_p4h_fightmem.cfg` (dx-16) | upload chunks made in a fight, 64 KiB against 1 MiB | nothing to fix |
| `dx_p5_optick.cfg` (dx-11) | a save while a capture runs, quit | finding 3: 12 dead writes before, 0 after |
| `mkgrow.py`: `dx_p6_grow_*`, `dx_p6_plain_*`; `mkgrow2.py`: `dx_p6_g2_grow_*`, `dx_p6_g2_plain_*`, hold forms | the static sets' growth forced through loads, fights, interactions, a reload in play; read-back of every block; damage control; pictures | finding 8: 0 unequal, both APIs |
| `dx_p6_bind.cfg`, `dx_p6h_bind.cfg` | binding sets made when turning round after 100 and 700 frames | 5 and 11 sets, 0.02 to 0.05 ms |
| `imgpair.py` | `imgdiff.py`'s figures for any two pictures, with the box of what differs | used for finding 8 |
| `holdcfg.py`, `mkcfg.py` | a cfg that cannot be paused by a lost focus | trap 1 |
| `mapsym.py`, `keeper_list.py` | a fault offset to its function by the linker map; a readable print of the keeper's list | findings 0 and 3 |

## Proof on the last exe

**OPEN, all of it**, on the exe that follows N-6 and the pause cvar: the reference digests and `simdTest`; the Debug round `f_dbg.cfg` in a Debug build; the growth cfg in the Debug build; a fight on Vulkan against pace-8; 20 quits; the picture comparison of three fixed views; the pipeline table; the pacing runs; the memory run; the removal's log line. Digests so far: dx-01, dx-05, dx-06, dx-07 gave `clipTraceTest` `0xbbee187f` (second run equal) and `clipSectorTest` set `0x48128b22`, order `0x6917c14c`, 0 missed, 0 wrong, pack parity 0 diffs.

## Files changed in my tree (31; `all.diff` is OPEN)

| File | What |
|---|---|
| `extern\nvrhi\src\d3d12\d3d12-resource-bindings.cpp`, `d3d12-graphics.cpp`, `d3d12-compute.cpp`, `d3d12-meshlets.cpp` | NVRHI: a refused root signature is answered with null, not dereferenced (0) |
| `framework\common_frame.cpp` | tics from the refresh count with its remainder; the tic rate before the pacing's word; `showAgeToPicture` (2, 6, 11) |
| `libs\optick\optick_core.cpp` | the ended thread's storage pointer; `GPUStorage::Stop`'s check (3) |
| `renderer\BindingCache.cpp`, `.h` | cost counters, `PrintCost` |
| `renderer\Image.h`, `ImageManager.cpp` | the upload list lives for one load and is executed every 32 MiB (4) |
| `renderer\NVRHI\Framebuffer_NVRHI.cpp` | the keeper's warm-up after the framebuffers are made again (1) |
| `renderer\NVRHI\RenderBackend_NVRHI.cpp` | the keeper's list written at shutdown and when the caches are cleared; its shutdown (1) |
| `renderer\NVRHI\RenderProgs_NVRHI.cpp` | a shader's identity noted; `LoadShadersByIdentity`; the heat haze flag (1, 11) |
| `renderer\PipelineCache.cpp`, `.h` | the pipeline keeper; `R_SlowCreate` at 0.5 ms (1, 11) |
| `renderer\RenderBackend.cpp`, `.h` | the heat haze flag read; `PrintBindingSetCost` (11) |
| `renderer\RenderCommon.h`, `RenderSystem.cpp`, `RenderSystem.h` | `GetFramePacing` with the two counts (2) |
| `renderer\RenderProgs.h` | `renderProg_t::builtInHeatHaze`; `LoadShadersByIdentity` (1, 11) |
| `renderer\RenderSystem_init.cpp` | the keeper's warm-up at the end of a level's load; `listBindingSets` (1) |
| `renderer\VertexCache.cpp`, `.h` | the static sets start at 16 MiB; `StaticGrowTarget` (8) |
| `sys\DeviceManager.cpp` | NVRHI's message is no format string (9) |
| `sys\DeviceManager.h` | `GetFramePacing` with the two counts (2) |
| `sys\DeviceManager_DX12.cpp` | the refresh count; `r_dxPaceTest`; `PresentFailed`; `dxTestRemoveDevice`, `dxMemInfo`; the report's new fields; the keeper put in front of the device (1, 2, 5) |
| `sys\DeviceManager_VK.cpp` | the keeper put in front of the device; `vkMemInfo` (1, 4) |
| `sys\win32\win_glimp.cpp`, `win_wndproc.cpp` | the monitor's rate read again (7) |
| `sys\win32\win_input.cpp` | the joystick thread's clock (10) |

Outside the tree I wrote only into `phase7\dx`, `phase7\logs` and `phase7\bin` (through the tools), `testrig\save-dx` and `testrig\base-dx\base\dxshots`, `dxpic` (screenshots; my own new folders, none of the linked ones). In `save-dx\base` I replaced `D3BFGConfig.cfg` and `savegame\profile.bin` with the rig's originals four times (trap 4) and deleted my own `generated\pipelines2_*.txt` between test launches.

## Open (14:32), in the order I take it

1. N-6's check (running): Release alone, Debug, Release, the blob folder compared each time; then the option ON in `n6test`, and the game with `r_shaderDebugBlobs 1`.
2. The image list's final wait: 40 loads on Vulkan, the memory cfg on D3D12, load times.
3. The pause cvar's run (`dx_p8_pause.cfg` with the posted focus loss, default and 0).
4. The proof section on the last exe, the Debug round included; a shipped list serving a first launch.
5. `all.diff`, the final file list, the line numbers of this report checked once more against the last tree.

Done since the stop: the tree checked and built (dx-17); the first launch on an empty driver cache with the warm-up's limit gone (0 made in play); digests and `simdTest` on dx-17 (equal to the reference); Vulkan's memory over 13 and 40 loads for three exes, the climb's cause and its fix; where a draw's constants go.

## Not done, not run, not proven (as of now; the final list replaces this)

- Alt+Enter was not pressed (refused, and windowed runs only); `MakeWindowAssociation` not added.
- No second monitor, no variable refresh, no 120 to 240 Hz, no rate that is not a multiple of the tic rate; borderless and full screen not run.
- Findings 7, 9, 10: by reading only.
- NVRHI's upstream state not looked up (no network).
- The model manager's 64 MiB upload chunk is left; the fork's older warm-up keeps its 3 s end.
- Nothing of item 7 was built.
