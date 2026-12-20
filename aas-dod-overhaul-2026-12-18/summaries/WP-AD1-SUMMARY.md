# WP-AD1 Verification & Benchmark Summary

- **Branch:** `aas-dod-ad1` (off `aas-dod-ad0` @ `e6d430c1`, uncommitted) in `W:\NecroGame\claudespace\rbdoom-ad0`
- **Build dir:** `W:\NecroGame\claudespace\build-win-ad0` (Release x64; `RBDoom3BFG.exe`, `rbdmap.exe`, `aasrouterbake.exe`, 0 warnings in modified files)
- **Modified files (6):** `neo/d3xp/gamesys/Event.h`, `Event.cpp`, `Class.h`, `Class.cpp`, `SysCvar.h`, `SysCvar.cpp`
- **Raw logs:** `W:\sandbox\temp\ad1-gates\`

---

## Gate AD1-1 — Exact Dispatch & Lifecycle Parity (`g_eventHeap 1 g_eventHeapVerify 1`)

Full `O(Q)` structural audit (`VerifyHeapStructure` covering min-heap property, `heapPos` back-pointers, `inFastHeap`, `time` parity, doubly-linked owner chain symmetry, and shadow list counts) plus per-dispatch head check, `CancelEvents` deferred verify check, and `Save`/`Restore` element-by-element order check:

- **`s2b0d400/cE0N0` (`gate1a_s2b0_r77.log`):**
  - First-map `GAMESTATE_NOMAP` load latched `heapMode 1 verify 1` via `ResetMapStats`.
  - `eventStorm 2000 300`, `eventStorm 500 200 fast`, `eventChain 200`, `eventChain 100 fast` (both slow & fast chains served cleanly at `958 ms`), `testSpawnFill 8000`.
  - `testSaveRoundTrip`: **`PASS: 0 trace mismatches, 0 byte differences outside the allowlist; entities 8000 before, 8000 and 8000 after the loads`**.
  - Mid-map `set g_eventHeap 0`: logged notice (`g_eventHeap / g_eventHeapVerify change will take effect when event queues are empty at next map boundary`) and kept `heapMode 1 verify 1`.
- **Map transition -> `r77/om64k_strip_d200` (`gate1a_s2b0_r77.log`):**
  - `CancelQueuedEvents` drained cleanly, active monsters + `eventStorm 1000 100` + `eventStorm 300 100 fast`.
  - `testSaveRoundTrip`: **`PASS: 0 trace mismatches, 0 byte differences outside the allowlist; entities 2417 before, 2417 and 2417 after the loads`**.
- **`openmap/om32k_split_d740` (`gate1b_om32k.log`, 15,933 entities off-post):**
  - `testSaveRoundTrip`: **`PASS: 0 trace mismatches, 0 byte differences outside the allowlist; entities 15933 before, 15933 and 15933 after the loads`** (`25,645,099` B uncompressed).
- **Result:** **PASS** (`0` verify mismatches, `0` detached/leaked events, `0` crashes).

---

## Gate AD1-2 — Bit-Identical Savegames (`g_eventHeap 0` vs `1`)

- **`s2b0d400/cE0N0` (500 slow + 200 fast pending events):**
  - Uncompressed save size: `2,487,322` B (`9,348` scopes, `474,353` entries) — **exact match** (`h0` vs `h1`).
  - `gamedata.strings` (`91,705` B) & `game.details` (`210` B): **100% SHA-256 match**.
  - `testSaveTraceCompare`: **`PASS: 0 classes differ`** (`<events>` scope identical).
  - `testSaveRoundTrip`: **PASS** in both `h0` and `h1`.
- **`r77/om64k_strip_d200` (active AI + 300 slow + 150 fast pending events):**
  - Uncompressed save size: `4,756,944` B (`28,491` scopes, `913,735` entries) — **exact match** (`h0` vs `h1`).
  - `gamedata.strings` (`170,080` B) & `game.details` (`216` B): **100% SHA-256 match**.
  - `testSaveTraceCompare`: **`PASS: 0 classes differ`**.
  - `testSaveRoundTrip`: **PASS** in both `h0` and `h1`.
- **Save version (`BUILD_NUMBER`):** `0` changes.
- **Result:** **PASS**.

---

## Gate AD1-3 — Measured Speedup (`g_eventCensus 1`, `g_eventHeapVerify 0`)

| Fixture / Workload | Metric | `g_eventHeap 0` (Stock) | `g_eventHeap 1` (WP-AD1) | Reduction / Speedup |
|---|---|---:|---:|---:|
| `openmap/om32k_split_d740` (15,933 ents) | `scheduleWalkSteps` (`max/call`) | 8,522,277 (`max 4,128`) | **4,149 (`max 2`)** | **-99.95%** (`max 2 <= 14`) |
| `openmap/om32k_split_d740` (15,933 ents) | `cancelWalkSteps` (1,170 calls, 99.9% zeroPend) | 4,757,829 | **1** | **-99.99998%** (`> 95%` gate) |
| `openmap/om32k_split_d740` (15,933 ents) | `walkSteps/s` | 11,908,027 / s | **3,889 / s** | **3,062x fewer steps/s** |
| `s2b0d400` + `testSpawnFill 12000` | `eventStorm 8000 5000` (slow) | 135,345 us | **581 us** | **233.0x faster** |
| `s2b0d400` + `testSpawnFill 12000` | `eventStorm 2000 5000 fast` (fast) | 6,170 us | **147 us** | **42.0x faster** |
| `s2b0d400` + `testSpawnFill 12000` | `scheduleWalkSteps` (`max/call`) | 34,018,241 (`max 7,999`) | **10,219 (`max 1`)** | **-99.97%** (`max 1 <= 14`) |
| `s2b0d400` + `testSpawnFill 12000` | `cancelWalkSteps` (256 calls, 99.6% zeroPend) | 51,895 | **1** | **-99.998%** |
| Default-CVar smoke (`g_eventHeap` flipped to `1`) | `eventStorm 500 200` (slow) | 338 us (`heapMode 0`) | **32 us (`heapMode 1`)** | **10.6x faster** |

---

## Default Flip & Fallback Smoke Check
- Flipped `g_eventHeap` default `"0" -> "1"` in `neo/d3xp/gamesys/SysCvar.cpp`.
- `smoke_default.log` (no CLI flags): latched `heapMode 1 verify 0` on first map load (`EXITCODE=0`).
- `smoke_fallback.log` (`set g_eventHeap 0`): latched `heapMode 0 verify 0` cleanly (`EXITCODE=0`).
