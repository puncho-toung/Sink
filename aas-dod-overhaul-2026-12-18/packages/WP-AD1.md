# WP-AD1: Event Queue Binary Min-Heap & `idClass` Intrusive Per-Object Chain (DoD #3)

**Revision 3 (2026-12-19):** Post-Restructuring Sequential Audit (Claude Opus 5.5 + Gemini Carbon double-check against `join-91m` @ `b6b8836d`). Incorporates earlier Fable 5.2 (`max`) blocker R1-B3 & amendment R1-A5 plus `.bss`-zero boot-crash prevention, `ResetMapStats` first-map latching (`GAMESTATE_NOMAP` fix), `friend class idEvent` + copy-assignment safety, `32 KB` `Save()` sort buffer, `HeapRemoveAt` sift-up/down fix, and `Restore()` verify-mode & NULL-`ReadObject` guards.

| Field | Value |
| :--- | :--- |
| **Phase / Lane** | Phase 1A — Event System (Self-contained, 0 file overlap with Renderer/AAS) |
| **Dependencies** | `WP-AD0` (`g_eventCensus` baseline) |
| **Target Files (`rbdoom-j91m`)** | `neo/d3xp/gamesys/Event.h:56-57, 101-152`, `neo/d3xp/gamesys/Event.cpp:287-290, 515-639, 646-879, 886-935, 1010-1204, 1211-1411`, `neo/d3xp/gamesys/Class.h:278-286`, `neo/d3xp/gamesys/Class.cpp:374`, `neo/d3xp/gamesys/SysCvar.h/.cpp` (verified callers in `Game_local.cpp:1261, 1629, 2139, 2179, 2274`, `Game_local_frame.cpp:1320, 1324`, `Game_local_spawn.cpp:2145, 2147`, `Game_network.cpp:2053, 2099`, `Mover.cpp:2479-2482`, `Mover_binary.cpp:756, 928, 2328-2336`, `Player_weapon.cpp:1768`, `Entity_network.cpp:471`, `AI_events.cpp:2408`, `AI.cpp:827`) |
| **Save / Wire Impact** | **Zero** (`0` `BUILD_NUMBER` bump; bit-identical `idEvent::Save` byte stream when queues start empty on `Restore`) |
| **Proposed CVars** | `g_eventHeap` (`0 -> 1`, latched ONLY when both queues are empty), `g_eventHeapVerify` (`0`, latched together with `heapModeActive`) |

---

## 1. Problem & Verified Baseline (`join-91m` @ `b6b8836d`)

1. **Pool & dual queues with distinct time bases:** `MAX_EVENTS = 16384` (`EVENT_POOL_BITS = 14`, `Event.h:56-57`). Two doubly linked queues exist:
   - `FastEventQueue`: scheduled at `gameLocal.time + delay` (`Event.cpp:529`), serviced against `gameLocal.fast.time` (`:790`, called in `Game_local_frame.cpp:1324`, `Game_local_spawn.cpp:2147`, `Game_network.cpp:2099`).
   - `EventQueue` (slow): scheduled at `gameLocal.slow.time + delay` (`Event.cpp:554`), serviced against `gameLocal.time` (`:669`, called in `Game_local.cpp:1629` `MapPopulate`, `Game_local_frame.cpp:1320`, `Game_local_spawn.cpp:2145`, `Game_network.cpp:2053` `ClientRunFrame`).
2. **`Schedule()` (`Event.cpp:515-571`):** Linearly scans from head with `while ((event != NULL) && (this->time >= event->time))` (`O(Q)`), enforcing **strict FIFO** among equal-timestamp events.
3. **`CancelEvents()` quadratic bomb (`Event.cpp:578-611`, `Class.cpp:374`):** Walks 100% of both queues on every call (explicit sites across `Mover.cpp:2479-2482`, `Mover_binary.cpp:756, 928, 2328-2336`, `Player_weapon.cpp:1768`, `Entity_network.cpp:471`, `AI_events.cpp:2408`, `AI.cpp:827`, `Sound.cpp`, `Projectile.cpp`, `Script_Thread.cpp`, `Item.cpp`, etc.) **AND unconditionally inside `idClass::~idClass()` (`Class.cpp:374`)** where >95% of destroyed objects have 0 pending events.
4. **CRITICAL live walkers that must be ported (R1-B3):**
   - `idEvent::ResetMapStats` (`Event.cpp:1044-1056`, called at `Game_local.cpp:1261` and `:2179` right after `idEvent::Restore` at `:2139`) frees every pool slot with `eventdef != NULL && !eventNode.InList()`! Leaving `eventNode` unmaintained in heap mode **destroys every restored event**, causing `ServiceEvents` (`:677-678`) to dereference NULL `eventdef`.
   - `idEvent::CancelQueuedEvents` (`Event.cpp:1010-1022`, called at `Game_local.cpp:2274`) drains via `EventQueue.Next()` while owners are still alive — must port to drain both heaps and clear every live owner's `firstScheduledEvent`.
   - `idEvent::ListEvents` (`Event.cpp:1064`, note: not `ListEvents_f`) and `idEvent::Alloc` diagnostic reporting also inspect queue lists.

---

## 2. Concrete Design & Data Structures

**Why Binary Min-Heap `(time, uint64 seq)` beats a Timing Wheel:** Strict FIFO tie-breaking is guaranteed (`(a.time < b.time) || (a.time == b.time && a.seq < b.seq)`), no cascade stalls, handles negative/past and multi-hour delays identically, `<= 14` array compares (`< 40 ns`), and `Save()` sorts `Q` live indices by `(time, seq)` for a **100% bit-identical `.save` stream** (`0` `BUILD_NUMBER` bump).

```cpp
// Proposed: private inside neo/d3xp/gamesys/Event.cpp (keep out of Event.h!)
static constexpr uint16 EVENT_SLOT_NONE = 0xFFFF;
compile_time_assert( MAX_EVENTS < 0xFFFF );

struct eventHeapNode_t {            // 16 B exact (4 nodes per 64 B cache line)
    int32   time;                   // execution timestamp (exact stock time base per queue!)
    uint16  poolIdx;                // 0 .. MAX_EVENTS - 1 index into EventPool[]
    uint16  pad;                    // reserved (queueId dropped — slowHeap vs fastHeap is implicit!)
    uint64  seq;                    // monotonic global schedule counter (never reset; uint64 never wraps)
};
compile_time_assert( sizeof( eventHeapNode_t ) == 16 );
// Two heaps: slowHeap[MAX_EVENTS] + fastHeap[MAX_EVENTS] = 512 KB total (2 * 16,384 * 16 B).
```

- **Minimal derived fields on `idEvent` (`Event.h:101-152`, packed after `time` for `+8 B` growth -> `80 B` total):**
  - **CRITICAL boot-crash fix:** Default-member-initialize all four fields on `idEvent` so `.bss`-zeroed `EventPool[MAX_EVENTS]` NEVER starts with `heapPos == 0 >= 0` (which would crash on the very first `ClearEventList()`):
    - `int32  heapPos = -1;` (packed in the 4-B padding gap after `time`; `-1` when unscheduled)
    - `uint16 nextObjEvent = EVENT_SLOT_NONE;`
    - `uint16 prevObjEvent = EVENT_SLOT_NONE;`
    - `uint8  inFastHeap = 0;` (`0` = slowHeap, `1` = fastHeap — selects which heap array `heapPos` indexes during `CancelEvents` / `Free`)
  - Keep existing `idLinkList<idEvent> eventNode` dual-maintained **only** when `!heapModeActive` or `heapVerifyActive`.
- **Derived intrusive head on `idClass` (`Class.h:278-286`):**
  - Add `friend class idEvent;` to `idClass` (so `idEvent` accesses private intrusive chain head directly without exposing it).
  - Add `mutable uint16 firstScheduledEvent = EVENT_SLOT_NONE;` (initialized in `idClass()`, in a new `idClass(const idClass&)` copy constructor, **AND** define `idClass& operator=(const idClass&) { return *this; }` so copy-assigning an `idClass` never overwrites an object's live event chain head! Never serialized.)
- **Latched mode (`bool heapModeActive`, `bool heapVerifyActive`):**
  - `g_eventHeap` and `g_eventHeapVerify` MUST NOT switch live mid-map. Introduce `LatchHeapModeIfEmpty()` which latches BOTH `heapModeActive = g_eventHeap.GetBool()` AND `heapVerifyActive = heapModeActive && g_eventHeapVerify.GetBool()` whenever both queues are empty.
  - Call `LatchHeapModeIfEmpty()` in `ClearEventList()`, `CancelQueuedEvents()`, **AND `ResetMapStats()` (`Event.cpp:1056`)** — covering the first-map `GAMESTATE_NOMAP` load where `MapShutdown()` is skipped!
- **Exact out-of-line `IsScheduled()` helper:**
  - Declare `bool IsScheduled() const;` on `idEvent` and define it **out-of-line in `Event.cpp`** (where `heapModeActive` is visible):
    `bool idEvent::IsScheduled() const { return heapModeActive ? ( heapPos >= 0 ) : ( eventdef != NULL && eventNode.InList() ); }`
  - Used by `ResetMapStats` (`Event.cpp:1044-1047`), `Alloc` diagnostics, and debug asserts.

---

## 3. Ordered Implementation Checklist

1. Add `friend class idEvent;`, `mutable uint16 firstScheduledEvent = EVENT_SLOT_NONE;`, copy constructor `idClass(const idClass&)`, and copy-assignment operator `idClass& operator=(const idClass&) { return *this; }` on `idClass` (`Class.h:278-286`); assert `firstScheduledEvent == EVENT_SLOT_NONE` after `CancelEvents(this)` in `Class.cpp:374`.
2. Add private `eventHeapNode_t`, `slowHeap[MAX_EVENTS]`, `fastHeap[MAX_EVENTS]` (`512 KB`), `slowHeapCount`, `fastHeapCount`, monotonic `uint64 nextScheduleSeq` (never reset), `bool heapModeActive`, `bool heapVerifyActive`, `LatchHeapModeIfEmpty()`, and `HeapLess`/`HeapPush`/`HeapRemoveAt`/`HeapPop` in `Event.cpp`.
   - In **`HeapRemoveAt(heap, count, idx)`**: set `EventPool[heap[idx].poolIdx].heapPos = -1` **BEFORE** decrementing `--count`; if `idx < count`, move `heap[count]` into `heap[idx]`, update its `heapPos = idx`, and **sift-up OR sift-down** as needed!
3. Add default-member-initialized `heapPos = -1`, `nextObjEvent = EVENT_SLOT_NONE`, `prevObjEvent = EVENT_SLOT_NONE`, `inFastHeap = 0`, and out-of-line `IsScheduled()` to `idEvent` (`Event.h:101-152`, `80 B` total). In `idEvent::Free()`: if `heapPos >= 0`, remove from heap & owner chain first; **NEVER read `object` when `heapPos < 0`**.
4. Wire `g_eventHeap` and `g_eventHeapVerify` (`CVAR_GAME | CVAR_BOOL`); call `LatchHeapModeIfEmpty()` in `Init` (`:886-935`), `ClearEventList` (`:618-639`), `CancelQueuedEvents` (`:1010-1022`), and `ResetMapStats` (`:1056`).
5. Implement `Schedule()` (`:515-571`) preserving exact stock time bases (`gameLocal.time + delay` for `FastEventQueue` `:529`; `gameLocal.slow.time + delay` for `EventQueue` `:554`), pushing to heap + `AttachToObject(object, poolIdx)`. Under `heapVerifyActive`, also insert into stock linked list and assert `heap[0]` matches linked-list head on every pop.
6. Implement `CancelEvents(obj, evdef)` (`:578-611`): return in **`O(1)`** when `obj->firstScheduledEvent == EVENT_SLOT_NONE`; else walk `obj`'s intrusive chain only, detaching and calling `HeapRemoveAt(ev->heapPos)`.
7. Implement `ServiceEvents` (`:646`, comparing `gameLocal.time` `:669`) and `ServiceFastEvents` (`:790`, comparing `gameLocal.fast.time`): `HeapPop` + `DetachFromObject` + `heapPos = -1` **before** `ProcessEventArgPtr` (matching stock re-entrancy!).
8. **Port ALL auxiliary queue walkers (R1-B3):**
   - `idEvent::ResetMapStats` (`:1044-1056`): replace `!eventNode.InList()` with `!ev->IsScheduled()`, and call `LatchHeapModeIfEmpty()`.
   - `idEvent::CancelQueuedEvents` (`:1010-1022`, called at `Game_local.cpp:2274`): drain `slowHeap` + `fastHeap`, detaching `firstScheduledEvent` on every still-alive owner before freeing, then call `LatchHeapModeIfEmpty()`.
   - `idEvent::ClearEventList` (`:618-639`): call `if ( initialized ) { CancelQueuedEvents(); }` + `FastEventQueue.Clear()`, clear remaining counts, and call `LatchHeapModeIfEmpty()`.
   - `idEvent::ListEvents` (`:1064`) and `idEvent::Alloc` overflow diagnostic message: iterate heaps when `heapModeActive`.
9. Implement `idEvent::Save()` (`:1094-1204`) and `idEvent::Restore()` (`:1211-1411`):
   - `Save()`: use a `static` or `idScratchScope` `uint16 order[MAX_EVENTS]` (`32 KB`, **NEVER** a `256 KB` stack buffer!) to sort `slowHeap[0..slowHeapCount-1]` and `fastHeap[0..fastHeapCount-1]` indices by `(time, seq)` and emit the exact stock streams (**100% bit-identical** when queues start empty on restore).
   - `Restore()`: **refuse NULL `ReadObject` (`Event.cpp:1257, :1383`) before `Take()`**; log/assert empty pre-existing queues at `Restore` entry (qualifying the bit-identical save claim); do NOT reset `nextScheduleSeq`; push each restored event via `HeapPush` with `++nextScheduleSeq` + `AttachToObject`, **AND when `heapVerifyActive == true`, ALSO `AddToEnd` into `EventQueue`/`FastEventQueue`** so verify mode stays in sync after save load!

---

## 4. Pitfalls & Edge Cases

- **`.bss` zero-init boot trap:** Because `EventPool` is a static global array, failing to default-member-initialize `heapPos = -1` causes `ClearEventList()` at startup to dereference NULL `object` on `heapPos == 0`.
- **Never forget `ResetMapStats` (`Game_local.cpp:1261, 2179`):** Runs immediately after `idEvent::Restore` (`:2139`) and on first-map load (`GAMESTATE_NOMAP`); using out-of-line `IsScheduled()` prevents freeing restored events, and calling `LatchHeapModeIfEmpty()` ensures `g_eventHeap 1` latches on the very first map load.
- **Do not guard `object == NULL` blindly in `Schedule`:** Stock assumes `object != NULL` (`Event.cpp:533, 731`); assert `object != NULL` in debug, while `Restore` explicitly refuses NULL `ReadObject` (`:1257, :1383`) before `Take()`.
- **Re-entrancy in `ServiceEvents`:** Always pop, detach from `object`, and set `heapPos = -1` before invoking `ProcessEventArgPtr`.
- **`g_eventHeap` / `g_eventHeapVerify` mid-map toggle:** Changing either CVar mid-map logs `"g_eventHeap change will take effect when event queues are empty"` and leaves both latched flags unchanged until `LatchHeapModeIfEmpty()` runs.

---

## 5. Verification & Acceptance Gates

- **Gate AD1-1 (Exact Dispatch & Lifecycle Parity):** Run stock campaign + `benchmark_combat` (166 imps) + `testSpawnFill` (16k entities) + `MapPopulate` (`Game_local.cpp:1629`) + `ClientRunFrame` (`Game_network.cpp:2053, 2099`) + map change (`CancelQueuedEvents`) + save/load (`Restore` → `ResetMapStats`) with `g_eventHeap 1 g_eventHeapVerify 1`: **0 mismatches** in `(time, object, eventdef)` dispatch, **0 crashed/freed restored events**, **0 leaked nodes** on `~idClass()`.
- **Gate AD1-2 (Bit-Identical Savegames):** `testSaveRoundTrip` + `testSaveTraceCompare` comparing `.save` files under `g_eventHeap 0` vs `1` (with empty pre-existing queues on restore): **byte-for-byte identical `.save` files**, `0` `BUILD_NUMBER` change.
- **Gate AD1-3 (Measured Speedup):** `g_eventCensus` on `testSpawnFill` + 500-speaker ambient map confirms `cancelWalkSteps` drops `> 95%` and `scheduleWalkSteps <= 14`.
