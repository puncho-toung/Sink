# WP-AD5: Settle-Triggered Two-Tier Dynamic Obstacle Overlay, Dynamically Sized Persistent 64u Prop Grid & `E-R77-3` Fix

**Revision 3 (2026-12-19):** Post-Restructuring Sequential Audit (Claude Opus 5.5 + Gemini Neon double-check against `join-91m` @ `b6b8836d`). Incorporates earlier Fable 5.2 (`max`) blocker R2-B7 & amendments R2-A6/A9/A11/A12 plus `Rest()`/`Activate()`/`SetOrigin()` filtered hooks (dropping `Evaluate`/`:951`/`RestoreState`/`Killed`), `IsAtRest() && time - GetRestStartTime() >= ms` dwell guard, state-based drain at `Game_local_frame.cpp:1237` (outside `ai_neighborGrid` gate), `gamestate != GAMESTATE_ACTIVE` suppression + unified `RebuildObstacleOverlay()`, concrete `TraceBounds` arch guard, `AI_locomotion.cpp`/`AI_navigation.cpp` split sync, and `OD-7` mapper-key ruling.

| Field | Value |
| :--- | :--- |
| **Phase / Lane** | Phase 1D-3 — Dynamic & Static Prop Awareness (Lifts `E-R77-3` / `Q-D2`, `HANDOFF.md` §0.6, narrows `E17`→`E20`) |
| **Dependencies** | `WP-AD4` (fixed obstacle slots, scoped cluster revs, nestable `scopedAASBatch_t`, Consult-10 `idAASRouter`); `WP-AD0` `om64k` Tier-2B probe before enabling Tier-2B on giant-cluster maps |
| **Target Files (`rbdoom-j91m`)** | `neo/d3xp/Game_local.h:82-83, 460-485`, `Game_local.cpp:1510, 1569, 1770-1771, 1804, 2142, 2154-2163, 2177, 2238`, `Game_local_frame.cpp:1237-1244`, `Game_local_world.cpp:586, 627`, `neo/d3xp/physics/Physics_RigidBody.cpp:779-785, 813-817, 1049-1054, 1260, 1588-1619`, `neo/d3xp/Entity_physics.cpp:371, 497, 664`, `neo/d3xp/Moveable.cpp:259-277, 420`, `neo/d3xp/Misc.cpp:1733`, `neo/d3xp/BrittleFracture.h:79`, `BrittleFracture.cpp:933-1003, 1093`, `neo/d3xp/ai/AI_crowd.cpp:82-191, 777-790`, `AI.h:350`, `AI.cpp:1567`, `AI_locomotion.cpp:818, 866-879, 991, 1162`, `AI_navigation.cpp:1405-1425`, `AI_pathing.cpp:424, 483-545`, `SysCvar.h:104/.cpp:159`, `neo/idlib/math/Math.h:413` |
| **Save / Wire Impact** | **Zero** (`ED4`, deterministic steady-state `RebuildObstacleOverlay()` on `InitFromSaveGame`) |
| **Proposed CVars** | `ai_dynObstacles` (`0 -> 1`), `ai_dynObsSettleMs` (`250`), `ai_dynObsBudgetPerTic` (`8`), `ai_lightPropMass` (`40.0`), `ai_heavyPropMass` (`200.0`), `ai_lightPropWalkthrough` (`0 -> 1`), `ai_avoidStaticProps` (`0 -> 1`), `ai_blockedFailSafeNoEnemy` (`0 -> 1`) |

---

## 1. Problem & Verified Baseline (`join-91m` @ `b6b8836d`)

1. **192 invisible solid props (`E-R77-3`, 11/64 imps stalled on R7.7 strip):**
   - `AI_pathing.cpp:488-491, 533-541` skips `!IsTraceModel()` and everything except `idActor`/`idMoveable`.
   - Flow-field followers (`AI_locomotion.cpp:866-879`, inside `AnimMove :818`) skip `CheckObstacleAvoidance()` and run only unclamped `WallRepulsion()` (`AI_crowd.cpp:777-790`, audit `m11`) + `Separation()` (actors only).
   - `BlockedFailSafe()` (`AI_navigation.cpp:1405-1425`, called `AI_locomotion.cpp:991, 1162`) is off unless `blockedRadius > 0` (`AI.h:350` defaults `-1`), resets on `enemy == NULL` (`AI_navigation.cpp:1411`), and `AI_BLOCKED` is read by scripts only (`AI.cpp:1567`; no C++ consumer).
2. **Exact physics rest/move semantics on `b6b8836d`:**
   - `MAX_GENTITIES = 32768` (`Game_local.h:82-83`) → `obsTrack[MAX_GENTITIES]` is **`2.0 MB`** (`64 B × 32,768`).
   - `Physics_RigidBody::Rest()` (`Physics_RigidBody.cpp:779-785`) covers all rest transitions **including `PutToRest()` for `nodrop` props** (and makes bodies inactive at `:784`, so pending-settle entries must persist in the drain queue across tics!). `Activate()` (`:813-817`) only transitions awake when `current.atRest >= 0`, and `SetOrigin()` (`:1260`) can teleport a resting body without calling `Activate()`.
   - Bound-to-master bodies (`SetMaster` `:1588-1619`, `Entity_physics.cpp:371, 497, 664`) move without waking and must be excluded; unbinding calls `Activate()` (`:1618`).
   - `idMoveable::Killed()` only swaps `brokenModel` (render model); collision/bounds stay unchanged — no `Killed()` hook is needed.

---

## 2. Concrete Design & Data Structures

### 2.1 State-Based Tic-Boundary Settle Queue (Millisecond Dwell, Never Through `idEvent`!)
Enqueue lightweight dirty-mark notifications into a deduplicated queue drained **once per tic** at **`Game_local_frame.cpp:1237`** — **strictly OUTSIDE the `if (ai_neighborGrid || ai_separation)` gate at `:1240`**, guarded by `ai_dynObstacles.GetBool() && !common->IsClient()`, and wrapped in `WP-AD4`'s `scopedAASBatch_t`:
- **Clean hook surface (ready for Phase 3 `WP-AD9` `idSinkXWorld` switchover):**
  - `NotifyObstacleSleep(idEntity* ent)`, `NotifyObstacleWake(idEntity* ent)`, `NotifyObstacleRemove(idEntity* ent)`.
  - **Suppression rule:** Drop nonexistent `restoringSaveGame`; suppress all notifications whenever `gamestate != GAMESTATE_ACTIVE` (or inside `rebuildingObstacles == true`).
  - **State-based drain:** Notifications only mark `obsTrack[entNum]` dirty; `DrainDynamicObstacleQueue()` re-reads live `IsAtRest()`, `GetBindMaster()`, `IsHidden()`, contents, and bounds — eliminating any need for a `RestoreState` (`idPush` rollback) hook!
- **Interim stock physics & entity hooks (filtered to `idMoveable` / solid non-projectile bodies so pickups/debris/projectiles never churn `obsTrack[]`):**
  - `idPhysics_RigidBody::Rest()` (`Physics_RigidBody.cpp:779-785`, rejecting outside-world `Rest()` at `:1049-1054` via `!self->IsOutsideWorld()`): calls `NotifyObstacleSleep(self)`.
  - `idPhysics_RigidBody::Activate()` (`:813-817`, ONLY when `current.atRest >= 0`): calls `NotifyObstacleWake(self)`.
  - **`idPhysics_RigidBody::SetOrigin()` (`:1260`, when `current.atRest >= 0`):** calls `NotifyObstacleWake(self)` / dirty re-check so teleported resting props leave zero ghost obstacles!
  - **Bind exclusion in `SetMaster()` (`:1588-1619`) only:** if `master && !hasMaster`, call `NotifyObstacleRemove(self)` (unbind already calls `Activate()` at `:1618`; drain also checks `self->GetBindMaster() != NULL`).
  - `idMoveable`: `Hide()` (`:259`), `BecomeNonSolid()` (`:420`), `~idMoveable()` → `NotifyObstacleRemove(this)`; `Show()` (`:270`) when `IsAtRest()` and solid → `NotifyObstacleSleep(this)`. (No `Killed()` hook needed.)
  - `idBrittleFracture` (`BrittleFracture.h:79`, `BrittleFracture.cpp:933-1003, 1093`): register intact (`!IsBroken()`) barriers with `aas_obstacle 1` during `RebuildObstacleOverlay()`, remove **only** in `Break()` (`:1093`).
- **OOP-Cap sidecar tracker (`obsTrack[MAX_GENTITIES]`, `2.0 MB`, zero fields on `idEntity`):**
  ```cpp
  // Proposed: neo/d3xp/Game_local.h (64 B * 32,768 = 2.0 MB)
  struct aiDynObstacleTrack_t {
      idBounds    registeredBounds;   // 24 B: bounds committed to Tier 2A/2B
      idBounds    cumBounds;          // 24 B: OpenMW OM05.3 cumulative AABB
      aasHandle_t aasHandle;          //  4 B: Tier-2B slot handle, or -1
      int         gridSlot;           //  4 B: index into aiPropObstacles[], or -1
      uint16      spawnGen;           //  2 B: spawn-ID generation guard
      uint8       state;              //  1 B: 0=NONE, 1=PENDING_SETTLE, 2=REGISTERED_2A, 3=REGISTERED_2B
      uint8       dirtyMask;          //  1 B: bit0=queued, bit1=removePending, bit2=wakePending
      uint32      reserved;           //  4 B: pad to 64 B
  };
  compile_time_assert( sizeof( aiDynObstacleTrack_t ) == 64 );
  ```
- **CRITICAL Millisecond Dwell Guard (`GetRestStartTime()` returns `-1` while awake!):**
  - Promote a resting prop **ONLY** when **`phys->IsAtRest() && ( gameLocal.time - phys->GetRestStartTime() >= ai_dynObsSettleMs )`** (default `250 ms` — frame-rate independent!).
  - **Persistence across tics:** Both `PENDING_SETTLE` entries (waiting for `250 ms` dwell, since `Rest()` deactivated the body at `:784`) and budget-overflowed entries MUST remain in the active pending queue across tics until promoted or woken.
- **OpenMW `OM05.3` deadband & bounded drain:** Ignore jitter within `registeredBounds.Expand(4.0f)`; wake unregisters after `> 8.0f` (`> 18.0f` Tier 2B). Drain at most `ai_dynObsBudgetPerTic` (`8`) Tier-2B + `32` Tier-2A ops/tic in ascending `entityNumber` order.

### 2.2 Three-Tier Classifier, Concrete Arch Guard & Dynamically Sized Persistent 64u OBB Prop Grid (R2-B7)
- **Three tiers (new mapper spawn keys `aas_obstacle` & `ai_obstacle_tier` `"ignore"|"crowd"|"aas"|"auto"` — tracked in `OD-7` + TrenchBroom FGD rows):**
  - **Tier 1 (Light / Ignored):** Non-solid, bound to master, steppable (`height <= 18u`), or pushable with `mass <= ai_lightPropMass [40.0]` & `size <= 40u`. Skipped in `GetObstacles` when `ai_lightPropWalkthrough 1` (gated `0 -> 1`).
  - **Tier 2A (Medium Settled Props + Solid Static Mesh Props):** Registered into the dynamically sized persistent 64u OBB prop grid (`0` AAS flushes). **Interim static-prop source (until `WP-AD8` lands):** `spawnedEntities` `idStaticEntity` (`Misc.cpp:1733`) with enabled `CONTENTS_SOLID` clip model (also handling script `Hide()`/`Show()`/`Remove()`).
  - **Tier 2B (Large Blockers / Barricades / Intact Breakable Barriers):** Non-pushable (and NOT bound to master), `mass >= ai_heavyPropMass [200.0]`, or footprint `>= 72u` → registered in Tier 2A AND Tier-2B AAS obstacle slots (`WP-AD4`; gated on `WP-AD0` `om64k` measurement for giant-cluster maps).
- **Dynamic Prop Grid Sizing (Fixes R2-B7 4,096 Overflow!):**
  - Use `idList<aiPropObstacle_t>`, `idList<aiPropCellNode_t>`, and `idList<int> aiPropGridCells` (indices only — never pointers!), sizing bucket count via **`idMath::CeilPowerOfTwo( Max( 2048, expectedProps / 2 ) )`** (`neo/idlib/math/Math.h:413`), **loop-clearing** `aiPropGridCells` to `-1` (never `memset` on `idList`), and rehashing cleanly on growth.
- **Concrete Concave Pass-Through / Arch Guard (for BOTH prop grid AND `GetObstacles`):**
  - Before stamping a solid 2D OBB over a static mesh prop, run **`gameLocal.clip.TraceBounds`** along **both horizontal axes** through the prop's interior at `floorZ + stepHeight` (`agentWidth × agentHeight` corridor). If an unobstructed pass-through corridor exists (hollow arch/doorframe), skip 2D convex stamping unless `aas_obstacle 1` explicitly forces solid!
- **Slot Ordering in `GetObstacles` (`AI_pathing.cpp:424, 483-545`):** Append static props **AFTER** actors so static props never steal `maxDynamic` actor-avoidance slots.
- **Actor Neighbour Grid (`BuildNeighborGrid`, `AI_crowd.cpp:97, 107`):** Already keeps dormant actors — preserve verbatim!
- **Flow-Field `PropRepulsion` + Clamped `WallRepulsion` (`AI_locomotion.cpp:866-879`, `AI_crowd.cpp:777-790`):**
  - Clamp both `WallRepulsion` (audit `m11`) and `PropRepulsion` push vectors `<= 1.0f`. `PropRepulsion` computes exact 2D OBB closest point + deterministic anti-stall tangential slide (`cross(dir, propCenter - p)`, tie broken by `(entityNumber & 1) ? +1 : -1`).
- **Non-Enemy Stall Escape (`E-R77-3`, `AI_navigation.cpp:1405-1425`, `AI_locomotion.cpp:868`):**
  - When `ai_blockedFailSafeNoEnemy 1`: (a) compute effective radius `blockedRadius < 0 ? 16.0f : blockedRadius` (`AI_navigation.cpp:1407`), (b) **skip the `enemy == NULL` reset at `AI_navigation.cpp:1411`** during active move commands, (c) set a C++ stall flag read at **`AI_locomotion.cpp:868`** to force full `CheckObstacleAvoidance()` OBB detour for stalled flow followers, and (d) audit patrol/cutscene scripts before flipping default `0 -> 1`.

### 2.3 Zero-Save Steady-State Lifecycle (`RebuildObstacleOverlay()`, `ED4`)
Zero bytes written to `SaveGame`. Suppress notifications whenever `gamestate != GAMESTATE_ACTIVE` or `rebuildingObstacles == true`. Run one unified `RebuildObstacleOverlay()` (wrapped in `scopedAASBatch_t`, clearing `aiPropGrid` + `RemoveAllAASObstacles()`, registering static props + resting unbound solid `idMoveable`s + intact `idBrittleFracture` barriers) at:
1. **New map:** after `worldStore.FinishMapActivation()` (`Game_local.cpp:1770-1771`);
2. **Map restart:** at `Game_local.cpp:1510`;
3. **Save load (`InitFromSaveGame`):** after WP-A4 restore loop (`Game_local.cpp:2154-2163`).
Clear cleanly in `MapShutdown()` (`Game_local.cpp:2238`).

---

## 3. Ordered Implementation Checklist

1. Add `obsTrack[MAX_GENTITIES]` (`2.0 MB`, `spawnGen`), dynamically sized `aiPropObstacles`/`aiPropCellNodes`/`aiPropGridCells` (`idMath::CeilPowerOfTwo`, loop-clear, rehash on growth), and `RegisterStaticPropRow` (with interim `idStaticEntity` source) on `idGameLocal` + `AI_crowd.cpp`.
2. Add filtered `Rest()` (`:779-785`, `!IsOutsideWorld()`), `Activate()` (`:813-817`, `atRest >= 0`), `SetOrigin()` (`:1260`, `atRest >= 0`), and `SetMaster()` (`:1588-1619`) hooks in `Physics_RigidBody.cpp`; `Hide()`/`Show()`/`BecomeNonSolid()`/`~idMoveable()` in `Moveable.cpp`; `Break()` (`:1093`) in `BrittleFracture.cpp`; `Hide()`/`Show()`/`Remove()` on interim `idStaticEntity`.
3. Implement state-based `DrainDynamicObstacleQueue()` at **`Game_local_frame.cpp:1237`** (outside `:1240` gate, `scopedAASBatch_t`) with `IsAtRest() && time - GetRestStartTime() >= ai_dynObsSettleMs`, persistent pending/overflow queue, OpenMW deadband, 3-tier classifier, and `TraceBounds` arch guard.
4. Clamp `WallRepulsion` (`AI_crowd.cpp:777-790`), add `idAI::PropRepulsion` (`AI_locomotion.cpp:866-879`), add `ai_avoidStaticProps` / `ai_lightPropWalkthrough` (`0 -> 1` gated, static props added after actors in `AI_pathing.cpp:424, 483-545`), and implement `ai_blockedFailSafeNoEnemy` (`AI_navigation.cpp:1407, 1411` + `AI_locomotion.cpp:868` C++ stall flag).
5. Implement unified `RebuildObstacleOverlay()` across new map (`:1770-1771`), restart (`:1510`), save load (`:2163`), and clear in `MapShutdown()` (`:2238`), plus `OD-7` FGD/def entries for `aas_obstacle` & `ai_obstacle_tier`.

---

## 4. Verification & Acceptance Gates

- **Gate B1 (Sleep/Wake, Teleport, Bound Exclusion & `brokenModel` Gate):** Drop 20 crates + 20 barrels + 10 cans + 1 mover-bound crate + 1 `brokenModel` crate + 1 `SetOrigin`-teleported resting crate: cans stay Tier 1, barrels register Tier 2A after `250 ms`, heavy barricade registers Tier 2B, bound & teleported crates leave zero ghost walls, `brokenModel` crate **stays registered with the same bounds**, kicking a barrel removes its grid slot cleanly.
- **Gate B2 (`E-R77-3` Playability & Scale Gate):** (a) R7.7 192-prop strip with `ai_avoidStaticProps 1 ai_flowField 1`: **0/64 imps stalled** (down from 11/64). (b) 10,000-prop stress map: dynamic prop grid resizes/rehashes cleanly with **0 dropped props** (proving R2-B7 fixed), and `TraceBounds` arch guard keeps arches/doorframes passable.
- **Gate B3 (Steady-State Save/Load Parity `ED4`):** Let all dynamic props settle past `250 ms` dwell with empty drain backlog, quicksave + quickload (and `MapRestart`): 100% match in committed Tier 2A/2B registrations and intact fracture barriers with unchanged `BUILD_NUMBER`.
