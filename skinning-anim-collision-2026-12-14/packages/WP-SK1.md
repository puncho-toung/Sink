# `WP-SK1` — GPU Skinning Binding Compression, Unsorted-Weight-Safe Math & Compute `t_GroupToJob`

**Track:** 3 (GPU Vertex & Compute Skinning Pipeline)  
**Priority / Order:** **7th (`WP-SK1.1` & `WP-SK1.2` always-on safe after `WP-F1`+`WP-F2`; `WP-SK1.3` follows immediately)**  
**Primary Owners:** `neo/renderer/VertexCache.h`, `neo/renderer/VertexCache.cpp`, `neo/renderer/NVRHI/BufferObject_NVRHI.cpp`, `neo/renderer/NVRHI/RenderBackend_NVRHI.cpp`, `neo/renderer/RenderProgs.h`, `neo/renderer/RenderProgs.cpp`, `neo/renderer/NVRHI/RenderProgs_NVRHI.cpp`, `neo/renderer/Passes/SsrRtPass.cpp`, `neo/renderer/RenderSystem.h`, `neo/sys/DeviceManager_VK.cpp`, `neo/shaders/`

---

## 1. Objective

Eliminate per-entity descriptor-set creation/re-binding and 256-byte joint alignment waste in GPU raster skinning **with zero visual or quality loss**:
- **`WP-SK1.1`:** Switch skinned Set-0 `t11` (`StructuredBuffer<float4> matrices`) to whole-buffer bindless offset lookup indexed via a tiny volatile constant buffer `b3` (`jointOffsetCB`), shrink `CACHE_JOINT` padding, and slash skinned descriptor churn across **all 30 skinned binding layouts (`90` sets total across `NUM_FRAME_DATA = 3`)**.
- **`WP-SK1.2`:** Eliminate VS input/ALU waste cleanly via `LAYOUT_DRAW_VERT_SKINNED` (`BLENDINDICES0`/`BLENDWEIGHT0`), descending-weight branch skipping on sorted weights (`WP-F2`), explicit `FindShader` per-stage filtering, and NaN-proof guarded TBN orthogonalization.
- **`WP-SK1.3`:** Upgrade `SsrRtPass` animated compute skinning (`ssr_rt_skin.cs.hlsl`) from binary search to `O(1)` `t_GroupToJob`, add non-throwing `TryAllocJoint`, and align RT skinning guards.

---

## 2. Sub-Package Specifications & Stage 2 Fixes

### 2.1 `WP-SK1.1` — Bindless Whole-Buffer Joint SRV (`t11`) + Volatile Offset CB (`b3`)

#### A. Whole-Buffer Binding Across All 30 Skinned Layouts (`RenderBackend_NVRHI.cpp:994-3420`)
- Replace all **`16` duplicated skinned Set-0 blocks** (which cover **`22`** skinned `BINDING_LAYOUT_*` enums; the remaining **`8`** derived SSR/SSS/PPR/LightFroxel skinned layouts automatically copy Set 0 via `CopyBindingSetDescInPlace` — **`22 + 8 = 30` layouts**, `30 × 3 = 90` cached binding sets across `NUM_FRAME_DATA = 3`!).
- Instead of `StructuredBuffer_SRV( 11, currentJointBuffer, UNKNOWN, BufferRange( currentJointOffset, jointBytes ) )` (which recreates Set-0 Vulkan/DX12 descriptor sets per entity offset):
  1. Bind `t11` (`StructuredBuffer<float4>`) with whole-buffer `BufferRange( 0, jointBuf->GetAllocedSize() )` (`frameData[drawListNum].jointBuffer`, or `staticData.jointBuffer` if static).
  2. Bind volatile constant buffer **`b3`** (`cbuffer JointOffsetCB : register(b3) { uint4 jointBaseFloat4; };`, `b3` verified unused across `neo/shaders/`, leaving `RP_SURFLIGHTS_SLOT = 2` at [RenderProgs.h:258](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/RenderProgs.h#L258) untouched and staying within DX12's 64-DWORD root signature cap — `DEBUG_SKINNED` = `61 DW <= 64 DW`).
  3. Update `jointOffsetCB` **ONLY when `renderProgManager.ShaderUsesJoints()` is true** AND `jointBaseFloat4 != lastWrittenJointBaseFloat4` (tracking and resetting `lastWrittenJointBaseFloat4 = UINT32_MAX` in `commandList->open()` / command-list begin!).

#### B. Ring Capacity, Latching & Alignment Safety (Carbon C #4 & #8 Verified!)
- **Raise `r_skinJointOffsetVersions` Default to `65536`:**
  - `r_skinJointOffsetVersions` (`CVAR_RENDERER | CVAR_INTEGER`, default **`65536`**; `16 MiB` host-visible volatile ring at `256 B` alignment / `4 MiB` at `64 B`).
  - Why `65536`: with `NUM_FRAME_DATA = 3` ([precompiled.h:98](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/idlib/precompiled.h#L98)) and `DeviceManager_VK::Present` syncing N-2 ([DeviceManager_VK.cpp:1731-1740](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/sys/DeviceManager_VK.cpp#L1731-L1740)), two active GPU frames share the volatile CB ring (`32768` writes/frame max vs `8192` at 16k). Track per-frame write count cleanly; never exceed `maxVersions / 2` in a single frame!
- **Per-Frame Bindless Latch & Vulkan `VUID-00328`-Safe Joint Alignment:**
  1. Add `int storageBufferOffsetAlignment` to `glconfig_t` (`RenderSystem.h`), populated from `VkPhysicalDeviceLimits::minStorageBufferOffsetAlignment` in `DeviceManager_VK.cpp` (and `16` on DX12 where `StructuredBuffer<float4>` `FirstElement` counts 16-byte elements).
  2. Latch `r_skinJointBindless` (`CVAR_RENDERER | CVAR_BOOL | CVAR_ARCHIVE`, default **`1`**) once per frame in `idVertexCache::BeginBackEnd()` ([VertexCache.cpp:2042](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/VertexCache.cpp#L2042)) for the upcoming frontend `listNum`, carrying that latched flag with `frameData[i]` into backend `drawListNum` so frontend alignment and backend binding NEVER diverge mid-frame.
  3. In [VertexCache.cpp:1491](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/VertexCache.cpp#L1491), align `CACHE_JOINT` to:
     `const int jointAlign = jointBindlessForAlloc ? Max( 16, glConfig.storageBufferOffsetAlignment ) : uniformBufferOffsetAlignment;`
     *(Guarantees `offset % minStorageBufferOffsetAlignment == 0` — making BOTH `r_skinJointBindless 0` ranged SRV fallback AND a hard `jointOffsetCB` per-frame overflow fallback [`>= maxVersions / 2` -> `jointBaseFloat4 = 0` + per-draw `BufferRange(currentJointOffset, ...)`] **100% legal on every Vulkan/MoltenVK/Intel/D3D12 driver**, while still shrinking padding `4×–16×` vs 256 B today!)*
  4. Update `idUniformBuffer::Update` assertion at [BufferObject_NVRHI.cpp:928](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/NVRHI/BufferObject_NVRHI.cpp#L928) (or pass joint alignment / invoke base buffer update for `CACHE_JOINT` joint buffers) so 16–64 B joint updates do not assert on `uniformBufferOffsetAlignment` (`256`).

---

### 2.2 `WP-SK1.2` — Lossless Vertex Layout, Sorted-Weight Fast Path & Shader Wiring

#### A. `LAYOUT_DRAW_VERT_SKINNED` (Carbon C #1 Verified!)
- Never emit two `"COLOR"` descriptors with `arraySize = 1` (causes duplicate `SemanticName="COLOR", SemanticIndex=0` -> D3D12 `CreateGraphicsPipelineState` `E_INVALIDARG` at `d3d12-shader.cpp:254-263`!).
- Define `LAYOUT_DRAW_VERT_SKINNED` ([RenderProgs.cpp:191+](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/RenderProgs.cpp#L191)) matching `VS_IN` slots `0..5` identically across Vulkan (`location 0..5` by array order in `vulkan-shader.cpp:176-197`) and D3D12:
  - `[0]` `"POSITION"` (`RGB32_FLOAT` @ `offsetof(xyz)`)
  - `[1]` `"TEXCOORD"` (`RG16_FLOAT` @ `offsetof(st)`)
  - `[2]` `"NORMAL"` (`RGBA8_UNORM` @ `offsetof(normal)`)
  - `[3]` `"TANGENT"` (`RGBA8_UNORM` @ `offsetof(tangent)`)
  - `[4]` `"BLENDINDICES"` (`RGBA8_UINT` @ `offsetof(color)`) — HLSL: `uint4 color : BLENDINDICES0;`
  - `[5]` `"BLENDWEIGHT"` (`RGBA8_UNORM` @ `offsetof(color2)`) — HLSL: `float4 color2 : BLENDWEIGHT0;`
- Gate `LAYOUT_DRAW_VERT_SKINNED` and `USE_SKIN_VS_OPT` via `r_skinVsOpt` (`CVAR_RENDERER | CVAR_INTEGER | CVAR_INIT`, default **`1`** — **restart required; do NOT claim `reloadShaders` toggles `CVAR_INIT`**, per Carbon C #3).

#### B. `FindShader` Per-Stage Filtering & `19` Builtin `.vs.hlsl` Files (Carbon C #3 Verified!)
- Update `idRenderProgManager::FindShader` ([RenderProgs.cpp:2262-2351](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/RenderProgs.cpp#L2262-L2351)):
  1. Strip **`USE_SKIN_VS_OPT`** when `stage == SHADER_STAGE_FRAGMENT` (because `Init()` passes `builtins[i].macros` to BOTH VS & PS at `:1802-1811`).
  2. Add **`USE_SKIN_VS_OPT`** to the `"refract"` `SHADER_STAGE_VERTEX` whitelist ([RenderProgs.cpp:2278](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/RenderProgs.cpp#L2278)) alongside `"USE_GPU_SKINNING"`.
- Apply `#if USE_SKIN_VS_OPT` skinning helper across all **`19`** `.vs.hlsl` shaders listed in [shaders.cfg](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/shaders/shaders.cfg#L1-L90) with `USE_GPU_SKINNING`.
  - Keep dead/unreferenced [neo/shaders/skinning.inc.hlsl](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/shaders/skinning.inc.hlsl) **untouched**.
  - Note `NORMAL_CUBE_SKINNED` binds Set `5` and `OCTAHEDRON_CUBE_SKINNED` Set `14`.
  - In `texture_color.vs.hlsl`, use exact uint indexing under `USE_SKIN_VS_OPT 1` (and preserve `/ 255.0` scalar conversion consistency when disabled).

#### C. Lossless Weight-Check & Guarded TBN Math (Zero `NaN`, No Quality Regression)
- Relies strictly on **`WP-F2`** (`GLMB_VERSION 109` sorted weights `w0 >= w1 >= w2 >= w3`, `sum == 255`):
  - Single-bone fast path when `weights.y == 0.0` (skips joint fetches 1..3 and scalar weight multiplication, taking exact `joints[j0]`).
  - Multi-bone path accumulates `j0 * w0 + j1 * w1`, conditionally adding `j2 * w2` only if `weights.z > 0.0` and `j3 * w3` only if `weights.w > 0.0`.
  - **Keep `normalize` (`len2 > 1e-20 ? v * rsqrt(len2) : fallback`) on BOTH 1-bone and multi-bone branches** cleanly (bone matrices may contain scale/non-unit compressed normal rounding).
  - **Guarded TBN Bitangent (Carbon C #9 Verified!):** NEVER emit unguarded `normalize(cross(normal, tangent))` (degenerate UVs or 2-bone 180° twist `M = diag(1,0,0)` yields `cross = (0,0,0)` -> `0/0 = NaN` HDR/Bloom/TAA corruption!):
    ```hlsl
    const float nLen2 = dot( normal.xyz, normal.xyz );
    normal.xyz = ( nLen2 > 1e-20 ) ? ( normal.xyz * rsqrt( nLen2 ) ) : float3( 0.0, 0.0, 1.0 );
    const float tLen2 = dot( tangent.xyz, tangent.xyz );
    tangent.xyz = ( tLen2 > 1e-20 ) ? ( tangent.xyz * rsqrt( tLen2 ) ) : float3( 1.0, 0.0, 0.0 );
    const float3 b = cross( normal.xyz, tangent.xyz );
    const float bLen2 = dot( b, b );
    bitangent.xyz = ( bLen2 > 1e-20 ) ? ( b * rsqrt( bLen2 ) * tangentSign ) : float3( 0.0, 0.0, 0.0 );
    ```
  - *Honest Design Note:* Orthogonalizing `cross(N, T)` matches CPU & RT `ssr_rt_skin.cs.hlsl:145-153` orthonormal TBN conventions; only exotic sheared / 3-bone 180° (`det(M) < 0`) cases can invert relative to raw `M * B_pre` while keeping `(N, T, B)` orthonormal.

---

### 2.3 `WP-SK1.3` — `SsrRtPass` `t_GroupToJob` & Safe Joint Allocation

1. **Non-Throwing `TryAllocJoint` (Carbon C #10 Verified!):**
   - `idVertexCache::ActuallyAlloc` ([VertexCache.cpp:1492-1496](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/VertexCache.cpp#L1492-L1496)) throws `idLib::Error("Out of joint buffer cache")` on overflow rather than returning `0`!
   - Add non-throwing `idVertexCache::TryAllocJoint` (pre-checking remaining `VERTCACHE_JOINT_MEMORY_PER_FRAME` capacity cleanly before advancing `jointMemUsed`) for optional RT off-screen/LOD-sibling joint uploads; on overflow skip that RT frame upload + warn once cleanly.
   - Require `vertexCache.CacheIsCurrent(handle) && !idVertexCache::CacheIsStatic(handle)` in `R_GatherSsrRtView`, and resolve backend joint offsets via `vertexCache.GetJointBuffer( src.jointCache, &jb )` (`job.jointFloat4Off = (uint32)(jb.GetOffset() >> 4)`).
   - Preserve `(uint64)tr.frameCount * 0x9E3779B97F4A7C15ull` protoCount perturbation ([SsrRtPass.cpp:2296-2299](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/renderer/Passes/SsrRtPass.cpp)) aligned with `WP-F1`.
2. **`t_GroupToJob` `O(1)` Compute Dispatch (`ssr_rt_skin.cs.hlsl`):**
   - Replace per-thread binary search across `t_SkinJobs` with uniform 32-bit `t_GroupToJob[flatGroup]` = `(jobIdx << 16u) | localGroupIdx`.
   - **65535 Workgroup Limit Guards (Carbon C #11 Verified!):** Guard `jobIdx < 65536` and `groups <= 65536`, and execute 2D dispatch **`( 64, ( totalGroups + 63 ) / 64, 1 )`** (computing `flatGroup = groupId.y * 64u + groupId.x` with `if ( flatGroup >= totalGroups ) return;` inside compute) or chunk batches `<= 65535` groups so neither D3D12 `D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION` nor Vulkan `VUID-vkCmdDispatch-groupCountX-00386` can fail.
   - Keep `ssr_rt_skin.cs.hlsl` descending weight fast path + `nLen2/tLen2 > 1e-20` guards independent of `r_skinVsOpt`.

---

## 3. Verification & Rollback

- **Gate SK1-A (Validation Layers Clean):** Run Vulkan Validation + D3D12 Debug Layer across ALL 30 skinned binding layouts, `"refract"` skinned, ShadowAtlas, GBuffer, Forward, Interactions, Ambient, Debug Octahedron, and `SsrRtPass` with BOTH `r_skinJointBindless 1` & `0` and tiny `r_skinJointOffsetVersions 64` (exercising overflow fallback!). Zero validation errors, zero `VUID-00328`, zero `E_INVALIDARG`.
- **Gate SK1-B (Visual & Sub-LSB Parity):** Capture HDR screenshot diffs & RT SSR buffers (`r_skinVsOpt 1` vs `0`, `r_skinJointBindless 1` vs `0`): zero visual diffs on unsorted-rejected `v109` glTF + MD5 actors; zero `NaN` pixels under stress animation.
- **Gate SK1-C (`WP-U0` Census):** Confirm `bindSkinnedCreated` (Set `0`) drops near-zero after warmup (`<= 90` total across all 30 layouts × 3 frames) and `CACHE_JOINT` bytes/frame drop dramatically.
- **Rollback:** `r_skinJointBindless 0` (runtime fallback), `r_skinVsOpt 0` (`CVAR_INIT` fallback on restart).

---

## 4. Not Verified

- `compileshaders.cmake` and `ShaderMake` CLI invocations (not under `review/engine/` mirror).
- Live DXC / SPIR-V / DXIL bytecode sizes and hardware VS occupancy deltas (measured at Gate SK1-C).
