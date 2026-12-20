# `WP-SK2` — Unified GPU Compute Pre-Skinning (Census-Gated)

**Track:** 3 / Compute Offload (Phase B — **Default `0` Until `WP-U0` (`SK-5`) Proves ROI Over `WP-SK1.1`**)  
**Priority / Order:** **8th (After `WP-F1`, `WP-F2`, `WP-SK1` pass gates AND `WP-U0` confirms `SK-5` ROI)**  
**Primary Owners:** `neo/renderer/NVRHI/BufferObject_NVRHI.cpp`, `neo/renderer/NVRHI/RenderBackend_NVRHI.cpp`, `neo/renderer/RenderBackend.cpp`, `neo/renderer/PipelineCache.h`, `neo/renderer/PipelineCache.cpp`, `neo/renderer/RenderProgs.h`, `neo/renderer/RenderProgs.cpp`, `neo/renderer/Passes/SsrRtPass.cpp`, `neo/shaders/`

---

## 1. Objective & Census Activation Gate (`SK-5`)

When high-poly skeletal characters are rasterized across many GPU passes (`Depth` MSAA + 1x, `ShadowAtlas` multi-light/cascades, `GBuffer`, `Forward`, `Interactions`, `Ambient`, `DecalNormals`, `DrawMotionVectorMask`, mirror subviews) AND/OR animated inside `SsrRtPass`, compute pre-skinning skins each **changed** pose (`WP-F1` `poseVersion` dirty check + multi-view dedup) **once** into a persistent VRAM pool instead of re-skinning on every pass.
- **Strict Census Gate (`SK-5`):** **`r_skinCompute` (`CVAR_RENDERER | CVAR_BOOL`) defaults to `0`** (zero VRAM, zero dispatches when `0`!). Turn on ONLY after `WP-U0` (`skinCensus` post-`WP-SK1`) confirms `WP-SK1` vertex-shader + `SsrRtPass` skinning cost materially exceeds unified compute pre-skinning + BLAS update cost.
- Also requires `r_useGPUSkinning.GetBool()`.

---

## 2. Architecture: Lossless Unified 32 B/vert Pool (Resolves Stage 2 Findings #5, #6, #7, #13, #14, #15)

### 2.1 Why Unified `32 B/vert` + `PipelineKey::preSkinned` Over Split `12 B + 16 B`
Stage 2 adversarial review (Carbon #6, #7, #13, #14) proved that splitting pre-skinned output into `12 B` Stream A + `16 B` Stream B + `32 B` `staticData.vertexBuffer` forces per-draw `state.vertexBuffers[0..2].offset` changes (because `lcm(12, 16, 32) = 96` prevents using `args.startVertexLocation`), calling **`commandList->setGraphicsState(state)` on EVERY surface draw** and breaking `ssr_rt_miss` single-SRV lookup!

Therefore `WP-SK2` uses a **Single Lossless `32 B/vert` Pre-Skinned Vertex Format** in **ONE `preSkinPool` Buffer**:
| Offset | Type / NVRHI Format | Field | Precision Guarantee vs VS FP32 Skinning |
|---|---|---|---|
| `0..11` (12 B) | `RGB32_FLOAT` | `float3 pos` | **Bit-for-bit FP32** (`precise` position multiply matching VS!) |
| `12..15` (4 B) | `RG16_FLOAT` | `half2 st` | **Exact copy** of static `idDrawVert::st` (zero UV drift!) |
| `16..23` (8 B) | `RGBA16_SNORM` | `int16x4 normal` | **15-bit signed precision (`3.05 × 10⁻⁵`)** — `128×` finer than 8-bit `idDrawVert::normal[4]`, exact `0.0` axis values |
| `24..31` (8 B) | `RGBA16_SNORM` | `int16x4 tangent` | **15-bit signed precision (`3.05 × 10⁻⁵`)** `.xyz` + `.w = ±32767` bitangent sign |

**Net System Wins:**
1. **Zero per-draw `setGraphicsState` churn (Carbon #13):** Bind `state.vertexBuffers = { { preSkinPool, 0, 0 } }` once and pass **`args.startVertexLocation = poolVertBase`** — keeping `WP-SK1.1`'s fast draw submission loop completely intact!
2. **Exact `VS_IN` order & `PipelineKey::preSkinned` (Carbon #6 & #14):**
   - `LAYOUT_DRAW_VERT_PRESKINNED` matches `VS_IN[0..3]` strictly in slot order: `[0] POSITION RGB32_FLOAT @0`, `[1] TEXCOORD0 RG16_FLOAT @12`, `[2] NORMAL RGBA16_SNORM @16`, `[3] TANGENT RGBA16_SNORM @24` (stride `32`).
   - Add **`uint8 preSkinned`** (`0..1` bit) to `PipelineKey` ([PipelineCache.h:31-62](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/PipelineCache.h#L31-L62)) instead of cloning ~250+ `BUILTIN_*` rows across 8 twin lookup tables ([RenderProgs.h:1665-1846](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/RenderProgs.h#L1665-L1846))!
   - Compile clean `#if USE_PRESKINNED` VS permutation (only strips `USE_PRESKINNED` on PS in `FindShader` + handles `refract` whitelist identically to `WP-SK1.2`): skips `normal * 2.0 - 1.0`, reconstructs guarded `cross(N, T) * tangent.w`, drops `COLOR0`/`COLOR1` from `VS_IN` and sets `result.color = float4(1, 1, 1, 1)` directly (zero unbound Vulkan/D3D12 PSO attributes!).
3. **VRAM Net Savings with `SsrRtPass`:**
   - Across `NUM_FRAME_DATA = 3` per-entity sub-spans: `32 × 3 = 96 B/vert` (`r_skinComputePoolMB` default `32` MiB covers ~`349k` active skinned verts).
   - Eliminates `m_AnimVertBuf` (`64 × 3 = 192 B/vert`) + `m_SkinSrcBuf` (`48 B/vert`) = `240 B/vert` -> **net `-144 B/vert` (-60% VRAM savings!)**.

*(Alternative retained for reference: Split `12 B` + `16 B` streams minimize position-only cache lines if compute throughput beats `setGraphicsState` overhead in `WP-U0`, but unified `32 B` is the clean primary baseline.)*

### 2.2 Static VB Raw SRV Access (Carbon C #5 Verified!)
- In `idVertexBuffer::AllocBufferObject` ([BufferObject_NVRHI.cpp:206-229](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/NVRHI/BufferObject_NVRHI.cpp#L206-L229)), set **`bufferDesc.canHaveRawViews = true`** on `BU_STATIC` allocations (leaving `structStride = 0` so arbitrary-stride `idVertexBuffer` allocations aren't restricted!).
- Bind `vertexCache.staticData.vertexBuffer` as `RawBuffer_SRV` (`ByteAddressBuffer`) inside `skin_preskin.cs.hlsl`, keeping state `ResourceStates::VertexBuffer | ResourceStates::ShaderResource`.

### 2.3 Pre-View Dispatch, Guarded Compute Kernel & Single Batch Barrier
- Execute inside `R_RunPreViewGpuSim( commandList, _viewDef )` ([RenderBackend.cpp:12219](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/RenderBackend.cpp#L12219)), gathering dirty actors (`poseVersion == 0` OR `poseVersion != lastSkinnedPoseVersion[ringSlot]`) across raster views + `_viewDef->ssrRtView->animInstances`.
- Reuse `WP-SK1.3` `t_GroupToJob` dispatch with `jobIdx < 65536`, `groups <= 65536`, and 2D `( 64, (totalGroups + 63) / 64, 1 )` / chunked batches `<= 65535` (Carbon C #11).
- Inside `skin_preskin.cs.hlsl`:
  - Mark `outPos` arithmetic `precise`.
  - Apply guarded `nLen2 > 1e-20`, `tLen2 > 1e-20` checks matching [ssr_rt_skin.cs.hlsl:145-151](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/shaders/builtin/rt/ssr_rt_skin.cs.hlsl#L145-L151) (no `NaN` propagation on degenerate tangents / 2-bone folds!).
- **Single Explicit Barrier Bracket per Frame:**
  1. Pre-CS: `setBufferState( preSkinPool, ResourceStates::UnorderedAccess )` -> `commitBarriers()`.
  2. Dispatch dirty actors into each entity's chosen `writeSlot`.
  3. Post-CS: `setBufferState( preSkinPool, ResourceStates::VertexBuffer | ResourceStates::ShaderResource | ResourceStates::AccelStructBuildInput )` (D3D12 maps storage read/BLAS build cleanly via `NON_PIXEL_SHADER_RESOURCE | VERTEX_AND_CONSTANT_BUFFER`) -> `commitBarriers()`. Zero per-draw state transitions afterwards!

### 2.4 Unified `SsrRtPass` Handoff & Half-Rate BLAS Ring Pinning (Carbon C #7 Verified!)
- Use **ONE unified `preSkinPool` buffer** with `NUM_FRAME_DATA = 3` per-entity sub-spans `vertBase[0..2]` (keyed by **`(entityUniqueId, modelId, geomGen)`** for simultaneous LOD0/LOD1/LOD2 siblings!).
- **`ssr_rt_miss.cs.hlsl` Single SRV:** Binds `preSkinPool` once as a single `ByteAddressBuffer`/`StructuredBuffer` SRV so idle, half-rate-skipped (`rtBoundSlot`), and freshly skinned actors are shaded uniformly in one RT dispatch (no `3` disjoint pool buffers!).
- **Per-Entity Sub-Slot Selection (`writeSlot` Pinning):** Never overwrite `inFlightRasterSlot` OR `rtBoundSlot` during `halfRateSkip`! Pick `s ∈ {0, 1, 2}` excluding `{inFlightRasterSlot, rtBoundSlot}`; if both other slots are pinned, force a BLAS update on the target slot cleanly so `rtBoundSlot == rasterSlot`.
- **Rebased Per-Bucket `blasIndexBuf` Retained:** Keep `SsrRtPass`'s rebased `R32_UINT` per-bucket `blasIndexBuf` & `t_TriVerts` over the model's contiguous `poolVertBase` sub-span, setting BLAS `GeometryTriangles` `vertexFormat = RGB32_FLOAT`, **`vertexStride = 32`**. (`m_SkinSrcBuf` and `m_AnimVertBuf` stay unallocated when `r_skinCompute 1`.)

### 2.5 Honest Non-Claims & Clean Fallbacks (Carbon C #15 Verified!)
- **Do NOT claim `RB_JoinTouching` draw merging** for `idRenderModelMD5` (`DM_CONTINUOUS`) or skinned `idRenderModelGLTF` (`DM_CACHED`), which allocate per-surface `0`-based `triIndex_t` buffers without `R_CreateStaticBuffersForStaticModel` padding.
- **Fallbacks (`-> WP-SK1` VS skinning):** Overlays ([ModelOverlay.cpp:699](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/ModelOverlay.cpp#L699)), custom `newStage` optional-skinning shaders, pool capacity overflow (one-time warning, zero geometry drop), and `r_useGPUSkinning 0` (CPU skinning bypasses `WP-SK2`).
- **Lifetime Retirements:** Release pool spans after `NUM_FRAME_DATA` frames on `R_FreeEntityDefDerivedData` (`!keepCachedDynamicModel`), `FreeEntityDef`, idle-out-of-PVS sweep (`> NUM_FRAME_DATA` frames), and world teardown.

---

## 3. CVars & Controls

| Name | Flags | Default | Description |
|---|---|---|---|
| `r_skinCompute` | `CVAR_RENDERER \| CVAR_BOOL` | **`0`** | Census-gated (`SK-5`): enables unified GPU compute pre-skinning & RT pool unification. |
| `r_skinComputePoolMB` | `CVAR_RENDERER \| CVAR_INTEGER` | **`32`** (`8..256`) | Persistent pre-skinned vertex pool cap in MiB. |

---

## 4. Verification & Rollback

- **Gate SK2-A:** Vulkan Validation & D3D12 Debug Layer pass clean (`0` errors) across raster + multi-LOD `ShadowAtlas` + `SsrRtPass` (`r_ssrRtAnimHalfRateDist > 0` half-rate stress!) + dynamic overlays + pool overflow (`r_skinComputePoolMB 1`).
- **Gate SK2-B:** Pixel & SSR hit comparison (`r_skinCompute 1` vs `WP-SK1` baseline): `max|pos_delta| <= 1e-5`, normal/tangent dot `>= 0.99999`, zero missing draws, zero RT BLAS tearing on skipped frames.
- **Gate SK2-C (`SK-5` Live Win):** Only switch default or recommend enabling after `WP-U0` (`skinCensus`) proves measurable frame-time gain over `WP-SK1.1`.
- **Rollback:** Runtime toggle `r_skinCompute 0` immediately releases pool on next frame/teardown and reverts to `WP-SK1`.

---

## 5. Not Verified

- Exact GPU ALU/bandwidth win vs `WP-SK1.1` on target GPU (depends on `multipassFactor` & `SsrRtPass` animated cost measured by `WP-U0`).
- Live DX12 / SPIR-V bytecode compilation of `skin_preskin.cs.hlsl` and `USE_PRESKINNED` permutations.
