# Session Handoff — Dynamic AAS Overhaul, AI Toolkit, Sharelock & DoD Reformatting (`aas-dod-overhaul-2026-12-18`)

**Date:** 2026-12-19  
**Plan Revision:** **Revision 3** (all 10 packages audited 1-by-1 by Claude Opus 5.5 and double-checked by Gemini Neon / Gemini Carbon against restructured `rbdoom-j91m` @ `b6b8836d`)  
**Status:** **READY FOR IMMEDIATE IMPLEMENTATION — `0` open decisions, `0` engine files modified yet**  
**Next Action:** Start **`WP-AD0`** in a fresh worktree off `b6b8836d` (exact commands below).

---

## 0. Start Here — Verified Repo, Worktree & Build Commands (Windows PowerShell 5.1)

- **Live Engine Tree:** `W:\NecroGame\claudespace\rbdoom-j91m` (branch `join-91m` @ **`b6b8836d`**, clean working tree).
  - **Do NOT touch `W:\NecroGame\Sink`** — that is an older `v001` checkout.
- **Keep A/B Baseline Binary Untouched:** `W:\NecroGame\claudespace\build-win-j91m\Release\RBDoom3BFG.exe` is already built on clean `b6b8836d`. Keep it untouched as the `WP-AD0` A/B baseline executable!
- **Create a dedicated worktree & build dir for `WP-AD0`** (following the repo's `rbdoom-*` / `build-win-*` convention):

```powershell
# 1. Create clean worktree off b6b8836d
git -C 'W:\NecroGame\claudespace\rbdoom-j91m' worktree add -b aas-dod-ad0 'W:\NecroGame\claudespace\rbdoom-ad0' b6b8836d

# 2. Configure with exact machine toolchain & flags (Visual Studio 17 2022, DX12 + Vulkan + Steam Audio)
A:\Programs\CMake\bin\cmake.exe -G "Visual Studio 17 2022" -A x64 `
  -DUSE_DX12=ON -DUSE_VULKAN=ON -DSTEAMAUDIO_BAKE=ON -DRETAIL=OFF `
  -S 'W:\NecroGame\claudespace\rbdoom-ad0\neo' `
  -B 'W:\NecroGame\claudespace\build-win-ad0'

# 3. Build game + map/AAS compiler + router baker
A:\Programs\CMake\bin\cmake.exe --build 'W:\NecroGame\claudespace\build-win-ad0' --config Release --target RBDoom3BFG rbdmap aasrouterbake
```

> **CRITICAL CMake trap:** `neo/CMakeLists.txt:518, 536, 878, 881` and `tools/compilers/CMakeLists.txt:24, 27` use `file(GLOB)` **without `CONFIGURE_DEPENDS`**. Whenever you add a new `.cpp`/`.h` (e.g., `AnimCensus.h`, `RenderBackend_skincensus.cpp`, `AI_tacticalNgram.cpp`, `FNV64.h`), you **must** re-run the `cmake -S ... -B ...` configure step before building!

- **Environment & Drive Rules:**
  - Shell is **Windows PowerShell 5.1** (use `;` + `$LASTEXITCODE`, never `&&`/`||` or POSIX `grep`/`head`/`tail`/`rm -rf`).
  - Route scratch scripts, temporary outputs, and logs to **`W:\sandbox\temp\`** (avoid writing disposable files to `C:\`).
  - **NEVER** run blind recursive globs/greps across `W:\NecroGame\claudespace\plans\` (~769k files) — always target exact subdirectories/files.
  - **Linux builds:** This Windows PC has no WSL/Docker; keep code strictly MSVC + GCC/Clang clean (`-ffp-contract=off`, no MSVC-only pragmas/intrinsics without guards) for verification on the separate Linux machine.

---

## 1. What Is Already Done

1. **Three standing holds lifted (2026-12-18):**
   - `E-R77-3` / `Q-D2` lifted in [../engine-fixes-plan.md](../engine-fixes-plan.md) (192-prop outdoor strip playability restored under `WP-AD5` & `WP-AD8`).
   - `HANDOFF.md` §0.6 lifted (narrowed) in [../single-map/HANDOFF.md](../single-map/HANDOFF.md) (model props + blocking-only dynamic obstacles/doors alongside `aas_router`; offline wide-door `.nld4` baking remains closed).
   - `E17` narrowed to `E20` in [../map-graph/phase2c/01-DECISIONS.md](../map-graph/phase2c/01-DECISIONS.md) (runtime world deformation / BSP re-tessellation still refused; blocking-only overlays approved).
2. **All 10 packages audited & synced to `b6b8836d` (post-29-file split):**
   - Every file path, line number, struct size, and cross-package contract in [00-PLAN.md](00-PLAN.md), [RULINGS.md](RULINGS.md), and `packages/WP-AD0.md`..`WP-AD9.md` was verified 1-by-1 by Claude Opus 5.5 and double-checked by Gemini Neon / Gemini Carbon against `b6b8836d`.
3. **All 8 Owner Decisions settled (2026-12-19):** Zero open questions remain.

---

## 2. Settled Owner Decisions (`OD-1`–`OD-8`)

Full text & rationale live in [RULINGS.md](RULINGS.md). Summary of locked rulings:

| ID | Settled Choice | Rule to Implement |
| :--- | :--- | :--- |
| **`OD-1`** | **(A)** | `settingsHash32` mismatch emits `developer` warning by default; `aas_strictSettings 1` hard-refuses (`WP-AD4`, `WP-AD7`). |
| **`OD-2`** | **(B)** | Flip `aas_router` default `0 -> 1` **only after** `WP-AD4` + `WP-AD7` (`contentHash64` + `nlw5` / fly) pass Gates A4 & AAS-C. |
| **`OD-3`** | **(A)** | **Ship `WP-AD2` group-serial Bucket B parallel `CreateFrame` pose batching UNCONDITIONALLY** in Sub-phase B2 (`r_poseBatchSort 0 -> 1` after `WP-F1` merges & Gate AD2-3 passes; **no `> 0.50 ms` census gate!**). |
| **`OD-4`** | **(A)** | Keep `g_clipSectorAuto 0` until live `clipCensus` measures 64k prop saturation (`CLIPSECTOR_DEPTH` real base is `12` growing to `16`). |
| **`OD-5`** | **(A)** | `WP-AD8` static-prop rows driven by worldspawn map key `"staticPropRows" "1"` + skip-in-place; `g_staticPropRows` is an SP-only `InitFromNewMap` override refusing `SaveGame` on mismatch. |
| **`OD-6`** | **(A)** | Fix `idDoor` `playerOnly` override bug (`Mover_binary.cpp:2262-2308`) under `aas_obstacleFix 1` via separate `LOCK` / `PLAYERONLY` per-owner channels (`WP-AD4`). |
| **`OD-7`** | **(A)** | Add `"aas_obstacle"`, `"ai_obstacle_tier"`, and `"aas_solid"` to `base/def/func.def` / `moveable.def` + TrenchBroom FGD rows (`WP-AD5`, `WP-AD8`). |
| **`OD-8`** | **(A)** | Gate `.baas` v2 global-ID LRU cold-page streaming strictly behind post-`WP-AD7` RAM threshold (`idAAS::FileBytes > 1.5 GB` or RSS `> 12 GB`) (`WP-AD9`). |

---

## 3. Reading Order & Phased Execution Roadmap

Read [00-PLAN.md](00-PLAN.md), [RULINGS.md](RULINGS.md), and the active package spec before editing code:

1. **Phase 0 (Ship 1st — Zero Behavior Change):**
   - [WP-AD0.md](packages/WP-AD0.md) — Censuses, `clipCensus` command registration, split `WP-U0` anim/skin port, `AASBuild_file.cpp` 64k hash fix, Win64 QPC fix, baseline ledger.
2. **Phase 1 (Parallel Lanes after `WP-AD0` — `0` `BUILD_NUMBER` Bumps):**
   - **Lane 1A:** [WP-AD1.md](packages/WP-AD1.md) — Event Queue Binary Min-Heap & `idClass` Intrusive Chain (zero file overlap).
   - **Lane 1B:** [WP-AD2.md](packages/WP-AD2.md) — Renderer Front-End DoD (Sub-phase B1 immediately after `WP-AD0`; Sub-phase B2 — `contactedLights`, `R_AddModelBatch`, and unconditional `OD-3` Bucket B `R_RunPoseBatchJob` — strictly **after sibling `WP-F1` merges**!).
   - **Lane 1D (strictly sequential):**
     - [WP-AD3.md](packages/WP-AD3.md) (Immutable Flat SoA `idReachability`) →
     - [WP-AD4.md](packages/WP-AD4.md) (Obstacle Fixes, Per-Owner Sets, `globalEpoch` Flow, Consult-10 Router) →
     - [WP-AD5.md](packages/WP-AD5.md) (Settle Two-Tier Overlay, 64u Prop Grid, `E-R77-3` Fix) **&** [WP-AD6.md](packages/WP-AD6.md) (512-Slot C3 Memo, C2 Unreachable Reject, C1 N-Grams).
3. **Phase 2 (Single Coordinated Binary / Sharelock Wave — `0` `BUILD_NUMBER` Bumps):**
   - **Lane 2A:** [WP-AD7.md](packages/WP-AD7.md) — Zero-Copy Normalized `.baas` v1, `FNV64.h`, `RTG2`/`"stamp"`, `Prefetch_Take` fixes, `nlw5` (after `WP-AD3`, `WP-AD4`, `WP-AD6`; aligned with `WP-CQ6`).
   - **Lane 2B:** [WP-AD8.md](packages/WP-AD8.md) — Sharelock & Map-Key Skip-In-Place `staticPropTable_t` (after `WP-CQ2`, `WP-AD2`, `WP-AD5`, `WP-AD7`, `WP-CQ6`, `WP-SL0`–`SL6`, `WP-EC1`–`EC3`).
4. **Phase 3 (After `idSinkXWorld` Facade Linked + Moveables on SinkX):**
   - [WP-AD9.md](packages/WP-AD9.md) — `idSinkXWorld` `SX_EVENT_SLEEP`/`WAKE` Switchover, Conditional `.baas` v2 (`OD-8`), & 300-AI / 64k / 120 Hz Acceptance.

---

## 4. Immediate Kickoff: `WP-AD0` Execution Checklist

Start here immediately in `W:\NecroGame\claudespace\rbdoom-ad0` (full details in [WP-AD0.md](packages/WP-AD0.md)):

1. **Register missing `WP-U0` collision console commands:** `idClip` telemetry methods are already live (`Clip.cpp:310, 1936, 2073`, `Clip_selftest.cpp:377, 742`), **but** `clipCensus`, `clipTraceTest`, and `clipSectorTest` are NOT registered. Port handlers to `SysCmds_tests.cpp` (after `:1090`), prototypes to `SysCmds_local.h:94`, and registrations to `SysCmds.cpp:2173-2177` (`clipCensus` outside `#if !defined(ID_RETAIL)`, test cmds inside).
2. **Port ONLY missing anim + skin census from `origin/cacked_skinning` `1b4fb431` onto split `b6b8836d` files:**
   - **Anim:** `Anim_Animator.cpp:1385`, `Anim_Channel.cpp:877`, `Anim.cpp:1242`, new `AnimCensus.h`. **MUST wrap `AnimCensus` hooks in `Anim.cpp` with `#if !defined( DMAP )`** or `rbdmap` fails to link (`tools/compilers/CMakeLists.txt:47-49` compiles `Anim.cpp` without `Anim_Animator.cpp`/`Anim_Channel.cpp`!).
   - **Skin:** **DROP `tr_trace.cpp`** (already live at `:595-743`). **ADD `Passes/SsrRtPass.h:248-254`** (`SSR_RT_ZONE_BLAS_STATIC`/`_ANIM`). Put skin census implementation in new `RenderBackend_skincensus.cpp`; hook `RenderBackend_NVRHI.cpp:684` **AND `:1376` (`GL_BlockingSwapBuffers` → `SkinProfilePublishCompletedFrame`)**, `Model_md5.cpp:1556`, `Model_gltf_anim.cpp:1467`, `RenderBackend.cpp:534, 854, 1415`, `RenderBackend_NVRHI_Caches.cpp:735`, `SsrRtPass.cpp`, `SsrRtPass_scene.cpp:1255, 1790`, `tr_frontend_addmodels.cpp`, `RenderSystem_init.cpp:260, 759`. Add **`BINDING_LAYOUT_GLASS_PBR_SKINNED`** (`RenderCommon.h:1643`) & **`BINDING_LAYOUT_POST_PROCESS_INGAME_SKINNED`** (`:1555`) to `R_IsSkinnedBindingLayout`; omit `BP_REFRACT`.
   - **Re-run CMake configure** (`file(GLOB)` without `CONFIGURE_DEPENDS`) and port the 1-line Win64 QPC fix in `neo/tools/compilers/main.cpp:628` (`li.QuadPart`). Verify BOTH `RBDoom3BFG` and `rbdmap` build & link cleanly.
3. **Add thread-safe `r_frontendCensus`** (`extern` `RenderCommon.h:1980`): `R_AddSingleLight` (`:1281, :1365`) and `R_AddSingleModel` (`:2263, :2479`) run as parallel jobs — accumulate per-job and fold atomically (+ CAS for max ticks).
4. **Add `g_eventCensus`** in `Event.cpp:515, 578, 646`.
5. **Add `aasLoadCensus` defined in `neo/aas/AASFile.cpp`** (**NOT** `SysCvar.cpp`, which breaks `rbdmap` link!), `extern` in `AAS_routing.cpp` & `AASFile_router.cpp`, plus the synthetic `om64k` obstacle & cluster-1 reflood diagnostic command.
6. **Apply `AASBuild_file.cpp:34-58, 563` hash scale fix:** `VERTEX_HASH_BOXSIZE (1<<8)`, `EDGE_HASH_SIZE (1<<19)`, `SetGranularity` in `SetupHash()`, **AND `ResizeIndex(file->vertices.NumAllocated())` / `edges`** immediately after `SetSizeEstimate()` (`:563`).
7. **Run Gates AD0-1..AD0-3** (A/B Release parity vs untouched `build-win-j91m\Release\RBDoom3BFG.exe`, SHA-256 byte-identical `.aas*` across all sizes on `d400` + `om32k_split_d370`, `om64k_split_hull_seeded` timing, full baseline ledger).

---

## 5. High-Severity Traps Already Solved (Do Not Regress!)

Keep this cheat sheet handy when implementing `WP-AD1` through `WP-AD9`:

- **`WP-AD1` (Events):** Default-member-initialize `heapPos = -1` on `idEvent` (else `.bss`-zeroed `EventPool` crashes on first `ClearEventList()`); latch BOTH `heapModeActive` & `heapVerifyActive` in `ResetMapStats()` (first-map `GAMESTATE_NOMAP` skips `MapShutdown`); use a `32 KB` static/`idScratchScope` index buffer in `Save()` (never `256 KB` on stack); refuse NULL `ReadObject` before `Take()`.
- **`WP-AD2` (Renderer):** `allowShadowInViewID` does not exist (use `REHF_SHADOW_LIGHT_SUPPRESS`); **`static_assert(sizeof(viewLight_t) == 1264)`** (`RenderCommon.h:578`) forbids adding fields to `viewLight_t` (put `contactedLights` side table on `viewDef_t`); append **`uint32 poseSortKey`** (`+0 B` on `renderEntity_t`, zero `memcmp` padding gap at `RenderWorld.cpp:581`) and clear `shell.poseSortKey = 0` in `Item.cpp:265`; grow/sync `cullHot` in `AddWorldModelEntities` & `R_ReCreateWorldReferences`; reset `entityPack` counts in `FreeDefs()`; dual-write in `R_SetEntityDefViewEntity`; register new batch jobs with `REGISTER_PARALLEL_JOB`.
- **`WP-AD3` (AAS Flat SoA):** Exact 52 walker loops (39 game + 13 compiler); keep legacy linked lists in compiler + call `FlattenReachabilities()` (`AASBuild.cpp:1337, 1443, 1450`); add pre-AD4 `idAASLocal::reachDisableCount[]` so `idAASFile` stays immutable; update `idAASFileLocal::MemorySize()` (`AASFile.cpp:1517-1569`).
- **`WP-AD4` (Obstacles + Router):** `EDGE_USE_STOCK` MUST be **`nl::NONE - 1` (`0xFFFFFFFE`)** (never `0xFFFE`, which collides with edge `65534`!); flow fields use monotonic `uint32 globalEpoch` with mismatch/LRU-takeover/wrap guards; release per-owner area keys in `~idDoor`/`~idFuncAASObstacle`/`~idFuncAASPortal`; make `scopedAASBatch_t` nestable (depth counter for recursive `companion` doors).
- **`WP-AD5` (Settle Overlay):** Hook `Rest()`/`Activate()`/`SetOrigin()` (filtered to `idMoveable`/solid non-projectile; drop `Evaluate`/`RestoreState`/`Killed`); dwell MUST check **`phys->IsAtRest() && gameLocal.time - phys->GetRestStartTime() >= ai_dynObsSettleMs`** (`GetRestStartTime() == -1` while awake!); place drain at **`Game_local_frame.cpp:1237`** (strictly outside `:1240` `ai_neighborGrid` gate!).
- **`WP-AD6` (AI Toolkit):** No `ai_cacheAreaMoveDist`; use 512-slot (~22 KB) shared area hash cache (never 2.5 MiB `[MAX_GENTITIES][2]`); C2 directed edge rule is `(r.travelType & ~M) == 0 && (area[u].travelFlags & ~M) == 0` (never test `area[v]`, preserving dry→water goals!) + bypass portal-start C2 when `!aas_runtimeFixes`; update all **8** `AAS_vis.cpp` sites (`aasVisModeNames[9]` + `:1630` periodic refresh); narrow `avgDwellTics` to `uint16` for exact `24 B` `aiNgramEntry_t`.
- **`WP-AD7` (`.baas` v1 + `nlw5`):** Use `0 MB` zero-copy `NormalizeToReloadedState()` (never `idFile_Memory` on 555 MB `.aas`!); retain `crc = c` at `AASFile.cpp:1388-1394`; zero-init `portal = {}` (`:1253`, uninit `maxAreaTravelTime` stack garbage!); guard `WorldDigest` against `extensions[0] == "cm"` + validate `headerCRC32`; respect `Prefetch_Take` one-shot (use `LocateFile`, remove `GetFileLength` probes at `AAS_router.cpp:261, :318`); pass `NL_FORMAT` env var to standalone `aasrouterbake`; compute `rtdContentHash64` in `rd_native.h` after `:54`; drop `RVOF`/`RREV` on disk (~25–46 MB saved).
- **`WP-AD8` (Static Props):** Use world-owned `idClipModel` (`entity = gameLocal.world`, `id = row + 1`, `~264 B/prop` total) — **0 changes to `contactInfo_t`/`trace_t`**; keep `MapInlineEligible` & skip-in-place (`WorldStore` ordinals!); split build (`LoadMap`) / unlink (`MapClear`) / link (`BindAndLinkStaticProps(world)` at `Game_local_spawn.cpp:1636` & `Game_local.cpp:1931`) / destroy (before `clip.Shutdown()`); disqualify non-unit `modelscale` (`CollisionModel_translate.cpp:896` `Transpose()` inversion); add `GetModelNumVertices`/`GetModelNumPolygons`; concave guard on `>= 48u`; store `propBakeCRC` in `baasHeader_t` offset `108`.
- **`WP-AD9` (SinkX + Conditional `.baas` v2):** Link `sinkx` into `${APP_NAME}` (`neo/CMakeLists.txt:1439`); `sxStatus_t GetBodyOwner(sxBodyHandle_t, uint32&) const`; use persistent `reportedAsleep` bitset (NOT `pendingWakes`, wiped by `EndWakeClosure()`) + **delta** `eventsDropped != prevEventsDropped`; retain `idMoveable` remove/hide/bind hooks; gate `.baas` v2 strictly behind **`OD-8`** (`> 1.5 GB` `FileBytes` / `> 12 GB` RSS).

---

## 6. Standing Invariants Quick Check
- **Zero `BUILD_NUMBER` savegame bumps** across `WP-AD0`–`WP-AD8` (`WP-AD9` itself adds `0` save fields; any `1436 -> 1437` bump belongs strictly to the prerequisite SinkX switchover PR).
- **OOP Cap 6 Rules:** Canonical integer keys, POD hot columns (`compile_time_assert`), private dual-write setters, `cvar = 0` bit-identical stock fallback, `*Verify 1` parity assertions, zero derived columns in saves/network.
- **Dedicated scratch buffers (`E-RECOIL-14`):** Neither `WP-AD4`'s `LocalDetour` nor `WP-AD6`'s C2 portal BFS may ever touch `idAASLocal::areaUpdate[]` / `portalUpdate[]`.
