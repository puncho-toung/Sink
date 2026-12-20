# Unified Performance & Efficiency Plan: Lossless Skinning, Animation & Collision Queries

**Status:** Comprehensive Design & Rotated Multi-Agent Adversarial Review Complete (Ready for Census Baseline + Phased Implementation)  
**Target Repository (READ-ONLY During Planning):** `/run/media/scythe/Extreme SSD/claudespace/work/unified-v2/rbdoom` (branch `UnifiedRenderer0.92`, base `daa03cbc`)  
**Supersedes / Integrates:** [plans/collision-queries-2026-12-14/00-PROPOSAL.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/collision-queries-2026-12-14/00-PROPOSAL.md) (`WP-CQ0`–`WP-CQ5`, Revision 2) + Lossless Skinning/Animation Track (`WP-F1`, `WP-F2`, `WP-SK1`, `WP-SK2`, `WP-SK3`) + Compiled Binary Collision Format (`WP-CQ6`) into one sequenced 12-package architecture  
**Design & Adversarial Review Panel:** **Fable** (`claude-fable-5-2` high), **Carbon** (`gemini-4-carbon` high), **Neon** (`gemini-4-neon` xhigh)  
**Revision 3 (2026-12-14):** adds Track 6 (sharelocked prefabs) and Track 7 (the editor-owned compile), eleven packages, in **section 11**. Designed and reviewed, not built. They were drafted against other trees than the twelve packages above (section 11 says which), and `WP-CQ6` carries three amendments from them (its Section 8).

---

## 1. Executive Summary & Unified Architecture

This plan combines **zero-quality-loss CPU/GPU skeletal animation & skinning optimizations** with the **exact-match collision query pipeline** (`WP-CQ0`–`WP-CQ6`) into a single integrated architecture built around five shared invariants:

1. **One Truth for Pose Freshness (`WP-F1` `poseVersion`):** An atomic monotonic `uint64` counter (`idAnimator::poseVersion`, read safely via `R_ReadEntityPoseVersion` through `renderEntity_t::poseVersionPtr` + scalar fallback) eliminates redundant rebuilds simultaneously across:
   - Renderer dynamic model instantiation (`UpdateEntityDef` / `MD5` / `glTF` bounds & surfaces),
   - Collision render-model tracing (`WP-CQ3` `traceSkinCache_t` position cache),
   - Ray-traced SSR animated BLAS updates (`SsrRtPass` joint hash fast path), and
   - Census-gated unified GPU compute pre-skinning (`WP-SK2`).
2. **One Verified Geometry & Weight Contract (`WP-F2`):** Strictly descending 8-bit bone weights (`w0 >= w1 >= w2 >= w3`, `sum == 255`) enforced at a single owner site in `Model_gltf.cpp` + `GLMB_VERSION 108 -> 109` cache bump + `BuildSurfaceSkinBounds()`, serving both per-surface collision culling (`WP-CQ3`) and branch-skipping GPU skinning (`WP-SK1.2`, `WP-SK1.3`, `WP-SK2`).
3. **Evidence-First Telemetry Before & Between Every Track (`WP-U0`):** Zero-overhead-when-off CPU (`uint64` ticks, nesting subtraction) + GPU (`SsrRtPass`, `BP_*` pass timers including newly added `BP_REFRACT` and split MSAA/1x depth) + exact-match verification (`clipTraceTest`, `clipSectorTest`, `g_clipCullVerify`, `r_traceVerify`, plus `dmap_phaseTimes` / `.cm` load timing). Costly speculative tracks (`WP-SK2` `r_skinCompute`, `WP-F2` `r_gltfMergeSkinnedSurfaces`, and `WP-CQ5` `Meshlet BVH`) stay **off (`0`) and strictly census-gated** until live runs justify them.
4. **Hard Source-Verified Correctness:** Across 6 rotated cross-agent reviews and direct source verification, major latent traps—including **dead `idSIMD_SSE` on Linux/Win64/macOS**, **D3D12 duplicate `COLOR0` input-layout failure**, **`v108` `.bgltf` unsorted weights**, **`UpdateEntityDef` intra-frame trace staleness**, **Vulkan `VUID-00328` storage buffer alignment**, **unguarded `cross(N, T)` `NaN` risks**, **static VB missing `canHaveRawViews`**, and **parallel `R_VolumetricFogCasterChanged` races**—were caught and designed out prior to writing a single line of engine code.
5. **Direct Compiled Binary Collision Files (`WP-CQ6`):** `dmap` / `rbdmap` / entity collision writes emit clean little-endian compiled binary `CMBF` v2 directly to `.cm` (and standalone render-model `.bcmodel` via `CMBM` v2), stripping dead `checkcount`/`side`/`sideSet` scratch fields and host-ABI `polygonMemory`/`brushMemory` coupling before `WP-CQ4` modifies in-memory CM structures while eliminating duplicate `generated/<map>.bcm` transcoding and first-load `idLexer` parsing.

### Complete 12-Package Index

| Pkg | Track | Title | Activation / Gate | Spec |
|---|---|---|---|---|
| **`WP-U0`** | 0 (Gate) | Unified Measurement, Telemetry & Verification Framework (`WP-CQ0` + `WP-SK0`) | Telemetry CVars default `0` (**Ship 1st**) | [WP-U0.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/packages/WP-U0.md) |
| **`WP-F1`** | 1A (Infra) | Animation & Pose-Version Foundation (`poseVersion`, parallel frontend fix, `SsrRtPass`, `idSmallTempArray`) | Always-on (after `WP-U0` baseline) | [WP-F1.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/packages/WP-F1.md) |
| **`WP-F2`** | 1B (Infra) | Skinned Model Bounds & glTF Caching (`GLMB_VERSION 109`, single weight sort, tangent key, `BuildSurfaceSkinBounds`) | `GLMB_VERSION 109`; `r_gltfMergeSkinnedSurfaces 0` | [WP-F2.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/packages/WP-F2.md) |
| **`WP-CQ1`** | 2 (Clip) | World-Space & Early-Out Bounds Culling + Out-of-Line `Clip.h` (`131072.0f` guard, `trmCache_t` `1e-3f`, 45° confirmed) | `g_clipCull 1` after Gate 4 | [WP-CQ1.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/packages/WP-CQ1.md) |
| **`WP-CQ2`** | 2 (Clip) | Flat Spatial Index on Static Clip Sectors (`Shutdown` guard, heap verify buffer) | `g_clipSectorGrid 1` after Gate CQ2 | [WP-CQ2.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/packages/WP-CQ2.md) |
| **`WP-CQ3`** | 2+1 (Trace) | Surface-Aware Render-Model Line Tracing & SIMD Position Skinning Cache (incl. `DrawVert_intrinsics.h` zero-weight fix) | `r_traceSurfaceCull 1`, `r_traceSkinCache 1` after Gate CQ3 | [WP-CQ3.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/packages/WP-CQ3.md) |
| **`WP-CQ6`** | 2 (Binary IO) | Compiled Binary Collision Format (`CMBF` v2 `.cm` / `CMBM` v2 `.bcmodel`, ASCII fallback, bounds validation) | `cm_writeBinary 1` (**Before `WP-CQ4`**) | [WP-CQ6.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/packages/WP-CQ6.md) |
| **`WP-SK1`** | 3 (GPU VS/CS) | Bindless Joint SRV (`t11`/`b3`), `BLENDINDICES`/`BLENDWEIGHT` `VS_OPT`, Per-Stage `FindShader`, Guarded TBN, `t_GroupToJob` | `r_skinJointBindless 1`, `r_skinVsOpt 1` (`CVAR_INIT`) | [WP-SK1.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/packages/WP-SK1.md) |
| **`WP-SK2`** | 3 (GPU CS Offload) | Unified `32 B/vert` Compute Pre-Skinning + Single `preSkinPool` + `PipelineKey::preSkinned` + `SsrRtPass` Unification | **`r_skinCompute 0` (Census-Gated `SK-5`)** | [WP-SK2.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/packages/WP-SK2.md) |
| **`WP-SK3`** | 4 (CPU SIMD) | Repair `idSIMD_SSE` (Win64/Linux/macOS + UB/OOB fixes) + Isolated `Simd_AVX2` + `com_simdMode` + Root Scan | `com_simdMode 2` after Gate SK3 | [WP-SK3.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/packages/WP-SK3.md) |
| **`WP-CQ4`** | 2 (Parallel) | Snapshot Isolation for Parallel Collision & Game-Physics Prep (dense `checkIndex`, 12 B side entries, serial snapshot) | Ready for parallel collision / SinkX | [WP-CQ4.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/packages/WP-CQ4.md) |
| **`WP-CQ5`** | 2 (Research) | Optional Meshlet BVH & 4-Wide SIMD Narrowphase (ascending `uint32` primID sort+dedupe) | **Gated on SinkX M5 + `WP-U0` Leaf Census (`default 0`)** | [WP-CQ5.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/packages/WP-CQ5.md) |

### Packages added in Revision 3 (Tracks 6 and 7; see section 11)

| Pkg | Track | Title | Depends on | Spec |
|---|---|---|---|---|
| **`WP-SL0`** | 6 (Gate) | Measurement first: the town maps in the game, the share of repeated prefabs in real maps | nothing (runs now) | [WP-SL0.md](packages/WP-SL0.md) |
| **`WP-PK1`** | 6 (Editor) | Prefab keys, the sharelock lock icon, Properties, the entity block, cohort keys | nothing (editor only) | [WP-PK1.md](packages/WP-PK1.md) |
| **`WP-SL1`** | 6 (Editor) | Sharelocked copies in the editor and in the map text | `WP-PK1`; lands with `WP-SL2` | [WP-SL1.md](packages/WP-SL1.md) |
| **`WP-SL2`** | 6 (Engine) | The engine reads chunks and placement records; the expanded view "as though unique" | `WP-EC2` | [WP-SL2.md](packages/WP-SL2.md) |
| **`WP-SL3`** | 6 (Compiler) | Sealing, areas and portals on expanded brushes; a chunk's drawn geometry compiled once | `WP-SL2` | [WP-SL3.md](packages/WP-SL3.md) |
| **`WP-SL4`** | 6 (Collision) | Collision baked as unique, stored shared, decoded into the one world model at load | `WP-CQ6`, `WP-SL2`, `WP-EC2` | [WP-SL4.md](packages/WP-SL4.md) |
| **`WP-SL5`** | 6 (Renderer) | Drawing placed copies with no entity | `WP-SL3`, `WP-SL0`'s numbers | [WP-SL5.md](packages/WP-SL5.md) |
| **`WP-SL6`** | 6 (Bakes) | Navigation, acoustics, light grid, probes: expansion, and what does not shrink | `WP-SL2`, `WP-SL3` | [WP-SL6.md](packages/WP-SL6.md) |
| **`WP-EC1`** | 7 (Editor) | The editor-owned compile: one dialog, `rbdmap` driven directly, progress bar, leak display | nothing | [WP-EC1.md](packages/WP-EC1.md) |
| **`WP-EC2`** | 7 (Engine) | The engine stops building collision; what `dmap` in the console still does; every route that breaks | `WP-EC1`, the kit migration, `WP-CQ6` | [WP-EC2.md](packages/WP-EC2.md) |
| **`WP-EC3`** | 7 (Engine) | Engine-only bakes started from the editor: the start-up shortcut | `WP-EC1`, `WP-EC2` | [WP-EC3.md](packages/WP-EC3.md) |

---

## 2. Source-Verified Engine Baseline (`UnifiedRenderer0.92` @ `daa03cbc`)

All constants and structural baselines below were verified directly against `work/unified-v2/rbdoom/neo/` and `rbdoom/neo/extern/nvrhi/`:

- **Frame Ring & Joint Memory:** `NUM_FRAME_DATA = 3` ([precompiled.h:98](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/idlib/precompiled.h#L98)); `VERTCACHE_JOINT_MEMORY_PER_FRAME = 2560 * 1024` (`2.5 MiB`, [VertexCache.h:44](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/VertexCache.h#L44); the `256 KB` macro at `:105` sits in dead `#else`). `AllocJoint` currently aligns every allocation to `uniformBufferOffsetAlignment = 256` ([VertexCache.cpp:1491](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/VertexCache.cpp#L1491), [RenderBackend_NVRHI.cpp:4706](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/NVRHI/RenderBackend_NVRHI.cpp#L4706)) and throws `idLib::Error("Out of joint buffer cache")` on overflow ([VertexCache.cpp:1495](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/VertexCache.cpp#L1495)).
- **GPU Skinning Descriptor Layout & Slots:** `30` skinned `BINDING_LAYOUT_*` entries (`16` duplicated Set-0 blocks covering `22` layouts + `8` copied via `CopyBindingSetDescInPlace` in `RenderBackend_NVRHI.cpp:994-3420`). `RP_SURFLIGHTS_SLOT = 2` ([RenderProgs.h:258](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/RenderProgs.h#L258)), leaving `register(b3)` unused across `neo/shaders/` (`DEBUG_SKINNED` DX12 root signature = `61 DW <= 64 DW`). `19` builtin `.vs.hlsl` shaders compile with `USE_GPU_SKINNING` in [shaders.cfg](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/shaders/shaders.cfg#L1-L90); [skinning.inc.hlsl](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/shaders/skinning.inc.hlsl) is dead/unreferenced.
- **CPU SIMD Status:** `idSIMD_SSE` is **inactive on 64-bit Linux, macOS, and Windows x64**: Linux returns `CPUID_GENERIC` ([platform_linux.cpp:85-92](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/idlib/sys/posix/platform_linux.cpp#L85-L92)), Win64 omits `CPUID_MMX` ([win_cpu.cpp:805-820](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/sys/win32/win_cpu.cpp#L805-L820)), failing `Simd.cpp:81` (`CPUID_MMX && CPUID_SSE`). `cpuid_t` bits `0x02000..0x20000` are already assigned (`CPUID_CMOV=0x02000`, `CPUID_FTZ=0x04000`, `CPUID_DAZ=0x08000`, `CPUID_XENON=0x10000`, `CPUID_CELL=0x20000`, [sys_public.h:43-66](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/sys/sys_public.h#L43-L66)). `-ffp-contract=off` currently applies only to Release/RelWithDebInfo/MinSizeRel ([CMakeLists.txt:225-230](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/CMakeLists.txt#L225-L230)), omitted in Debug.
- **Model Binary Formats:** `GLMB_VERSION = 108` ([Model_gltf.cpp:52](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/Model_gltf.cpp#L52)); `MD5B_VERSION = 106` (keeps `idMD5Mesh::surfaceNum`). `Model_gltf.cpp` currently does not preserve authored glTF tangents cleanly across staging/chunking and lacks an explicit destructor.
- **Collision File Formats (`cm` / `bcm` / `bcmodel`):** `dmap` ([dmap.cpp:761-766, 880](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/tools/compilers/dmap/dmap.cpp#L761-L766)) writes plain-text ASCII `<map>.cm` via `WriteCollisionModelsToFile` (`CollisionModel_files.cpp:260`), then `LoadCollisionModelFile` (`:648-849`) parses ASCII `.cm` via `idLexer` on first load and transcodes a second copy to `generated/<map>.bcm` using `BCM_VERSION = 100` ([CollisionModel_load.cpp:4038-4455](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/cm/CollisionModel_load.cpp#L4038-L4455)). `BCM_MAGIC` (`:4039`) has a broken `'C'`/`'M'` bitshift collision, `.bcm` serializes dead runtime `checkcount`/`side`/`sideSet` fields and host `sizeof`-coupled `polygonMemory`/`brushMemory` with 4-byte misaligned `AllocPolygon` strides (`:756`), and `MapGraphDirector.cpp:1252-1282` lexes ASCII `<map>.cm` headers for CRC computation.
- **Telemetry Baseline:** Only `g_clipProfile` (`CVAR_BOOL`, [Clip.cpp:1008](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/d3xp/physics/Clip.cpp#L1008)) exists today; all 26 other proposed CVars/commands (`22` core + `4` binary-collision controls) are verified conflict-free. `backendPass_t` ([RenderSystem.h:268-301](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/RenderSystem.h#L268-L301)) has `30` entries and `DrawRefractPass` ([RenderBackend.cpp:12819](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/RenderBackend.cpp#L12819)) has no `MarkBackendPass`.
- **SinkX Coordination:** Per [plans/sinkx/00-PLAN.md:415](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/sinkx/00-PLAN.md#L415), 4-wide tree/SIMD scale primitives belong to **SinkX M5 ("Scale")**.

---

## 3. Tracks 0–5 & Rejected Non-Exact Cuts (§3.8)

- **Track 0 (`WP-U0`):** Phase-0 census & parity harness (`g_clipProfile 0..2`, `g_skinProfile 0..2`, `r_skinProfile 0..2`, `clipCensus`, `skinCensus`, plus `dmap_phaseTimes` / `.cm` load timing). Zero heap alloc when `0`.
- **Track 1 (`WP-F1`, `WP-F2`):** Pose versioning (`poseVersionPtr` + `poseVersion`), `UpdateEntityDef` intra-frame freshness fix, serial callback + fog pre-pass in `R_AddModels`, shared rig joints (`sharesRigWithBase` on `idRenderModelStatic`), `idSmallTempArray` safety, `GLMB_VERSION 109`, single weight sort owner, `BuildSurfaceSkinBounds`.
- **Track 2 (`WP-CQ1`..`WP-CQ6`):** Analytical rotated-margin world bounds culling, flat static clip-sector grid, surface-culled & position-cached `ModelTrace` (with `DrawVert_intrinsics.h` genuine `joints[color[1..3]]` zero-weight fix), direct compiled binary `CMBF` v2 `.cm` / `CMBM` v2 `.bcmodel` serialization (with transparent legacy ASCII `.cm` read fallback), parallel collision snapshot isolation (`cmQueryContext_t`), and SinkX-M5-gated Meshlet BVH.
- **Track 3 (`WP-SK1`, `WP-SK2`):** Whole-buffer bindless joint SRV (`t11`) + volatile CB `b3` (`65536` versions) + `LAYOUT_DRAW_VERT_SKINNED` (`BLENDINDICES0`/`BLENDWEIGHT0`) + `O(1)` `t_GroupToJob` + `TryAllocJoint`, followed by census-gated unified `32 B/vert` compute pre-skinning (`WP-SK2`) with `PipelineKey::preSkinned` and single-pool `SsrRtPass` sharing.
- **Track 4 (`WP-SK3`):** Repair `idSIMD_SSE` across all 4 CPU detection/init sites + UB/OOB fixes + PCH-isolated `Simd_AVX2` (`CPUID_AVX/AVX2/FMA = 0x40000..0x100000`) + global `-ffp-contract=off` + `hasRoot` scan.
- **Track 5 (`§3.8` Explicitly Rejected Lossy / Quality-Degrading Cuts):**
  1. **NO `CPUID_FTZ` / `CPUID_DAZ` MXCSR flushing** (distorts physics/skinning subnormal rounding).
  2. **NO 8-bit `idDrawVert::normal`/`tangent` storage for GPU compute pre-skinning (`WP-SK2`)** (`±7.87e-3` quantization loses angular fidelity -> use `RGBA16_SNORM` `3.05e-5` step + FP32 `pos`).
  3. **NO dropping post-skin `normalize` on 1-bone path** or dropping `NaN` guards on `cross(N, T)` (`WP-SK1.2` / `WP-SK2`).
  4. **NO half-rate animation skipping in raster passes or imprecise trace AABB tightening** (`WP-CQ1` / `WP-CQ3` / `WP-CQ5` maintain exact-match geometric parity).
  5. **NO `RB_JoinTouching` hack for `DM_CONTINUOUS` / `DM_CACHED` skinned models** (`WP-SK2`).

---

## 4. Cross-System Contracts & Shared Interfaces

1. **Pose Contract (`WP-F1` -> `WP-CQ3`, `WP-F2`, `WP-SK1.3`, `WP-SK2`):**
   - Read pose via `R_ReadEntityPoseVersion(&re)`. `0` ALWAYS means "unversioned / must rebuild".
   - `UpdateEntityDef` preserving `def->dynamicModel` MUST still zero `dynamicModelFrameCount` and `callbackFrameCount`, and recompute `modelDepthHack` unconditionally.
   - `InstantiateDynamicModel` unconditionally invalidates `WP-CQ3` `traceSkinCache_t` entries for rebuilt entities.
2. **Vertex Weight Contract (`WP-F2` -> `WP-CQ3`, `WP-SK1.2`, `WP-SK1.3`, `WP-SK2`):**
   - Sorted descending (`w0 >= w1 >= w2 >= w3`), `sum == 255`, `color[k] < numJoints` (zeroed when unused/zero-weight), enforced at import (`Model_gltf.cpp:1302`), protected by `GLMB_VERSION 109`, and self-audited in `LoadBinaryModel`.
   - `DrawVert_intrinsics.h` (`WP-CQ3`) NEVER collapses `color[1..3]` onto `joints[0]`.
3. **Shader & Input Layout Contract (`WP-SK1.2` <-> `WP-SK2`):**
   - `FindShader` strips VS-only macros (`USE_SKIN_VS_OPT`, `USE_PRESKINNED`) on `SHADER_STAGE_FRAGMENT` and whitelists them cleanly on `"refract"` VS.
   - `LAYOUT_DRAW_VERT_SKINNED` uses distinct `BLENDINDICES0` / `BLENDWEIGHT0` semantics; `LAYOUT_DRAW_VERT_PRESKINNED` uses exact `VS_IN` order `[0] POSITION, [1] TEXCOORD0, [2] NORMAL, [3] TANGENT` keyed by `PipelineKey::preSkinned` without cloning `BUILTIN_*` twin tables.
4. **Joint Buffer & SIMD Alignment Contract (`WP-SK1.1` + `WP-SK1.3` + `WP-SK3`):**
   - `r_skinJointBindless` latches per frame in `BeginBackEnd()`; `CACHE_JOINT` aligns to `latched ? Max(16, storageBufferOffsetAlignment) : uniformBufferOffsetAlignment`.
   - `TryAllocJoint` prevents fatal aborts on optional RT off-screen allocations.
   - `com_simdMode` gates SSE/AVX2 consistently across all 4 CPU init sites with `-ffp-contract=off` across all configs.
5. **Compiled Collision Binary Contract (`WP-CQ6` <-> `WP-CQ4` / `WP-CQ5` / `MapGraphDirector` / `dmap` / `rbdmap`):**
   - Immutable `CMBF` v2 / `CMBM` v2 disk records exclude all runtime scratch fields (`checkcount`/`side`/`sideSet`) and host `sizeof` totals (`totalPolyEdges`/`totalBrushPlanes` stored instead; `AllocPolygon`/`AllocBrush` align to `alignof(...)`), so `WP-CQ4` requires zero `.cm` format bump.
   - `cmbfContainerHeader_t::mapFileCRC` sits at fixed little-endian byte offset `12` (`MapGraphDirector` `O(1)` sniff without lexer); trailing section directory reserves `CMBF_SEC_MESHLET_BVH` inside `<map>.cm` for optional `WP-CQ5`.
   - Exact `OQ-B4` polygon ID order and `P2b.7.0` head-to-tail node ref order preserved deterministically across `dmap`, `rbdmap`, and runtime loads.

6. **Revision 3 contracts (Tracks 6 and 7):** the map text of sharelocked copies, the one expansion recipe, the collision file's `CMSH` section, the `sharePlaces` block, the progress lines, and who builds collision are in **section 11.3**. Contract 5 above is amended by `WP-CQ6`'s Section 8: the old binary form stays readable, and only `rbdmap` compiles.

---

## 5. Memory, Descriptor & Verification Budgets

| Budget Item | Baseline (`UnifiedRenderer0.92`) | Unified Target (`WP-U0..SK3`, `WP-SK2` Off / On) |
|---|---|---|
| Per-entity Set-0 skinned descriptor sets | Unbounded per unique joint offset | **`<= 90`** total reusable sets (`30` layouts × `3` frames) |
| `jointOffsetCB` volatile CB ring (`WP-SK1.1`) | `N/A` | `r_skinJointOffsetVersions = 65536` (`4–16 MiB` host-visible, max `32768`/frame) |
| `CACHE_JOINT` padding alignment (`WP-SK1.1`) | `256 B` (`uniformBufferOffsetAlignment`) | `16–64 B` (`Max(16, storageBufferOffsetAlignment)`) when bindless |
| `WP-CQ3` `traceSkinCache_t` LRU budget | Unbounded temp alloc / `InstantiateDynamicModel` | **`8 MiB` (`r_traceSkinCacheMaxMB`)**, mutex + MRU-pinned |
| Compiled `.cm` payload & `.bcm` dup (`WP-CQ6`) | Plain-text ASCII `.cm` + duplicate `generated/<map>.bcm` | **`0 B` duplicate `generated/<map>.bcm`** on compiled `.cm`; **`-50%`** vertex (`12 B`) / **`-33%`** edge (`24 B`) disk records; bulk array reads instead of `idLexer` / per-field `ReadBig` |
| `WP-SK2` compute pre-skin pool (`r_skinCompute 0/1`) | `0 B` (+ `240 B/vert` inside `SsrRtPass` when RT active) | **`0 B` when `r_skinCompute 0`**; **`32 MiB` (`96 B/vert`)** replacing `240 B/vert` RT buffers (**-144 B/vert net when RT active**) |
| `WP-CQ2` verify scratch buffer | N/A | **`256 KB` heap-allocated** ONLY when `g_clipSectorVerify 1` (`0 B` when off) |
| Telemetry overhead (`g_clipProfile 0`, `g_skinProfile 0`, `r_skinProfile 0`) | `0` | **`0` allocs, `<= 0.5%` noise** |

---

## 6. Recommended Execution Order & SinkX Coordination

1. **`WP-U0`** (`WP-CQ0` + `WP-SK0`) -> Capture **Baseline Run 1** (`clipCensus`, `skinCensus`, `dmap_phaseTimes`, `.cm` load ms & disk size, Vulkan/D3D12 validation clean).
2. **`WP-F1`** (`poseVersion`, callback pre-pass, `UpdateEntityDef`, `idSmallTempArray`) -> Verify TSan & Gate F1-A/B/C.
3. **`WP-F2`** (`GLMB_VERSION 109`, single weight sort, `BuildSurfaceSkinBounds`, tangent key) -> Regenerate v109 `.bgltf` & verify bounds.
4. **`WP-CQ1`** -> Gate 4 (`clipTraceTest` + `g_clipCullVerify 1` `0` violations).
5. **`WP-CQ2`** -> Gate CQ2 (`clipSectorTest` + `g_clipSectorVerify 1` `0` diffs).
6. **`WP-CQ3`** -> Gate CQ3 (`r_traceVerify 1` `0` diffs + `DrawVert_intrinsics.h` scalar & SSE parity).
7. **`WP-CQ6`** (`CMBF` v2 direct binary `.cm` / `CMBM` v2 `.bcmodel`; can run in parallel with `WP-SK1`, **MUST precede `WP-CQ4`** to avoid double binary migration) -> Gate CQ6 (`cm_binaryVerify 1`, `rbdmap` parity, fuzz resilience).
8. **`WP-SK1`** (`WP-SK1.1` + `WP-SK1.2` + `WP-SK1.3`) -> Gate SK1 (Vulkan/D3D12 validation, sub-LSB parity, post-SK1 `skinCensus`).
9. **Decision Gate `SK-5` (`WP-SK2`):** Inspect post-`WP-SK1` `skinCensus` (`multipassFactor`, backend skinned draw ms, `SsrRtPass` anim GPU ms). Implement & benchmark `WP-SK2` behind `r_skinCompute 0`; promote default only if net faster than `WP-SK1.1`.
10. **`WP-SK3`** (`SSE` repair + `AVX2/FMA`) -> Gate SK3 (Linux & Win64 ASan/UBSan + `Generic`/`SSE`/`AVX2` parity + `CreateFrame` census).
11. **`WP-CQ4`** -> Gate CQ4 (8-thread TSan + bit-identical `trace_t` determinism).
12. **Decision Gate `CR-8` (`WP-CQ5`):** Strictly **after SinkX M5 ("Scale")** ([plans/sinkx/00-PLAN.md:415](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/sinkx/00-PLAN.md#L415)) AND ONLY if `clipCensus` post-`WP-CQ3` still shows heavy narrowphase leaf time (may embed `CMBF_SEC_MESHLET_BVH` inside `WP-CQ6`'s binary `.cm`).

13. **Tracks 6 and 7 (Revision 3):** their order, and where they cross this one (`WP-CQ6` before `WP-EC2` and `WP-SL4`), is in **section 11.4**.

---

## 7. Global Verification & Rollback Gates

Every optimization tracks a clean runtime or config kill switch without losing build stability:
- **Telemetry off:** `g_clipProfile 0`, `g_skinProfile 0`, `r_skinProfile 0`.
- **Collision track kill switches:** `g_clipCull 0` (`WP-CQ1`), `g_clipSectorGrid 0` (`WP-CQ2`), `r_traceSurfaceCull 0` + `r_traceSkinCache 0` (`WP-CQ3`), `cm_writeBinary 0` (`WP-CQ6` writer revert on next `dmap`), `g_clipParallel 0` (`WP-CQ4`), `r_traceMeshletBvh 0` + `cm_simdBvh 0` (`WP-CQ5`).
- **Skinning track kill switches:** `r_skinJointBindless 0` (`WP-SK1.1`), `r_skinVsOpt 0` (`WP-SK1.2`, `CVAR_INIT`), `r_skinCompute 0` (`WP-SK2`), `com_simdMode 0` (`WP-SK3`), `r_gltfMergeSkinnedSurfaces 0` (`WP-F2`).
- **Zero Tolerance Rules:** No gate passes with `cullViolation > 0`, `r_traceVerify` diffs `> 0`, `cm_binaryVerify` round-trip diffs `> 0` or fuzz OOB/crash, Vulkan/D3D12 validation errors `> 0`, `NaN` HDR pixels, ASan/TSan reports, or `r_useGPUSkinning 0` regression.

---

## 8. Owner Decision Table (`CR-1..CR-9` & `SK-1..SK-5`)

| Decision ID | Scope | Default / Recommendation | Rationale |
|---|---|---|---|
| **`CR-1`** | `WP-U0` Baseline First | **Baseline Run 1 required before any optimization PR** | Prevents unverified bottleneck claims (`g_clipProfile` promoted `0..2`). |
| **`CR-2`** | `WP-CQ1` Exactness Margin | **Rotated infinite-line margin + `1e-3f` `trmCache_t` + `< 131072.0f`** | Confirmed by Neon & Carbon against 45° cube counterexample. |
| **`CR-3`** | `WP-CQ2` Grid vs BSP | **Flat spatial grid + legacy `clipSector_t` fallback** | Eliminates pointer chasing while preserving exact rollback. |
| **`CR-4`** | `WP-CQ3` Surface Trace vs Full Skin | **Per-surface bounds + bounded `traceSkinCache_t` (`8 MiB`)** | Avoids full `InstantiateDynamicModel` normals/tangents/VB churn on traces. |
| **`CR-5`** | `WP-CQ1..CQ3` Verification CVars | **Disjoint `g_clipCullVerify`, `g_clipSectorVerify`, `r_traceVerify` (`0` default)** | Zero runtime cost in normal play; instant A/B CI gates. |
| **`CR-6`** | `WP-CQ4` Parallel Scope | **Serial-prepare snapshot + per-worker `cmQueryContext_t`** | Safe parallel `ModelTrace`/`Clip` without renderer lock hazards. |
| **`CR-7`** | `WP-F1` Animation Cache Ownership | **`poseVersionPtr` + scalar fallback on `renderEntity_t`** | Prevents `xrayEntity` / `skeleton` aliasing and intra-frame trace staleness. |
| **`CR-8`** | `WP-CQ5` Timing | **Defer until SinkX M5 + post-`WP-CQ3` leaf census** | Avoids premature BVH complexity if `WP-CQ1..CQ3` already dominate savings. |
| **`CR-9`** | `WP-CQ6` Binary `.cm` Format | **Write `CMBF` v2 directly to `.cm` (`cm_writeBinary 1`), keep ASCII read fallback & `cmDumpText`** | Eliminates ASCII bloat, duplicate `generated/<map>.bcm`, first-load `idLexer`, and 64-bit alignment/ABI bugs. |
| **`SK-1`** | `WP-F1` Pose Skip Enablement | **Enabled by default + `SsrRtPass` FNV-1a fast path** | Saves `MD5`/`glTF`/`SsrRtPass` idle pose rebuilds (`protoCount` preserved). |
| **`SK-2`** | `WP-F2` `.bgltf` Weight Upgrade | **(a) Bump `GLMB_VERSION 108 -> 109` + header merge flag + (b) load self-audit** | Guarantees sorted weights (`w0 >= w1 >= w2 >= w3`) before `WP-SK1.2` activates. |
| **`SK-3`** | `WP-SK1` Bindless + `VS_OPT` | **On by default (`65536` CB versions, `BLENDINDICES`/`BLENDWEIGHT`)** | Removes per-entity Set-0 descriptor churn across all 30 layouts & cuts ALU. |
| **`SK-4`** | `WP-SK3` `com_simdMode` & FTZ/DAZ | **`com_simdMode` (`0/1/2`) across 4 CPU sites; FTZ/DAZ strictly OFF** | Unlocks Linux & Win64 SSE+AVX2 cleanly without subnormal physics drift. |
| **`SK-5`** | `WP-SK2` `r_skinCompute` Pool Strategy | **`0` default (Census-Gated); unified `32 B` `preSkinPool` + `PipelineKey::preSkinned`** | Eliminates per-draw `setGraphicsState` & twin LUT breakage if activated. |

The owner decisions of Tracks 6 and 7 (Revision 3) are in **section 11.5**.

---

## 9. Explicit `Not Verified` Ledger (Strict Source-Backed Honesty)

1. **No Live Build, Execution, or Benchmark Numbers:** No C++/CMake/HLSL compilation or map benchmark was run on `work/unified-v2/rbdoom`; all ms/throughput deltas depend on live **`WP-U0`** (`clipCensus` + `skinCensus`) measurements on target hardware.
2. **External Build/Shader Infrastructure Outside Scope:** `compileshaders.cmake`, `extern/ShaderMake`, and `nvrhi/src/validation/` sources were not inspected directly.
3. **Runtime Platform Validation Pending:** `win_cpu.cpp:58` tick divisor behavior, Vulkan Validation Layers, D3D12 Debug Layer, ASan/TSan multi-worker runs, and live DXC/SPIR-V/DXIL compilation remain to be verified at their package gates (`Gate 0A..Gate SK3`).
4. **Deferred Blockers Detail:** Full surrounding bodies of `Clip.cpp:653, 1925, 2022` and `CollisionModel_translate.cpp:972-976` were flagged in design/reviews and will be read directly before implementing `WP-CQ4`.
5. **`WP-CQ6` Live Compile/Load Metrics & Parity Pending:** Live `DP_CM_WRITE` ms, first-load / warm-load ms, `.cm` disk footprint reduction vs ASCII, and standalone `rbdmap` execution parity remain unverified until `Gate CQ6-A..C`.

6. **Tracks 6 and 7 (Revision 3):** see **section 11.6**; nothing in them is built or run.

---

## 10. Complete Multi-Agent Design & 6-Review Record

### Stage 1 Independent Cluster Designs (`review/design/`)
- **Cluster A (`WP-U0`, `WP-CQ1`–`WP-CQ5`):** Fable (`claude-fable-5-2` high) -> [clusterA-fable-design.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/review/design/clusterA-fable-design.md) (`61,712` bytes)
- **Cluster B (`WP-F1`, `WP-F2`, `WP-SK3`):** Carbon (`gemini-4-carbon` high) -> [clusterB-carbon-design.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/review/design/clusterB-carbon-design.md) (`99,322` bytes)
- **Cluster C (`WP-SK1`, `WP-SK2`):** Neon (`gemini-4-neon` xhigh) -> [clusterC-neon-design.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/review/design/clusterC-neon-design.md) (`74,546` bytes)
- **Follow-Up Revision (`WP-CQ6`):** Designed directly from verified engine source files ([CollisionModel_files.cpp](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/cm/CollisionModel_files.cpp), [CollisionModel_load.cpp](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/cm/CollisionModel_load.cpp), [dmap.cpp](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/tools/compilers/dmap/dmap.cpp), [MapGraphDirector.cpp](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/d3xp/gamesys/MapGraphDirector.cpp), [Prefetch.cpp](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/framework/Prefetch.cpp), [acoustic_mesh.cpp](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/tools/compilers/dmap/acoustic_mesh.cpp)) by the planning model -> [WP-CQ6.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/packages/WP-CQ6.md). **Transparency note:** `WP-CQ6` has **not** yet undergone rotated Neon/Carbon/Fable Stage 2 adversarial review (an optional rotated review pass can be run prior to implementation if desired).

### Stage 2 Rotated Adversarial Cross-Reviews (`review/r1/`) — Per-Review Dispositions

| Review Output | Scope Reviewed | Key Critical Findings & Final Disposition |
|---|---|---|
| [r1-clusterA-by-neon.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/review/r1/r1-clusterA-by-neon.md) | Neon xhigh -> Cluster A | **Confirmed** 45° rotated-margin math; **Fixed:** `< 131072.0f` finite bound guard, `TraceBounds` out-of-line in `Clip.cpp` (`mdl == NULL`, `temporaryClipModel.traceModelIndex = -1`), `Shutdown` `clipSectors != NULL`, `:1066` & 256 KB buffer, `TraceSurfaceBounds()` virtual + dynamic subclasses + empty `tri->bounds` + `1e-5f * maxAbsCoord`, `traceSkinCache_t` `numVerts <= 0` / scalar `#else` / invalidation, `WP-CQ4` dense `checkIndex` & 12 B side cache & blocker citations, `WP-CQ5` ascending `uint32` sort+dedupe + SinkX M5 gate. |
| [r1-clusterA-by-carbon.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/review/r1/r1-clusterA-by-carbon.md) + [part2](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/review/r1/r1-clusterA-by-carbon-part2.md) | Carbon high -> Cluster A (18 findings) | **Confirmed** 45° cube math; **Fixed:** `UpdateEntityDef` stale `dynamicModelFrameCount` / `callbackFrameCount`, `trmCache_t` `1e-3f`, `g_clipCullVerify` single eval, `clipTraceTest` generators, `clipSectorTest` `persistantThroughSave = false`, `traceSkinCache_t` `owner`/pin/mutex, `r_traceVerify` single resolve, and ALL `WP-U0` telemetry fixes (`uint64` ticks, nesting subtraction, startup warmup + `win_cpu.cpp:58`, disjoint cull buckets, `BP_REFRACT`, MSAA/1x depth split, `instMd5`/`instGltf`, `shadowCounter` order, `bindSkinnedCreated` Set `0`, `uniqueSkinnedIndexes`, `SsrRtPass` anim/static timers, pre-`WP-F1` FNV-1a). |
| [r1-clusterB-by-neon.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/review/r1/r1-clusterB-by-neon.md) | Neon xhigh -> Cluster B | **Fixed:** `poseVersionPtr` + `poseVersion` scalar fallback (`xrayEntity`/`skeleton`), `Corpse` `UpdateVisuals()` before `callback = NULL`, serial `R_EnsureEntityDefCallback` + `R_VolumetricFogCasterChanged` before `frontEndJobList->Submit()`, `sharesRigWithBase` on `idRenderModelStatic` only, `R_FreeEntityDefDerivedData` unconditional clear, `idSmallTempArray` hardening, single weight sort + `primAllTangents` + `~idRenderModelGLTF` + `numMeshJoints == 0`, `cpuid_t` `0x40000..0x100000` (no FTZ/DAZ), dead `idSIMD_SSE` Win64/Linux/macOS + `:291` UB + `:864` 48 B OOB + multi-singleton init, isolated `Simd_AVX2` + Debug `-ffp-contract=off`, `hasRoot` scan, moved `DrawVert_intrinsics.h` ownership exclusively to `WP-CQ3`. |
| [r1-clusterB-by-fable.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/review/r1/r1-clusterB-by-fable.md) | Fable high -> Cluster B | **Fixed:** `UpdateEntityDef` `modelDepthHack` outside callback guard, `ANIMATOR_SCHEMA` / `Restore()` lifecycle + `Event_SpawnBind` sync, `GLMB_VERSION 109` serialization (`SK-2`), `com_simdMode` gating across all 4 CPU sites (`SK-4`), and `backlerp >= 1.0f` single-frame blend tracking. |
| [r1-clusterC-by-fable.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/review/r1/r1-clusterC-by-fable.md) | Fable high -> Cluster C | **Fixed:** `normalize` kept on 1-bone & multi-bone paths, honest TBN orthogonalization note (non-sub-LSB), `/ 255.0` in `texture_color.vs.hlsl`, `19` `.vs.hlsl` file count & `NORMAL_CUBE_SKINNED` Set 5 / `OCTAHEDRON_CUBE_SKINNED` Set 14, dead `skinning.inc.hlsl` left untouched, `ShaderUsesJoints()` CB guard, `SK-5` census gate, and `DrawVert_intrinsics.h` kept in `WP-CQ3`. |
| [r1-clusterC-by-carbon.md](file:///run/media/scythe/Extreme%20SSD/claudespace/plans/skinning-anim-collision-2026-12-14/review/r1/r1-clusterC-by-carbon.md) | Carbon high -> Cluster C (16 findings) | **Confirmed** `DEBUG_SKINNED` 61 DW budget & `2.5 MiB` `CACHE_JOINT`; **Fixed:** `LAYOUT_DRAW_VERT_SKINNED` `BLENDINDICES`/`BLENDWEIGHT` (D3D12 `COLOR0` fix), `GLMB_VERSION 109` vs `v108` unsorted weights, `FindShader` PS-macro strip + `"refract"` whitelist + `CVAR_INIT` clarity, `CACHE_JOINT` `Max(16, storageBufferOffsetAlignment)` + per-frame latching + `idUniformBuffer::Update` assert adjustment, `r_skinJointOffsetVersions` raised `16384 -> 65536`, guarded `cross(N, T)` (`len2 > 1e-20`, zero `NaN`), `TryAllocJoint` + `GetJointBuffer`, `t_GroupToJob` `65535` 2D dispatch guard, `protoCount` `tr.frameCount` reconciliation, Set-0 block count `16` (`22 + 8 = 30`), and **`WP-SK2` unified `32 B/vert` single `preSkinPool` + `PipelineKey::preSkinned` + removal of `RB_JoinTouching` claim** (resolving findings #5, #6, #7, #13, #14, #15 cleanly). |

---

## 11. Revision 3 (2026-12-14): Sharelocked Prefabs (Track 6) and the Editor-Owned Compile (Track 7)

Eleven packages added on the owner's order of 2026-12-14. Their designs were drafted and reviewed on the Windows PC
against the trees there: engine `rbdoom-j91m` (branch `join-91m`, `5d1c353f`) and editor `TrenchBroom-lf` (sinkbroom,
branch `2C.r`, `8582ce6b1`). **Every line number in the eleven packages is from those two trees**, not from this
plan's target `UnifiedRenderer0.92` at `daa03cbc`, which is not on that PC. The copy of `UnifiedRenderer0.92` there
(`6e60ebd5`) shares its base `362a2a64` with `join-91m` (36 commits on one side, 3 on the other) and holds the code
these packages build on (`dmapOnly` classes, `net_mapOrdinals`, the router bake, the acoustic stages, the tagged
`.bproc`); `CM_FoldedTerrainMap` is in `join-91m` only. Re-verify line numbers when a package is built.

The owner's words, their four answers, the standing rules, the facts checked and the interface between the packages
are in [review/design2/RULINGS.md](review/design2/RULINGS.md). The packages cite it by line.

### 11.1 The order in short

- A prefab made only of brushes can be **sharelocked**: the map stores its brushes once and one record (position and
  rotation) for each placed copy. No game entity, entity slot, save state or network state per copy.
- The bake (sealing, areas, visportals, collision, navigation) treats every copy **as though its brushes were unique**.
- A lock icon in the top right corner of each prefab's preview sets it; "Properties" on a prefab (in the prefab window
  or on a placed copy in a view) shows the prefab's own keys. A prefab that holds an entity cannot be sharelocked,
  and the editor says why.
- A placed copy can only be moved and rotated. Ungroup turns it into ordinary brushes.
- Prefabs of monsters can carry the keys `cohort` and `cohort type`, on the prefab only, for later closet spawning.
- The compile belongs to the editor: one dialog with a dropdown for each bake, a progress bar, the leak shown. The
  engine stops building collision; `dmap` in the console stays for debugging what is not collision. Light grid and
  environment probe bakes still run in the engine, and can be started from the editor through a start-up shortcut.

### 11.2 The design in one page

**In the editor** (`WP-PK1`, `WP-SL1`). Three prefab keys in the prefab file's worldspawn beside the existing
`_tb_prefab_*` keys. A placed copy stays a group node (no new node kind) with a flag of its own; the lock is enforced
at the few functions every edit goes through. The map text holds one `func_sharechunk` entity for each distinct
prefab version (brushes in the prefab's coordinates) and one `info_shareplace` entity with no brushes for each copy
(`chunk`, `origin`, `rotation`). Both are compiler-only classes.

**In the engine's map reader** (`WP-SL2`). Both classes leave the entity list at parse, because even an entity that
never spawns reserves a multiplayer slot while it is in that list. One function expands a copy's brushes to world
space, in double precision and a fixed order, for the compilers only. The geometry CRC covers every record.

**In the compile** (`WP-SL3`, `WP-SL6`). Copies' brushes take part in the BSP, the leak test, the areas, the portals,
navigation, the acoustic mesh: results equal an all-unique compile. Their drawn faces are not put into the areas;
each chunk is compiled once as a model. A copy that lies in two areas is compiled as unique faces, and so is every
copy of a prefab that holds a visportal of its own (first build). Navigation, router, acoustic, light grid and probe
files do **not** shrink.

**Collision** (`WP-SL4`). The compiler builds the all-unique collision model exactly as today, then stores it as the
chunk plus per-copy corrections, decodes that again and compares it bit for bit before writing. The game decodes the
same bytes with the same function and holds the all-unique model: one model, one tree, today's trace code, nothing
per copy at trace time. That is how the fixed points (same speed, solid insides, no catching at seams) are kept: by
equality with today's build, checked at every compile.

**Drawing** (`WP-SL5`). Recommended first build: copies are stamped into their area's surfaces at load, merged by
material and by the compile's 512 cell as an all-unique compile merges them, so a frame costs what unique brushes
cost and no render definition is spent. The alternative (one shared model, a world-owned
definition a copy) saves video memory and pays per copy per frame; `WP-SL0` measures which is right.

**The compile pipeline** (`WP-EC1`, `WP-EC2`, `WP-EC3`). The editor starts `rbdmap` as a separate program from a
structured dialog, reads progress lines, shows the leak file by itself. The engine's collision build is compiled
out of the game program (it stays in `rbdmap`, the same source); a map with a missing or stale collision file refuses
to load with a note that says where to compile. Engine-only bakes run through a job file given at start-up.

**What it saves, and what it does not** (the measured town: one 27-brush building, 400 copies):

| | As unique copies today | Sharelocked (this design) |
|---|---|---|
| `.map` | 6.64 MB | about 62 KB (measured with a stand-in that also wrote one small entity for each copy) |
| `.proc` | 19.6 MB | about 0.3 MB (stand-in 243 KB plus about 170 B a record, estimate) |
| `.cm` | 13.4 MB (text) | first step: not shared (the all-unique model in `WP-CQ6`'s binary form, size not measured); then about 2 to 2.5 MB with the drafted encoding, or about 1 MB if the tree is rebuilt at load (estimates) |
| compile | 173 s, 168 s of it in the optimiser | not known until `WP-SL0` S0-2 measures the world side |
| collision memory in the game | 15.1 MB | the same (it is the same model) |
| video memory | as built | the same under drawing candidate B; less under A |
| navigation, router, acoustics, light grid | as built | the same |
| entity slots | none (copies are world brushes) | none |

Copies of a prefab cost no entity slot today either: the editor writes them as world brushes. Sharelocking keeps that
and removes the repeated bytes from the map and the drawn geometry file, and, with the collision package's second
step, most of them from the collision file; it also removes the compile time spent on the copies' faces. On an outdoor map where navigation and router files are most of the baked bytes
(about 97 % on the 8k terrain map measured on 2026-12-09) the total shrinks little.

### 11.3 Contracts

1. **Map text** (`WP-SL1` writes, `WP-SL2` reads): classes `func_sharechunk` (no `origin` key; brushes only, Valve
   220 sides; `name` = `sharechunk_<prefab hash>`) and `info_shareplace` (`chunk`; `origin`, three numbers; `rotation`,
   nine numbers, the three rows the engine's matrix holds). Every number is written in the shortest form that reads
   back as the same double, and **both sides hold origin and rotation in double**. Rigid only; one test and tolerance
   (`WP-SL2`'s) for editor and engine.
2. **One expansion recipe** (`WP-SL2` 2.3, as corrected in its 2.9): `q_i = ((R_0i p_0 + R_1i p_1) + R_2i p_2) + t_i`
   in double. Every compiler pass that needs a copy's brushes gets them from this function and from nowhere else, and
   the editor builds its drawn copy by the same rule. It needs builds that do not contract `a * b + c`; `WP-SK3` makes
   `-ffp-contract=off` global.
3. **Identity of a copy's brush**: (file entity number of the record, brush number in the chunk), in compiler
   messages and in the navigation overlay's cut sources. `WP-SL1` owns the editor's side: its export numbering
   (`AasExportNumbering`) changes with its writer, and a copy's brushes stay in chunk order.
4. **Collision file** (`WP-SL4` on `WP-CQ6`): a section `CMSH` (proposed) in `WP-CQ6`'s section directory, holding
   the chunks' brush sides itself (the collision file stays readable without the map), the records, the per-copy
   data, and a digest of the all-unique model that the game checks after decoding. With `cm_writeBinary 0` the
   compiler writes the whole all-unique model as text: correct, not shared. `WP-CQ4` changes run-time structures only.
5. **Drawn geometry file** (`WP-SL3` writes, `WP-SL5` reads): a `sharePlaces` block written **after `nodes`** in the
   `.proc` (the collision build stops on an unknown block before `nodes`), a tagged chunk in `.bproc` v6; chunk models
   are ordinary model blocks; the block also carries, for each area, the bounds an all-unique compile would give it.
6. **Progress and results** (`WP-EC1` defines; `rbdmap` and the engine's bake route print): `@@PROGRESS` lines, opt-in,
   exit codes 0, 1, 2, 3 (a leak is exit code 0 with a `result=leak` line); one stop protocol for both programs (a
   cancel file, then the whole process group is ended). Compiler passes report through the existing pacifier calls.
7. **Who builds collision** (`WP-EC2`): `rbdmap` only. **`WP-CQ6` is amended for this in its own Section 8:** it keeps
   reading the old binary form (version 100) that the stock maps' archives hold, its Gate CQ6-A compiles with `rbdmap`
   only, and it lands before `WP-EC2` and `WP-SL4`. `WP-U0`'s `.cm` load timing is unchanged.
8. **Reference build for every gate**: the same map compiled with `dmap_shareExpand 2` (every copy unique, the same
   recipe), compared bit for bit; and, independently, the expanded map text compiled by today's unchanged `rbdmap`,
   compared by verdicts and to a stated tolerance (the text parser's float rounding differs from the recipe's by up
   to one float step, `WP-SL2` 2.9 item 8).

### 11.4 Order of work

The review's verdict on risk: the change most likely to break the pipeline on the day it lands is `WP-EC2`. Everything
that relies on the silent rebuild at load refuses at once (the stock maps if `WP-CQ6` lands without the old read
path, the live kits, the join's bake script, `testmap`, Launch Engine after an edit). The order below is built around
that.

1. `WP-SL0` now: steps S0-1 to S0-4 need no engine change; S0-5 waits for the owner's maps; S0-6 and S0-8 run on the
   join's game; S0-7's walk needs a small movement driver first.
2. `WP-EC1`: the editor's Compile dialog on today's `rbdmap`, with progress lines, the cancel file and staged writes.
3. The kit migration to `rbdmap` (a fresh list of scripts), and Gate EC2-F on today's engine: every map on its list is
   given a valid collision file.
4. `WP-CQ6` (order 7 of this plan), **with its Section 8 amendments**: it keeps reading the old binary form.
5. `WP-EC2`, then `WP-EC3` (engine bakes from the editor; it relies on `WP-EC2`'s refusal note).
6. `WP-PK1` at any time: editor only, independent of the engine packages.
7. `WP-SL2` with `WP-SL1` (reader and writer together), **after `WP-EC2`**: before it, a map with copies whose
   collision file is missing would be rebuilt by the game without the copies and kept. Then `WP-SL3` with `WP-SL6`,
   then `WP-SL4` (first step: collision not shared; second step: the encoding), then `WP-SL5`.
8. Later and only on a measurement: batched drawing (`WP-SL5` 2.6); the three editor views of `WP-SL1` 2.10.

Track 7 does not depend on Track 6. Track 6 depends on Track 7's `WP-EC2` and on `WP-CQ6`.

### 11.5 Owner decisions (collected from the eleven packages; each package gives the options in full)

Nothing below is settled. The right column is the recommendation after review; where a reviewer changed it, the
package says so. The first group is what the mapper sees or does, which the owner rules before anything is built.

**What the mapper sees or does**

| ID | The choice | Recommended |
|---|---|---|
| `PK1-1` | A prefab's keys are changed while it is open in a prefab editor window | refuse, and bring that window forward (as update and delete do today) |
| `PK1-2` | The lock icon on a prefab that cannot be sharelocked | shown dimmed; a click gives the explanation |
| `PK1-3` | Copies already placed when the lock is toggled | offer the existing Refresh at once |
| `PK1-4` | "Properties" in the view's right-click menu on a placed prefab | a dropdown: "Prefab Properties", "Entity Properties" |
| `PK1-5` | An entity is added later to a sharelocked prefab | "Update from Selection" refuses; a prefab editor save warns and the lock counts as off |
| `PK1-6` | Which keys Properties shows | sharelock, cohort, cohort type, tags, description editable; the rest read-only |
| `PK1-7` = `SL2-3` | Patches and nested groups in a sharelocked prefab | refused for now, with its own message |
| `PK1-8` | What a cohort prefab must hold | at least one entity; a warning if a class does not begin with `monster_` |
| `PK1-9` | The prefab window's kind list | gains "Sharelocked" and "Cohorts"; the filter box gains `cohort:` |
| `PK1-10` | A confirmation on the lock click | asked when the file is in the mod's prefab folder or has copies in the open map |
| `SL1-1` | Shift-click on a face of a copy | may be selected to read its material; never changed |
| `SL1-2` | How a refused edit is reported | a status bar line for five seconds and a log line; never a dialog |
| `SL1-4` | A hand-edited record that is not rigid | loaded as an ordinary group, with an error line |
| `SL1-5` | How a sharelocked copy is told from a group | "(sharelocked)" after the group's name in the views; a count in the status bar |
| `SL1-6` | Views of buried faces, of copies across a visportal, of decals over copies | a later package; the compile's report lists the copies meanwhile |
| `SL1-7` | A command over many faces that meets a copy (Replace Materials) | applies to the rest and says how many faces were left |
| `SL1-8` | A copy inside an ordinary group | allowed, with the rigid rule |
| `EC1-1` | The Compile dialog | one dialog: bake rows by default, today's task list as an "Advanced Tasks" tab |
| `EC1-2` | Where the progress bar is | in the dialog and in the main window's status bar |
| `EC1-3` | Expert switches of each bake | in a collapsed "Advanced" part of its row |
| `EC1-4` | How long Stop waits before it ends the programs by force | 5 seconds |
| `EC2-1` | Does the engine console keep `runAAS` | yes: it does not touch collision |
| `EC2-2` | Console `dmap` asked for collision | prints the note, leaves the collision file alone, does the rest |
| `EC2-3` | `testmap` | stays; says to compile in the editor when the collision file is stale |
| `EC2-4` | Launch Engine when the collision file is stale or missing | the editor checks first and offers to compile |
| `EC2-5` | "All maps in a folder" | a script first; in the dialog if the owner wants it |
| `EC3-1` | The engine's window during a bake started from the editor | a small window that does not take focus |
| `EC3-2` | The bake route in a retail build | compiled out |
| `SL3-1` | A copy that lies in two areas, and every copy of a prefab with a visportal of its own | compiled as unique faces in the first build (map text and collision still shared); sub-models for each side of a prefab's own portals as a later step |
| `SL3-2` | Faces of a copy buried in the world or in another copy | accepted (they are drawn); a view later (`SL1-6`) |
| `SL6-1` | What the AAS overlay shows for a copy's brush | the brush at the copy's place, named by copy and brush |

**What the design costs or leaves out**

| ID | The choice | Recommended |
|---|---|---|
| `SL4-1` = `SL5-2` | Sharelocking saves files and compile time, and no memory in the running game | accept for the first build |
| `SL4-2` | How the collision file stores copies: (a) not shared, (b) the drafted encoding, (c) the replay encoding | (a) first, then (b) or (c) by measured sizes |
| `SL4-3` | Does decoding a verified collision file count as compiling in the engine | no: allowed, with (b) before (c) |
| `SL5-1` | Drawing: (A) a shared model and a definition a copy, or (B) copies stamped into their areas | (B), decided after `WP-SL0`'s frame and memory numbers; (B) takes the static vertex memory of unique brushes (section 11.7), (A) spends render definitions |
| `SL0-1` | Which real maps make the census | the owner names two or three maps built with prefabs |
| `SL0-2` | Game measurements under Vulkan as well | DirectX 12 first, Vulkan once |
| `SL2-1` | A broken record in a compile | an error that stops the compile |
| `SL2-2` | A `share_version` key so an older engine refuses the map | yes |
| `SL3-3` | The reference compile (every copy unique) in the dialog | no: command line only |

Chosen by the director as engineering, and stated so it can be overruled: the chunk's name is `sharechunk_<hash>`;
the editor starts the compiler as a separate program; "commented out" is done as compiled out of the game program,
because the game and `rbdmap` share the source files.

### 11.6 Not verified (Revision 3)

1. Nothing in Tracks 6 and 7 is built or run. Every size and time is an estimate except the town compile figures of
   2026-12-14 (`plans/single-map/2C/instancing/town/`).
2. Line numbers are `join-91m`'s and `2C.r`'s (see the head of this section).
3. How much of a real map is repeated prefabs: no map with placed prefabs was found on the Windows PC. `WP-SL0`
   S0-5 waits for the owner's maps. If few prefabs repeat, the gain is small.
4. How much of the 168 s optimiser time goes away when the copies' faces leave the areas (`WP-SL0` S0-2).
5. Whether `join-91m` accepts the stock maps' collision from the archives today (Gate EC2-F), and the CRC of 55
   loose maps under `base/maps`.
6. Which kit scripts start the engine's compile: a fresh list is owed (the first count of 34 was not confirmed).
7. Whether a game whose window is not in front still produces the view the light grid and probe bakes need.
8. Whether the editor's and the game's builds keep the expansion recipe and the collision decode bit-exact across
   compilers and processors: Gates SL2-B, SL1-D and SL4-F prove it or fail.
10. Which of a chunk's own areas the stock compile would keep for a chunk with a closed hollow (`WP-SL3` 2.7 item 2,
    Gate SL3-E), and the movement driver `WP-SL0` S0-7 needs before today's seam behaviour can be measured in the game.
11. Carbon's counts at full scale (section 11.7) are its estimates from struct sizes and cvar defaults; the names and
    lines were checked, the copy counts at which each is reached were not.
9. The per-copy bytes of the collision encodings (Gate SL4-E) and the load time of a decode.

### 11.7 Counts with a fixed size, at the owner's full scale

From the Carbon review's table (10,000 and 100,000 copies of a 30-brush chunk; its estimates). None is a limit this
design adds: an all-unique map of the same size meets each of them today. They are listed because the owner's rule is
that a cap in the source is quoted with what happens at it.

| What | Where | Reached at about | What happens |
|---|---|---|---|
| collision statistics `usedMemory` (a signed 32-bit count) | `neo/cm/CollisionModel_local.h:237` | 56,800 copies of the town building | the statistic overflows; proposed: 64-bit |
| windings of one chop, `MAX_WINDING_LIST` 128 | `CollisionModel_local.h:67` | 400 copies on one floor (seen in the town log 4,728 times) | a warning; the floor keeps polygon area under the copies, inside solid |
| static vertex memory, `r_staticVertexMB` default 1,024, most 4,095 MiB | `neo/renderer/VertexCache.cpp:49`, `VertexCache.h:90` | 33,500 copies by default, 134,000 at most (drawing B or unique) | the level's static data does not fit; the cvar is raised, within the 8 GB video budget |
| render definitions, 65,536 | `neo/renderer/RenderWorld_local.h:43` | 65,536 less the game's own (drawing A only) | the load stops with an error |
| sorted draw surfaces a frame, `MAX_SORTED_DRAW_SURFS` | `neo/renderer/RenderCommon.h:138` | some hundred thousand surfaces in view | draws are dropped |
| frame memory, 128 MiB | `neo/renderer/tr_frontend_main.cpp:54` | the same | an error |
| area chunks, 65,536 | `neo/renderer/RenderWorld_load.cpp:226` | 65,536 areas (a visportal in every copy) | an error |
| portals for the PVS, `g_pvsMaxPortals` default 40,960 | `neo/d3xp/Pvs.cpp:45` | 40,960 portals | no PVS is built for the map |
| reachabilities of one navigation area, `MAX_REACH_PER_AREA` | `neo/aas/AASFile.h:94` | one floor area that thousands of copies stand on | the navigation build is refused |

### 11.8 Design and review record (Revision 3)

Folder: `review/design2/` (briefs, source indexes, drafts) and `review/r2/` (review briefs and reports).

**Drafts** (2026-12-14, Windows PC):

| Cluster | Packages | Drafter | Checked by the director |
|---|---|---|---|
| D, editor | `WP-PK1`, `WP-SL1` | Neon (`gemini-4-neon-xhigh`), no search tool, from `index-editor.txt` | 29 citations, 28 exact, one wrong folder |
| E, compile | `WP-EC1`, `WP-EC2`, `WP-EC3` | Neon (`gemini-4-neon-xhigh`), no search tool, from `index-compile.txt` | 32 citations, all exact |
| F, engine | `WP-SL0`, `WP-SL2` to `WP-SL6` | Opus, with search | 52 citations, all exact |

**Reviews** (one Carbon, two Opus; every MAJOR finding below was checked against the source by the director before
it was folded in, and each package marks where):

| Report | Scope | MAJOR findings and what was done |
|---|---|---|
| `r2/opusB/report-part1.md` (29 findings) | `WP-PK1`, `WP-SL1` | B-1 converting an existing placement moved every copy; B-2 the Refresh shift was applied in the wrong frame to rotated copies; B-8 a linked outer group could mirror or scale a locked copy; B-10 a prefab holding a copy lost it on reload; B-28 no gate tested any of these. All corrected in `WP-SL1` 2.6 and 2.11, Gates SL1-D and SL1-E. |
| `r2/opusB/report-part2.md` (15 findings) | `WP-SL4` against the fixed points; the set's coherence | B-30 the collision comparison ran only on the compile machine: a digest checked at load was added (`WP-SL4` 2.11, Gate SL4-F); B-36 the navigation overlay's numbering would break on every map with copies: claimed by `WP-SL1` 2.11 item 12. Also: the collision file's forms restated as an owner decision. |
| `r2/opusA/report-part1.md` (22 findings) | `WP-EC1`, `WP-EC2`, `WP-EC3` | A-4 the bake route's settings were set where the player's config overwrote them; A-5 with `WP-CQ6` then `WP-EC2` every stock map would refuse to load; A-6 kits and the join's bake rely on the engine writing collision; A-9 a stop left the router bake running; A-10 staging covered three outputs of about ten. All corrected in the three packages; `WP-CQ6` amended (its Section 8). |
| `r2/opusA/report-part2.md` (9 findings) | the folds of part 1; `WP-SL2`, `WP-SL0`, `WP-SL6` | A-24 the director's first fix for A-5 had not reached `WP-CQ6`, and a collision-only compile is unsafe: written into `WP-CQ6`, the collision-only run dropped; A-25 the in-engine sound editor's map save would break; A-26 before `WP-EC2` the game would rebuild collision without copies and keep it; A-29 a measurement step needs a movement driver that does not exist. Corrected in `WP-SL2` 2.9, `WP-SL0` 2.4, and the order of work. |
| `r2/carbon/report.md` (23 findings) | `WP-SL2` to `WP-SL6` | C-1 the rotation formula was the inverse; C-2 "bit-equal to a parsed brush" cannot hold for float plane points; C-3 a chunk with a closed hollow could lose its outside faces; C-4 a prefab with its own visportal shares no drawn geometry; C-5 the new `.proc` block stood where it stops the collision build; C-7 the drafted collision encoding lacked slot maps; C-8 stamped copies would not occlude and would not join draws; C-9 the rotation was narrowed to float; C-10 the layer patch writer would have written every record; C-11 the collision file was not self-contained; C-14 the area census counted undrawn faces; C-22 the light grid's bounds would shift. All corrected in `WP-SL2` 2.9, `WP-SL3` 2.7, `WP-SL4` 2.11, `WP-SL5` 2.7, `WP-SL6` 2.7. One of Carbon's line citations was wrong and is corrected where it is used. |

Not reviewed a second time: the corrections themselves, except reviewer A's check of how its own first findings were
folded (it found two folds incomplete, since completed). A second round over the corrected packages is owed before
any of them is built.
