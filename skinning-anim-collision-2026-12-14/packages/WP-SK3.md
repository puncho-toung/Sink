# `WP-SK3` — CPU Skinning & Math Vectorization (`idSIMD_SSE` Repair + `AVX2/FMA` Backend)

**Track:** 4 (CPU Skeletal Animation & Joint Math)  
**Priority / Order:** **9th (After `WP-F1` / `WP-F2` / `WP-SK1` stabilize)**  
**Primary Owners:** `neo/CMakeLists.txt`, `neo/idlib/CMakeLists.txt`, `neo/sys/sys_public.h`, `neo/idlib/sys/posix/platform_linux.cpp`, `neo/sys/sdl/sdl_cpu.cpp`, `neo/sys/win32/win_cpu.cpp`, `neo/idlib/math/Simd.h`, `neo/idlib/math/Simd.cpp`, `neo/idlib/math/Simd_SSE.cpp`, `neo/idlib/math/Simd_AVX2.h` (new), `neo/idlib/math/Simd_AVX2.cpp` (new), `neo/d3xp/anim/Anim.cpp`, `neo/d3xp/anim/Anim_Blend.cpp`, `neo/renderer/Model_md5.cpp`

---

## 1. Purpose & Key Pre-Existing Findings Fixed

Inspection of `neo/idlib/math/Simd.cpp` and platform CPU detection showed that **`idSIMD_SSE` is currently DEAD on Linux x86_64 (`CPUID_GENERIC`), macOS, AND Windows x64 (`win_cpu.cpp` omits `CPUID_MMX`, failing `Simd.cpp:81` `CPUID_MMX && CPUID_SSE`)!** All CPU joint blending (`BlendJoints`, `BlendJointsFast`, `ConvertJointQuatsToJointMats`, `ConvertJointMatsToJointQuats`, `TransformJoints`, `UntransformJoints`) is running unvectorized scalar `idSIMD_Generic` on modern CPUs!

`WP-SK3` unlocks true SIMD acceleration safely across Linux & Windows with **exact IEEE/x87 parity (never enabling FTZ/DAZ!)** and fixes two latent memory/UB bugs in `idSIMD_SSE`.

---

## 2. Architecture & All Stage 2 + Binding Planner Fixes

### 2.1 Non-Colliding `cpuid_t` Bits & Strict FTZ/DAZ Prohibition (`sys_public.h:43-66`)
- Verified `cpuid_t` enum in [sys_public.h:43-66](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/sys/sys_public.h#L43-L66) ALREADY uses `0x02000..0x20000` (`CPUID_CMOV=0x02000`, `CPUID_FTZ=0x04000`, `CPUID_DAZ=0x08000`, `CPUID_XENON=0x10000`, `CPUID_CELL=0x20000`).
- **Allocate strictly unused high bits:**
  - `CPUID_AVX  = 0x40000`
  - `CPUID_AVX2 = 0x80000`
  - `CPUID_FMA  = 0x100000`
- **NEVER set `CPUID_FTZ` or `CPUID_DAZ`:** `idSIMD::InitProcessor` ([Simd.cpp:102-112](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/idlib/math/Simd.cpp#L102-L112)) calls `FPU_SetFTZ()` / `FPU_SetDAZ()` when those bits are present, flushing MXCSR subnormals and silently shifting physics / collision tolerances! Leave FTZ/DAZ strictly OFF.

### 2.2 Repair ALL 4 `InitProcessor` / CPUID Sites & Gate via `com_simdMode` (`SK-4`)
- Add CVar **`com_simdMode`** (`CVAR_SYSTEM | CVAR_INTEGER | CVAR_ARCHIVE`, `0..2`, default **`2`** after Gate SK3 parity pass: `0` = `Generic`, `1` = `SSE2`, `2` = `AVX2/FMA` when HW-supported, gracefully clamping down if OS/HW lacks AVX2/FMA).
- Update **ALL 4** CPU detection / selection paths cleanly:
  1. `neo/idlib/sys/posix/platform_linux.cpp:85-92`: replace stub returning `CPUID_GENERIC` with real x86_64 `__get_cpuid` / `__get_cpuid_count` + `XGETBV` (`_xgetbv(0) & 0x6 == 0x6` OS YMM save check!) detection emitting `CPUID_INTEL`/`CPUID_AMD`, `CPUID_MMX` (or decouple SSE2 check cleanly), `CPUID_SSE`, `CPUID_SSE2`, `CPUID_SSE3`, `CPUID_AVX`, `CPUID_AVX2`, `CPUID_FMA` (`OSXSAVE` verified!).
  2. `neo/sys/sdl/sdl_cpu.cpp:185-215`: synchronize SDL CPU capability reporting (`SDL_HasAVX`, `SDL_HasAVX2`, `FMA` + OS YMM validation) cleanly with `cpuid_t`.
  3. `neo/sys/win32/win_cpu.cpp:805-820`: fix Win64 detection omitting `CPUID_MMX` (and check AVX / AVX2 / FMA + `_xgetbv` OSXSAVE support!).
  4. `neo/idlib/math/Simd.cpp:65-115` (`idSIMD::InitProcessor`): dispatch `AVX2` (when `com_simdMode >= 2 && AVX2 && FMA`) -> `SSE` (when `com_simdMode >= 1 && SSE && SSE2`, without requiring `CPUID_MMX` on x86_64!) -> `Generic`; **manage processor singleton cleanly** (allocate/swap or retain tracked processor instances without leaking or double-freeing `SIMDProcessor` across `InitProcessor` / `Shutdown` / runtime switch!).

### 2.3 Fix Pre-Existing `idSIMD_SSE` UB & OOB Bugs BEFORE Activating SSE
Before `SSE` runs on Linux/Win64, repair BOTH latent bugs in `neo/idlib/math/Simd_SSE.cpp`:
1. **`Simd_SSE.cpp:291-303` (`Slerp` / strict-aliasing UB):** Replace `( *(unsigned int*)&cosom ) & (1 << 31)` strict-aliasing type-pun with standards-compliant `std::memcpy` bit inspection or `_mm_and_ps` SSE sign-mask operations (clean under `-fstrict-aliasing` / `-O2`).
2. **`Simd_SSE.cpp:864-866` (`TransformJoints` / `UntransformJoints` 48-byte OOB read):** `:864` loads `firstMatrix = jointMats + (firstJoint*3 - 3)*4` **BEFORE** the loop — reading **48 bytes before buffer base (`jointMats - 12 floats`) whenever `firstJoint == 0`!** Split or guard `firstJoint == 0` cleanly BEFORE pointer arithmetic so `jointMats[-3..-1]` is never touched (100% ASan / Valgrind clean!).

### 2.4 Isolated `Simd_AVX2.cpp` + `-ffp-contract=off` Across ALL Builds (`CMakeLists.txt` & `idlib/CMakeLists.txt`)
- **Zero Engine Headers & No PCH in `Simd_AVX2.cpp`:**
  - `neo/idlib/CMakeLists.txt:140-144` generates `precompiled.h.gch` in the baseline ISA (no `-mavx2 -mfma`), and `:15-45` globs `ID_MATH_SOURCES` (`math/*.cpp`).
  - Isolate `Simd_AVX2.cpp` strictly from `precompiled.h` and engine/inline headers (`SKIP_PRECOMPILED_HEADERS`, minimal plain C++ types + `<immintrin.h>` behind the `idSIMDProcessor` virtual interface!), compiling ONLY `Simd_AVX2.cpp` with per-file flags `-mavx2 -mfma` (GCC/Clang) or `/arch:AVX2` (MSVC), while the rest of the binary remains at baseline ISA (preventing VEX/AVX2 instruction emission into pre-CPUID global constructors!).
- **Global `-ffp-contract=off` Across ALL Build Types ([CMakeLists.txt:225-230](file:///run/media/scythe/Extreme%20SSD/claudespace/work/unified-v2/rbdoom/neo/CMakeLists.txt#L225-L230)):**
  - Currently `-ffp-contract=off` is set ONLY for `Release` / `RelWithDebInfo` / `MinSizeRel` (omitted from `Debug`!). Move `-ffp-contract=off` into `add_compile_options` unconditionally across ALL build configs so FMA/non-FMA builds never diverge numerically; inside `Simd_AVX2.cpp`, verify every `fmadd` vs separate mul+add stays within exact deterministic parity tolerances (`<= 1e-6f`) — or explicitly disable implicit FMA contraction where bit-exactness with `Generic`/`SSE` is required.

### 2.5 Root-Joint Scan, Single-Frame Skips & Ownership Boundary
- **Root-Joint Scan in `Anim.cpp` (`1090-1205`) / `Anim_Blend.cpp` (`4893-4923, 5287-5358`):**
  - Never check `jointMods[0].jointNum == 0` to detect root modification! Scan `jointMods` cleanly for `hasRoot = true` (`jointNum == 0`) so out-of-order joint-mod lists remain 100% safe.
  - Apply single-frame skip (`Memcpy` instead of Slerp) cleanly for BOTH `backlerp <= 0.0f` **AND** `backlerp >= 1.0f`.
- **SIMD Kernels Accelerated in `Simd_SSE` & `Simd_AVX2`:**
  - `BlendJoints`, `BlendJointsFast` (2-wide SSE2 / 4-wide AVX2 joint quaternions + normalized slerp/nlerp parity), `ConvertJointQuatsToJointMats`, `ConvertJointMatsToJointQuats`, `TransformJoints`, `UntransformJoints`.
  - Apply vectorized matrix/joint transforms at callers in `Anim_Blend.cpp`, `Model_md5.cpp:1430-1560`, and `Model_gltf.cpp`.
- **Explicit Ownership Boundary (Former `WP-SK3.6` Dropped):**
  - **`WP-SK3` makes ZERO edits to `DrawVert_intrinsics.h`!** All vertex position-skinning zero-weight / scalar fallback work in `DrawVert_intrinsics.h` is owned exclusively by **`WP-CQ3`**.

---

## 3. Verification & Rollback

- **Gate SK3-A (CPUID & ASan/UBSan):** Run on Linux x86_64 & Windows x64 with `com_simdMode 0`, `1`, and `2` under ASan + UBSan: verify zero OOB reads at `firstJoint == 0` (`Simd_SSE.cpp:864`), zero strict-aliasing UB (`:291`), zero MXCSR FTZ/DAZ bits enabled, and no AVX instructions executed when `com_simdMode 0` or on non-AVX CPUs.
- **Gate SK3-B (Numerical Parity):** Compare randomized joint quats/mats (`1..256` joints, root mods, `backlerp ∈ {0, 0.25, 0.5, 0.99, 1.0}`) across `Generic (0)` vs `SSE (1)` vs `AVX2 (2)`: assert max joint matrix component error `< 1e-5f` and zero quaternion hemisphere flip bugs.
- **Gate SK3-C (`WP-U0` Benchmark):** Measure `CreateFrame` & joint conversion ticks via `g_skinProfile 1` (`skinCensus`) across `com_simdMode 0 -> 1 -> 2`.
- **Rollback:** Runtime/archive toggle `com_simdMode 0` reverts cleanly to scalar `idSIMD_Generic`.

---

## 4. Not Verified

- Actual live Windows `win_cpu.cpp` & Linux `platform_linux.cpp` runtime speedups (SSE/AVX2 currently inactive on Linux/Win64 builds until `WP-SK3` lands).
- Exact `ONATIVE` interaction in `CMakeLists.txt` (`-march=native` builds vs portable `baseline + Simd_AVX2.cpp`).
