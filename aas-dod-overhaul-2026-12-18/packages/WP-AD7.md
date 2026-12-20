# WP-AD7: Normalized Flat Global Binary `.baas` v1 (`MP-E4c`), Parsed-Only `contentHash64` Stamping & `AI-package` (`nlw5` / `iob <= 24` + Default Flip)

**Revision 3 (2026-12-19):** Post-Restructuring Sequential Audit (Claude Opus 5.5 + Gemini Carbon double-check against `join-91m` @ `b6b8836d`). Incorporates earlier Fable 5.2 (`max`) blockers R1-B5/B6 & amendments R1-A9..A11 plus `0 MB` zero-copy `NormalizeToReloadedState()` (fixing `aas_writeText 0` reload without a `+1.5–2.5 GB` `idFile_Memory` RAM spike), retained `crc = c` + `sectionsCRC32` + `WP-AD8` `propBakeCRC` header slot, uninitialized `aasPortal_t::maxAreaTravelTime` stack-garbage fix, `Prefetch_Take` one-shot fixes, `MapGraphDirector::WorldDigest` `"cm"` guard + `headerCRC32`, `nlw5` (`oob,farb <= 13`, `iob <= 24`, meta v5 `ordBytes`, `NL_FORMAT` child env var), documented `.nld4` refusal (`dc_bake` out-of-tree), `rtdContentHash64` in `rd_native.h`, 64-bit FNV-1a in `idlib/hashing/FNV64.h`, and dropping `RVOF`/`RREV` on disk (~25–46 MB saved).

| Field | Value |
| :--- | :--- |
| **Phase / Lane** | Phase 2A — Coordinated Binary Asset Wave (Aligns directly with `WP-CQ6` `CMBF` v2) |
| **Dependencies** | `WP-AD3` (immutable flat `reachHot`/`revReachHot`/`reachCold`), `WP-AD4` (Consult-10 router), `WP-AD6` (`SCC1`), `WP-CQ6` (`CRC @ 12` convention) |
| **Target Files (`rbdoom-j91m`)** | **new** `neo/idlib/hashing/FNV64.h` (shared from `neo/sinkx/SinkX_det.cpp:1286`); `neo/aas/AASFile.h`, `AASFile_local.h`, `AASFile.cpp:770-921, 1061, 1165, 1253, 1319-1344, 1351-1510`, `AASFileManager.cpp:61-70`, `AASFile_router.h/.cpp:277-335`; `neo/tools/compilers/aas/AASBuild.cpp:43-45, 1369, 1429, 1455, 1919-1940, 2006-2031, 2076-2233`; `neo/d3xp/Game_local.cpp:1376`, `neo/d3xp/ai/AAS.cpp:36, 128-160`, `AAS_router.h:40-44`, `AAS_router.cpp:258-323`; `neo/libs/aasrouter/{nl_ask.h, nl_walk.h, rt_doors.h, dc_walk.h}` + synced `neo/libs/aasrouterbake/src/{rd_native.h:33-68, nl_pack.h, nl_bake.cpp:231, 240, nl_ask.h, nl_walk.h}`; `neo/d3xp/gamesys/MapGraphDirector.cpp:1207-1294`; `neo/framework/Prefetch.cpp:322-329, 492-516`, `FileSystem.cpp:258-311, 1137-1230`, `FileSystem_open.cpp:674-744` |
| **Save / Wire Impact** | **Zero** (`0` `BUILD_NUMBER` bump; identical `MapGraphDirector::WorldDigest()` across host/clients; ASCII `.aas` fallback intact) |
| **Proposed CVars / Cmds** | `aas_writeBinary`, `aas_writeText`, `aas_loadBinary`, `aas_baasVerify`, `aas_routerFormatVersion` (`0` = auto `4`/`5`, passed as `NL_FORMAT`), `aasDumpText`, `aasVerifyBinary` |

---

## 1. Problem & Verified Baseline (`join-91m` @ `b6b8836d`)

*(Note: WP-AD7 target paths in `neo/aas/`, `neo/tools/compilers/aas/`, `neo/libs/aasrouter*`, `MapGraphDirector.cpp`, and `Prefetch.cpp` are unchanged by the `b6b8836d` split; `FileSystem.cpp` split into `FileSystem.cpp`, `FileSystem_open.cpp`, and `FileSystem_resources.cpp`.)*

1. **Text `.aas` scaling & load wall:** ASCII `.aas48` hits **555 MB** on `om64k` (330k areas) and ~1.1 GB at 650k areas (near the 2 GiB `int` cap at ~1.31M areas), paying single-threaded `idLexer` + `FinishAreas()` BSP traces on every load.
2. **Why `.baas` v1 MUST be flat global tables built via zero-copy `NormalizeToReloadedState()` (R1-B5, R1-B6 & `aas_writeText 0` fix):**
   - **Shared geometry (R1-B5):** Faces and edges are shared across areas (`AASFile.h:166-173`, `AASBuild_file.cpp:169-257`) and `idReachability::edgeNum` is a global edge index. Make `.baas` v1 flat global tables with per-section CRC; leave conditional paging to `WP-AD9`.
   - **Compile vs reload divergence & `aas_writeText 0` blocker:** `Build` (`AASBuild.cpp:1369`) and `BuildReachability` (`:1455`) write ASCII `.aas`, and `WriteRouterFiles` (`:2103`, gated on `aas_routerBake 1` at `:2186`) reloads by name from disk (`file->Load(name, 0)`). With `aas_writeText 0`, no disk `.aas` exists to reload (and buffering a 555 MB–1.1 GB `.aas` in `idFile_Memory` + `idLexer::LoadMemory` would spike compiler RAM by **`+1.5 to +2.5 GB`**!). Meanwhile, `Load` (`AASFile.cpp:1359, :1388`) stores `crc = mapFileCRC` (`0` on reload!) and drops the parsed 3rd token `c` — which would write `geometryCRC = 0` into `.baas` and break `WorldDigest`!
3. **`nlw5` real caps (`<= 8` / `< 255`) & unbounded in-degree `iob`:**
   - Widths are already computed via `BitsFor(max + 1)` (`nl_pack.h:132`, keeping all-ones free for sentinel — there is no 12-bit off-by-one collision), currently capped at **`8`** (`nl_ask.h:101`, `nl_pack.h:144`) with `o < 255` refusals (`nl_pack.h:175, 176, 187`).
   - **`iob` (incoming ordinal) is NOT bounded by `4096`** (`MAX_REACH_PER_AREA` caps out-degree only!) — needs **`iob <= 24`** while `oob, farb <= 13`. Byte-sized stores (`Ln.paths` 1 B and 4-B patch records) also need widening under `meta` v5, and standalone `aasrouterbake` (`AASBuild.cpp:2006-2031`) has no `idCVar` access so `rbdmap` must pass `NL_FORMAT` via environment variable!
   - The `.nld4` baker (`dc_bake.cpp`) is **out-of-tree** (`AASBuild.cpp:1982-1984`): lock `WP-AD7` to documented `.nld4` refusal (`Deg(da[p]) <= 255` at `rt_doors.h:222, 232`, caught cleanly by `AAS_router.cpp:55-58` stock fallback) and fix the stale `"version 2"` comment at `rt_doors.h:105`.
4. **`Prefetch_Take` one-shot trap (`Prefetch.cpp:492-516`):** `GetFileLength` (`FileSystem.cpp:301 -> 309`) and `ReadFile(NULL)` (`:1208`) go through `OpenFileRead` → `ServePrefetched` (`FileSystem_open.cpp:689-695`), **consuming and freeing** the prefetched buffer! Probing `.baas` before opening or calling `GetFileLength` at `AAS_router.cpp:261, :318` before `ReadBlob` destroys the prefetch.
5. **Non-deterministic stack garbage in `ParsePortals` (`AASFile.cpp:1253`):** `aasPortal_t portal;` leaves `maxAreaTravelTime` + 2 tail padding bytes uninitialized! `idAASSettings` (`idStr`), `aasFace_t` (2 B pad), `aasPortal_t` (2 B pad), `idReachability_Special` (`idDict`), and `nlwStamp_t` (4 B tail pad) are non-POD or padded and cannot be raw-dumped for deterministic CRCs.

---

## 2. Concrete Design & Binary Formats

### 2.1 Zero-Copy `NormalizeToReloadedState()` & `.baas` v1 Flat Global Container (`maps/<map>.<aasType>.baas`)
- **Shared `WriteAASOutputs()` (called from BOTH `AASBuild.cpp:1369` `Build` AND `:1455` `BuildReachability`, independent of `aas_routerBake`!):**
  1. If `aas_writeText 1`, call `file->Write(fileName, mapFileCRC)` **first** (before normalization).
  2. Run **`0 MB` zero-copy `idAASFileLocal::NormalizeToReloadedState()`**:
     - Round float fields (`settings`, `planeList` + `SetNormal/SetDist`, `vertices`, `reach->start/end`) through a 64-byte stack buffer matching `%1.10f` + trailing-zero strip (`File.cpp:338-345`) + `idToken` float parse (`0` heap bytes);
     - Set `areas[i].travelFlags = AreaContentsTravelFlags(i)` (`AASFile.cpp:1107`);
     - **In-place reverse** each `areas[i].reach` singly-linked list (`:1129-1130`, 0 allocs);
     - Call `LinkReversedReachability()` (`:1207`), `FlattenReachabilities()` (`WP-AD3`), and `FinishAreas()` (`:1497`).
  3. If `aas_writeBinary 1`, write `.baas` from the normalized instance (under `aas_baasVerify 1`, assert `0` diffs against a fresh disk `Load()`!).
  4. Make `idAASFileLocal::Load()` (via `AASFileManager.cpp:61-70`) accept `.baas` directly so `runReach` (`AASBuild.cpp:1429`) and `routerMap` (`:2228 -> :2103`) work seamlessly even when `aas_writeText 0`!
- **Retain parsed `geometryCRC` (`AASFile.cpp:1388-1394`):** Set `crc = c;` on text load so `GetCRC()` returns the real ASCII 3rd token (`mapFile->GetGeometryCRC()`), NEVER `0`!

```text
[0] baasHeader_t (128 B exact, alignof == 8, 0 implicit padding, little-endian, compile_time_assert == 128)
    0..3   char[4]   magic = 'BAAS'
    4..7   uint32    formatVersion = 1
    8..11  uint32    flags (bit0=HAS_CENTERS_BOUNDS, bit1=RUNTIME_FIXES_F5, bit2=HAS_SECTIONS)
    12..15 uint32    geometryCRC      <-- FIXED OFFSET 12: RAW mapFile->GetGeometryCRC() (identical to WP-CQ6 CMBF v2!)
    16..23 uint64    contentHash64    <-- 64-bit FNV-1a over PARSED values ONLY (zero FinishAreas centers or maxAreaTravelTime!)
    24..27 uint32    buildNumber      <-- diagnostic only
    28..31 uint32    settingsHash32   <-- hash of explicit serialized 'SETT' (catches aas.def drift, OD-1)
    32..75 uint32[11] counts (planes, verts, edges, edgeIdx, faces, faceIdx, areas, nodes, portals, portalIdx, clusters)
    76..83 uint32    numReach, numSpecialReach
    84..87 uint32    numSections      <-- flat section directory count
    88..95 uint64    sectionDirOffset <-- 16-byte-aligned trailing section directory
    96..99 uint32    maxTreeDepth     <-- pre-verified <= 128 (skips recursive MaxTreeDepth on load)
    100..103 uint32  headerCRC32      <-- CRC32 of bytes 0..99
    104..107 uint32  sectionsCRC32    <-- CRC32 of trailing sectionDir (catches < 48u 'PROP'-only rebuilds on time <= 0!)
    108..111 uint32  propBakeCRC      <-- WP-AD8 model-prop AAS CRC (0 when staticPropRows == 0; verified after Game_local.cpp:1376!)
    112..127 uint32  reserved[4] = 0

[1] Flat Global Sections (each 16-byte aligned, explicit padding-free disk structs, indexed by trailing sectionDir {fourCC, offset, size, flags, crc32}):
    - 'SETT': explicitly serialized idAASSettings fields (handles idStr fileExtension cleanly)
    - 'PLAN', 'VERT', 'EDGE', 'EIDX': idPlane[], idVec3[], aasEdge_t[], aasIndex_t[]
    - 'FACE', 'FIDX': padding-free baasDiskFace_t[], aasIndex_t[] (no 2-B uninit hole!)
    - 'AREA': baasDiskArea_t[numAreas] (includes pre-baked bounds & center, skipping FinishAreas when RUNTIME_FIXES_F5 matches!)
    - 'NODE': aasNode_t[numNodes]
    - 'PORT', 'PIDX', 'CLUS': baasDiskPortal_t[numPortals] (5 * int32 = 20 B, NO maxAreaTravelTime/pad!), portalIndex[], clusters[]
    - 'ROFF', 'RHOT', 'RCLD': WP-AD3 flat forward SoA directly block-readable into RAM!
    - 'SPEC': explicitly serialized key/value pairs for idReachability_Special::dict
    - **RVOF / RREV DROPPED ON DISK:** Derive WP-AD3 reverse-reach CSR from ROFF+RHOT in 2 linear counting-sort passes (< 8 ms on om64k), saving 25–46 MB per .baas and preventing forward/reverse corruption mismatches by construction!
    - Optional trailing sections: 'SCC1' (WP-AD6), 'PROP' (WP-AD8)
```

- **Direct block load & `aasDumpText`:** Bulk-reads `ROFF`/`RHOT`/`RCLD` + derives `RVOF`/`RREV` in `< 8 ms`, skipping `idLexer` and `FinishAreas()` (`555 MB` ASCII tens of seconds → `~130–160 MB` `.baas` in `< 0.5 s`). `aasDumpText` emits each area's reaches in **descending `number` (`count - 1` down to `0`, `I-ORDER-FWD`)** to reproduce byte-identical ASCII `.aas`.
- **Zero-init parser structs (`AASFile.cpp:1061, 1165, 1253`):** Zero-initialize `face = {}`, `area = {}`, and `portal = {}` so `contentHash64` and `aasVerifyBinary` are 100% deterministic.

### 2.2 Parsed-Only 64-Bit FNV-1a `contentHash64`, `"RTG2"`/`"stamp"` & `Prefetch_Take` / `WorldDigest` Rules
1. **Dependency-free 64-bit FNV-1a (`neo/idlib/hashing/FNV64.h`, shared from `SinkX_det.cpp:1286`):** No xxHash64/Wyhash exists in `neo/`. Normal `.baas` load reads `baasHeader_t.contentHash64` in **`0 ms`**; hashing only runs at `rbdmap` compile time, ASCII fallback, or `aas_baasVerify 1` (`~0.1 s` on 120 MB). Hash ONLY parsed on-disk values (explicit `'SETT'` serialization, `numAreas`, parsed area fields, `reachHot[]`, `reachCold[]`, `baasDiskPortal_t` — **never** `maxAreaTravelTime` or derived `FinishAreas` centers!).
2. **`"RTG2"` + `"stamp"` section (`AASFile_router.cpp:280, 297, 300`, `rd_native.h:33-68`, `nl_bake.cpp:240`):**
   - Keep `"RTG1"` readable in `rd_native.h:41`; carry stamp fields through `Fixture4` to `nl_bake.cpp:240`; serialize the 36-B `nlwStamp_t` **field-by-field via `nl::Put`** (avoiding 4 B implicit struct tail padding!).
   - **CRITICAL:** Compute **`rtdContentHash64` inside `rd_native.h` AFTER line `:54`** over sorted area indices with `f.g.mutableArea[a] != 0` (matching `AAS_router.cpp:297`'s `g.mutableArea` after `ReadDoorList`), NOT in `AASFile_router.cpp` (which doesn't read `.rtd`)! Adding `"stamp"` changes `Fnv(lists)` (`rt_doors.h:133`), so existing `.nld4` files must be re-baked.
3. **`.baas` naming, `.resources` keep-check & `Prefetch_Take` one-shot fixes:**
   - Keep `file->GetName()` = `maps/x.aasNN` (router path & `Keeping` key at `AAS.cpp:128, 179`) and store `loadedPath` separately for the time probe (`:131`).
   - When `fileTime <= 0` (`.resources`, `FileSystem.cpp:1218`), replace the broken `0 == 0` time check with a 128-B `.baas` header check (`contentHash64` + `sectionsCRC32`).
   - **One open, zero probes:** Open `.baas` directly in `AASFileManager.cpp:61-70` (never `GetFileLength`/`ReadFile(NULL)` before loading!). Remove `GetFileLength` probes at **BOTH `AAS_router.cpp:261` AND `:318`** before `ReadBlob`. In `Prefetch.cpp:327`, use metadata-only `fileSystem->LocateFile` (`Prefetch.cpp:408`) to queue `.baas` **instead of** `.aas` (and `.walk.nlw5` else `.walk.nlw4`) so 555 MB of unused `.aas` never eats `com_prefetchBudgetMB`!
   - `RemoveRouterFiles` (`AASBuild.cpp:1925`) removes `.baas`, `.nlw4`, `.nlw5`, `.nld4`, and `.nld5`.
4. **`MapGraphDirector::WorldDigest()` (`MapGraphDirector.cpp:1207-1294`):**
   - **`"cm"` guard (`:1252`):** `extensions[0]` is `"cm"` (owned by `WP-CQ6`), so probe `<file>.baas` **ONLY for `a > 0`** (`aas_types`).
   - Validate `'BAAS'`, `formatVersion == 1`, **AND `headerCRC32`** over the 128-B header before reading `LittleLong(geometryCRC)` at offset `12`; otherwise fall back to ASCII `.aas` 3rd token (`:1261-1282`).

### 2.3 `nlw5` (`oob,farb <= 13`, `iob <= 24`, `NL_FORMAT`) & Fly Bake Scope
- Bump `nl_ask.h` (`neo/libs/aasrouter/nl_ask.h` + `neo/libs/aasrouterbake/src/nl_ask.h`) and BOTH `nl_walk.h` copies (`:62, 104`) to support `meta` v4 AND v5 (`:94-95`, v5 adds `ordBytes` = `1` or `2`, `meta.size() == 24 + 52*NL` vs v4 `20 + 52*NL`):
  - Raise bit-width caps in `nl_ask.h:101` & `nl_pack.h:144` to **`oob <= 13, farb <= 13, iob <= 24`** (verified safe: `RdBits8` at `rt_pack.h:45-57` supports `<= 56` bits, max combined read in `nl_ask.h` is `<= 48`, `BitPut <= 32`) and lift `o < 255` refusals (`nl_pack.h:175, 176, 187`).
  - Widen `L{n}.paths` (`1 -> 2 B`) and patch records (`4 -> 5 B` stride) across ALL stride sites: `nl_ask.h:128, 129, 139-144, 158, 162-163, 189-190, 231, 257` (note `:126` is `hopb` hop count — do NOT touch!), `nl_pack.h:186, 194`, `nl_bake.cpp:231`, and both `nl_walk.h:62, 104`.
  - **Child-process CVar handoff (`AASBuild.cpp:2006-2031, 2142`):** Because `aasrouterbake` is launched via `system()` with no `idCVar`, pass `NL_FORMAT` (`"4"` or `"5"`) via `_putenv_s`/`setenv` (`:2007, :2018`) and select `.nlw4` vs `.nlw5` output path at `:2142`. Runtime (`AAS_router.cpp:260`, `AAS_router.h:40-44`) probes `.nlw5` then `.nlw4`.
  - **`.nld4` door layer:** Documented refusal for door areas with `Deg > 255` (`rt_doors.h:222, 232` → clean `AAS_router.cpp:55-58` stock fallback); `nld5` deferred until `dc_bake` is in-tree; fix stale `"version 2"` comment at `rt_doors.h:105`.
  - **Fly bake (`AASBuild.cpp:2071-2072, 2143`):** Explicit new bake work with its own fly level spec/time budget, gated on `file->GetSettings().allowFlyReachabilities` (`AASFile.h:254`) so walk-only AAS types (`aas48`/`aas96`) never run wasted fly bakes. Flip `aas_router` default `0 -> 1` after Gate AAS-C + `WP-AD4` Gate A4 (`OD-2`).

---

## 3. Ordered Implementation Checklist

1. Extract shared 64-bit FNV-1a into `neo/idlib/hashing/FNV64.h` (reusing `SinkX_det.cpp:1286`); zero-init `face`/`area`/`portal` in `AASFile.cpp:1061, 1165, 1253`; retain `crc = c` at `AASFile.cpp:1388-1394`; implement parsed-only `ComputeContentHash64()` + serialized `settingsHash32`.
2. Implement `0 MB` zero-copy `idAASFileLocal::NormalizeToReloadedState()`, flat `.baas` v1 `WriteBinary` / `LoadBinary` (explicit padding-free `'SETT'`/`'FACE'`/`'PORT'`/`'SPEC'`, `sectionsCRC32` + `propBakeCRC` header slots, dropping `RVOF`/`RREV` on disk and deriving reverse CSR in `< 8 ms`), and shared `WriteAASOutputs()` wired at BOTH `AASBuild.cpp:1369` and `:1455` (independent of `aas_routerBake`); wire `.baas`-first single-open loading in `AASFileManager.cpp:61-70` (keeping `GetName()` = `.aasNN` + separate `loadedPath`).
3. Update `MapGraphDirector.cpp:1207-1294` (`a > 0` `"cm"` guard + `headerCRC32` validation), `Prefetch.cpp:322-329` (`LocateFile` `.baas`-instead-of-`.aas`), remove `GetFileLength` probes at `AAS_router.cpp:261, :318`, and update `RemoveRouterFiles` (`AASBuild.cpp:1925`) to clean `.baas`/`.nlw4`/`.nlw5`/`.nld4`/`.nld5`.
4. Implement `"RTG2"` (`AASFile_router.cpp:280, 297, 300`, `rd_native.h:33-68` keeping `"RTG1"` readable and computing `rtdContentHash64` after `:54`), field-by-field `nl::Put` `"stamp"` in `nl_bake.cpp:240`, and header-hash `Keeping` check in `AAS.cpp:128-133` (replacing `fileTime <= 0`).
5. Implement `nlw5` (`oob,farb <= 13`, `iob <= 24`, meta v5 `ordBytes`, synced `nl_ask.h` + both `nl_walk.h` + `nl_pack.h` + `nl_bake.cpp`), `NL_FORMAT` env var handoff (`AASBuild.cpp:2007, 2018, 2142`), `.nlw5`-then-`.nlw4` probe (`AAS_router.cpp:260`), gated fly bake (`allowFlyReachabilities`), and fix `rt_doors.h:105` comment.
6. Add `aasDumpText` (descending `number` emission), `aasVerifyBinary`, and CVars (`aas_writeBinary`, `aas_writeText`, `aas_loadBinary`, `aas_baasVerify`, `aas_routerFormatVersion`).

---

## 4. Verification & Acceptance Gates

- **Gate AAS-B (`.baas` v1 Normalization Parity, Fuzz & Digest Precedence):**
  - `aas_writeBinary 1 aas_baasVerify 1`: **0 diffs** between `NormalizeToReloadedState()` `.baas` and fresh disk ASCII `Load()` (`0` RAM spike on `om64k`); `.baas` offset `12` equals ASCII 3rd token (`mapFile->GetGeometryCRC()`); `aasDumpText` reproduces **byte-identical** on-disk ASCII `.aas`; `MapGraphDirector::WorldDigest()` produces identical `CONTENT_DIGEST_WORLD` under (`aas_writeText 1` vs `0`) without probing `.cm.baas`; corrupt/truncated/OOB `.baas` fuzz inputs fail `headerCRC32`/section CRC and fall back cleanly; `om64k` loads `.baas` in `< 0.5 s` with `Prefetch_Take` hit rate `100%` (0 wasted `GetFileLength` drops).
- **Gate AAS-C (`contentHash64` Stamp, `runtimeFixes`, `nlw5` & `.nld4` Refusal):**
  - Stale copied `.aas` + `.resources` (`fileTime == 0`) mismatch refused; valid `.resources` accepted; `.rtd` 1-area tamper refused (via `rd_native.h` `rtdContentHash64`); `aas_runtimeFixes` flip mismatch caught cleanly.
  - `nlw5` passes all-pairs certificate on `q21`, `om32k_split_d370`, synthetic out-degree `4095` (`oob = 13`), synthetic in-degree `> 4096` (`iob > 13`), door area with degree `> 255` (clean `.nld4` refusal + stock fallback), and backward-compatible `nlw4` load!
