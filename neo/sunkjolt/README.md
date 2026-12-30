# sunkJolt (SJ0–SJ5) · Deterministic Jolt Physics, Destruction, Fluids & Ragdolls

`sunkJolt` integrates a deterministic, patched Jolt Physics 5.6.1 simulation (`SJ0`–`SJ5`) into RBDOOM-3-BFG (`Core1.0`). At map load, the engine builds one immutable static Jolt body from the finalized native world collision model (`model 0`), and mirrors eligible entity clip models, breakable compound geometries, ragdoll articulated figures, and water buoyancy probes into the map-local Jolt world.

## Default Cutover (`D14`), Rollback & Multiplayer

- **`sj_rigidBodies` defaults to `"1"`:** Eligible moveables, destructible dynamic vessels (`idFuncDestruct`), fluid containers (`idFluidContainer`), and articulated ragdolls (`sj_ragdolls "1"`) simulate in `sunkJolt` out of the box. Setting `+set sj_rigidBodies 0` cleanly rolls back to legacy `idPhysics_RigidBody` and `idPhysics_AF`.
- **Single-player and host-authoritative co-op/multiplayer:** The simulation registry and Jolt world run in single-player and on host/listen/dedicated servers (`!common->IsClient()`). Clients receive host-authoritative rigid bodies, `idFluidContainer` fill/slosh/shatter state, `idAFEntity_Base` (`env_ragdoll_*`, `idAFEntity_Generic`, `idAFEntity_WithAttachedHead`, `idAFEntity_Gibbable`) active/inactive state, and `idPhysics_SJRagdoll` / `idPhysics_AF` poses via `M2-D` snapshots (`WriteToSnapshot` / `ReadFromSnapshot` / `ClientThink`), while `16 u` world fluid grid tiles remain host-local (`FL5` online fluid deltas are deferred to `SJ6`).
- **Map capacity & concurrency:** `sj_threads` defaults to `"4"` (1 caller + 3 worker threads) and `sj_maxBodies` defaults to `"16384"` (configurable from `4096` to `32768` at map load).

## `SJ1–SJ3` Core Deterministic Solver & HL2/Halo Gameplay Feel

- **Patched deterministic Jolt (`jolt_patches/` `0001`–`0006` + `SJ_Lcp`):**
  - Opt-in deterministic contact solver (`PhysicsSettings::mSJEnabled`) running at a 120 Hz internal solver cadence (two substeps per 60 Hz outer tick).
  - Exact double-precision normal Gram LCP (`SJ_Lcp`) for unsplit contact-only islands with `<= 64` normal points, falling back cleanly to Jolt's iterative/split solver for larger islands, multi-mover wedges, and jointed islands.
  - Halo-style sleep braking (`mSleepProfile = 0`) with 0.5 s low-motion dwell braking, supported-manifold tracking, world-space friction impulse caching, relative-motion linear CCD (`mSJMapRigids`), one-sided sheet front/back recovery (`SJ_Sheets.inl`), and rounded-seam repair (`SJ_RoundedSeams.inl`).
- **Native `idPhysics_Player` bridge (`Physics_SJPlayer.cpp`):**
  - `SJ_QueueActorPush` (`PushMotorConstraint` horizontal/upward pushing with mass-aware resistance, optional off-center horizontal pivot `hasPushPoint`/`pushPoint` with 16-step stack velocity override, and sprint barge impulse), prop riding on moving `SJ_RIGID` supports (with `groundSupportSerial` rising-support headroom exemption and `team` exclusion), directional mover-crush backstop DFS across substeps, sleep-guarded standing weight (`SJ_QueueActorWeight`), and safe depenetration.
- **Weighted `idGrabber` carry servo:** `SJ_SetCarryDrive` / `SJ_CanLiftRigid` couple COM-matched carry target pose, carrier velocity feedforward, carrier mass, `sj_playerStrengthMod`, gravity-priority `2·g·m` spherical force clamping, spin limits, wall/ceiling/floor contact share falloff, and rate-invariant exponential damping without destabilizing stacks.
- **Swept light debris (`M4-B` / `Physics_SJLight.cpp`), exact-arc grenades & unified weapon impulses (`Physics_WeaponImpulse.cpp`):** Light debris `< 512 u^3` steps outside Jolt via swept `idClip` queries (`0` entity slots, `0` Jolt solver cost), while weapon/blast impulses unify impulse resolution, rigid caps, ragdoll wake/distribution, and `RadiusPush` deduplication.

## `SJ4-A` Breakable Containment (`Destructible.*`, `DestructCooker.*`)

- **`SJ_CompoundCollider`:** Backed by Jolt `MutableCompoundShape` with 128-bit (`compoundMaskLo` / `compoundMaskHi`) active part masks and per-part `SubShapeID` attribution (`selfPartId` / `otherPartId` in contacts and `SJ_ColliderRay`).
- **Compile-time fracture (`DestructCooker` + `UBC1` `'BPRC'` `'DSTR'`):** `dmap` / `ProcCooker` prebakes Voronoi and brush-piece fracture hulls, piece masses, neighbor adjacency, and seal flags into the optional `'DSTR'` section of `UBC1` `'BPRC'` v2 containers.
- **Two-tier debris & same-tick unsealing:**
  - `idFuncDestruct` walls (`supported` or `all` break modes) and dynamic vessels detach fractured pieces with minimum-damage (`DQ5`) and support-connectivity checks.
  - Heavy pieces (`>= 512 u^3`) spawn as `idDestructPiece` rigid entities (`DQ6`); small fragments (`< 512 u^3`) spawn as `M4-B` swept light shards (`0` entity slots).
  - Breaking sealed faces updates `FluidAperture` state on the same tick, immediately unsealing held liquids to spill into the world.

## `SJ4-B` Interactive Layered Liquids, Reactions & Buoyancy (`Fluid*.*`)

- **16 u sparse tile-page height field (`FluidGrid.*`):**
  - Five simulated liquid elements (`water`, `slime`, `blood`, `oil`, `lava`) across up to `4` spans per column in `16 x 16` (`256 u x 256 u`) sparse tiles.
  - Hard `64,000` active cell cap (`SJ_FLUID_MAX_ACTIVE_CELLS`), `0 ms` cost for sleeping/quiescent lakes, and exact `int64_t` volume conservation in quantized units (`1 Q = 1/16 u^3`, `4096 Q` per 1 u depth in a 16 u x 16 u cell).
  - Persistent `(bodyId, bodyGen)` connected water-body tracking and heavy-prop (`>= 141 lb`, `> 16 u` X/Y footprint) damming faces.
- **Elemental reactions, fire & ceiling gas (`FluidReactions.*`, `DeclElement.*`):**
  - Validated `DECL_ELEMENT` / `DECL_REACTION` schemas driving oil surface fire, `20 min` persistent scorch marks (`SJ_FLUID_SCORCH_DURATION_MS`), `4x` scalding steam on water douse, electrical shock across conductive fluids (`water`, `slime`, `blood`), reach-8 blood pooling, and ceiling gas clouds (`smoke`, `steam`, `toxic`).
- **Jolt polyhedral buoyancy & gameplay queries:**
  - `SJ_SetFluidQueryCallback` / `SJ_SetFluidQueryStamp` connect Jolt's `Body::GetSubmergedVolume` / added-mass buoyancy, unified hollow-vessel cavity displacement (`hasBuoyancyHull`, open-top rim swamping, internal liquid volume), `wetFraction` / wet-centroid support, pure Archimedes righting torque, anisotropic shape-projected linear/angular water drag, external-load-guarded float sleep, and `SJ5` ragdoll buoyancy & river current drift directly to the 16 u fluid grid.
  - `idClip` `Contents` / `FQ24` hitscan water stopping / `FL4-A2` dynamic AAS depth veto integrate seamlessly, with `UnifiedRenderer0.92` `refract`, media, FX, and 60 s PBR wetness visuals (`FluidVisuals.*`).

## `SJ4-C` Handheld Container Slosh, Spill & Fill (`FluidContainer.h`, `FluidContainer.cpp`)

- **`idFluidContainer` (`func_fluid_container` / `moveable_fluid_container`):**
  - Hollow 5-part `SJ_CompoundCollider` Jolt body (1 bottom plate + 4 perimeter walls of `1.5 u` thickness).
  - Sub-stepped (`<= 4`) +-85 deg clamped 2-DOF damped spherical pendulum slosh model.
  - Hysteresis-guarded (`0.25 lb`) dynamic mass, center of mass, and inertia updates coupled to the HL2 `idGrabber` carry servo.
  - Rim-overflow ballistic spill parcels (`sjSpillParcel_t`) depositing exact `Q` onto the 16 u grid, pool dipping & `func_fluid_source` / fall-stream refilling, fragile glass shatter into instant puddles + `M4-B` glass shards, clipped interior `refract`/lava surface rendering, and `func_fluid_scale` / `info_fluid_goal` puzzle triggers.

## `SJ5` Jolt Ragdoll Backend (`SJ_Ragdoll.*`, `Physics_SJRagdoll.*`)

- **`idPhysics_SJRagdoll`:** Replaces legacy `idPhysics_AF` when `sj_rigidBodies` and `sj_ragdolls` are active (respecting `sj_maxActiveRagdolls`, default `64`), using Jolt `RagdollSettings` / `Ragdoll` with `FixedConstraint`, `HingeConstraint` (with `12 Hz`, `0.90` damping soft limit springs), and `SwingTwistConstraint` (elliptical cone and pyramid swing limits, optional separate child axes).
- **Biological torque-bounded muscle tone, viscous damping & settling (`mSleepProfile = 1`):** `sj_ragdollToneTime` (`0.30 s`) applies smooth quadratic `(1 - u)²` decay from biological per-joint torque caps into passive `sj_ragdollJointDamping` (`1.0x`), preserves `initialActiveTime` across save/restore, exposes post-stabilization `SJ_GetRagdollDefPartMasses` / `SJ_SetRagdollPartMass`, uses a cache-line-friendly `filterTable` SoA and sleeping ragdoll fast-path, and coordinates constrained-island settling over `sj_ragdollSettleTime` (`5.0 s`) without premature 0.5 s rigid braking.
- **50-ragdoll-on-500-box stress gate (`sj_ragdoll`):** `Test50RagdollsOn500BoxPileStress` verifies 50 10-part humanoids (500 parts) crashing onto 500 rigid boxes + static floor (1,001 total bodies) on 4 threads: zero solver errors/NaNs, `<= 1.0 u` steady-state joint stretch, full sleep settling, and `< 2.0 ms` median step time.

## Entity ownership and motion

The registry starts before map entities link. A transient index on each game clip selects its owner-thread record. Changes to geometry, pose, owner, group, material, contents, binding and enabled state mark the record once. Destruction clears the clip pointer immediately. Entity unregistration retires every associated clip through the membership index. A slot becomes reusable only after the withdrawal succeeds. The packed serial includes the slot and a monotonically increasing incarnation, and the public API also checks the map generation. Neither serials nor body IDs enter the native save stream. Multiplayer clients do not own this registry.

The host samples the final state after shared think and before the neighbor grid. It also flushes at population, restart and restore boundaries. Temporary push and rollback links coalesce. An empty queue returns immediately when no rigid body is awake. A live edit must refer to an enabled, linked, current physics clip with eligible contents. AF body indices may differ from signed clip IDs. World model zero, point-sized box placeholders, render-only clips, projectiles and debris produce no entity bodies. The entity hash and dirty queue belong to the serialized game phase. Jolt jobs receive immutable data and never call CM, the renderer or the game.

| Source | Placement |
|---|---|
| Unbound static and static-multi | Fixed body |
| Parametric mover or bound static | Kinematic body. Only accepted evaluation from the previously published pose supplies velocity |
| Actors, AF and native rigid bodies | Kinematic proxy placed at the final pose with zero velocity |
| Eligible unbound SJ_RIGID clips | Dynamic solid or mutable compound with linear CCD, native mass properties and model-space origin |

The public input uses Doom units and native basis vectors. Jolt applies the shape center of mass. Map worlds opt into a 3rd broadphase layer (`SJ_PRESCRIBED`) for `SJ_MOVER` and `SJ_PROXY` bodies so prescribed churn never dirties the static broadphase tree (while standalone `SJ1` replay/probe worlds remain on two layers). Explicit repositioning snaps without a sweep. Continuous mover targets use `MoveKinematic` for the matching fixed step on the map worker pool. They stop at the accepted pose with zero residual velocity. Stationary non-held kinematic supports permit resting dynamic sleepers. When no body needs simulation, creates/removals/shape mutations run zero-time broadphase maintenance immediately while pure snap-only idle batches throttle maintenance to once every 16 batches. Unchanged idle batches skip it.

Batches validate all edits before retiring any body. New bodies are allocated without IDs so a replacement batch can reuse outgoing capacity. Rejected input leaves live placements unchanged. A failure after intake invalidates the shadow world. Consult the reported status and slot before retrying. A retired, moved or refiltered support wakes nearby eligible sleepers.

## Rigid intake and publication

Moveables (including barrels), dynamic `idFuncDestruct` vessels, `idFluidContainer` vessels, and destroyed cameras opt in when their mass properties and solid trace/compound geometry pass preflight (`SJ_CanSimulate`). Unsupported shapes retain native simulation.

Run `sj_stats` to see the current dynamic count, awake count, accumulated relinks, impacts and native shape fallbacks. A sleeping prop does not require a relink. A hidden, disabled or unlinked dynamic prop still integrates with its own clip mask, including forces. It has zero target contents until restored. Its clip remains absent from masked queries and an explicitly unlinked clip stays unlinked. Proxy-only edits skip copying the sleeping pose set when no solver step is needed.

- `SJ_CanSimulate` requires a map-local solid trace or compound shape with positive inner radius. Its optional mass check verifies a finite center of mass and symmetric positive-definite tensor in lb·u². The adapter preserves the native model origin even if the supplied center differs from the cooked shape's center. Small tensors are rescaled for diagonalization so a valid light prop cannot silently acquire Jolt's fallback sphere inertia.
- `SJ_StepColliders` applies the sorted batch and advances awake rigid bodies, ragdolls, and fluid buoyancy once, even with no dirty clips. `SJ_UpdateColliders` only synchronizes placements when a rigid is present. A live edit reads pose, velocity or sleep on creation or explicit reset. Metadata edits preserve the simulated pose and velocities. Replacing mass properties rechecks equilibrium by waking the prop unless explicitly asleep or held. A center change preserves the rigid velocity field by shifting the linear velocity to the new center. Explicit sleep commands take precedence over automatic neighbor wakes in the same batch. Forces and torques act at the center of mass over one tick. The first nonzero gravity in slot order defines solver up. Parallel gravity uses per-body factors. A substep listener applies off-axis acceleration to awake bodies with zero gravity factor, so supported damping is unavailable on those axes.
- The caller supplies the latched rate as a float. Each granted tick lasts `1 / hz`, split into two substeps at 60 Hz and below. When only some bodies receive a tick, `held` freezes a skipped body in place as a zero-velocity kinematic collider. It keeps its ID and masks, drops forces and emits no self pose or contact rows. A release edit restores the supplied world velocities and sleep state. A support change during the hold queues a wake for release unless an explicit sleep command supersedes it. The host schedules releases even when the awake count is zero.
- Each dynamic participant's mask must accept the other clip's contents. Validation also checks native source contents on individual CM faces. Shared spawn, owner relationships, shared nonzero owners and matching nonzero groups suppress response. Normal collisions remain enabled for `noContact` while friction is zero. The default kinetic and static coefficients are 0.6 and 0.8. Restitution is the smaller participant value, capped at 0.05 for masses from 11 lb up to 220 lb exclusive and zero outside that range.
- An empty frame after a zero-step batch means that there are no new poses or contact rows. Keep the last published state of unchanged bodies. Copy or consume the frame before the next update or teardown. Poses follow slot order. Directed witness rows follow self serial, other serial and descending approach. Ties retain the solver's canonical event order, with zero other serial for world contacts. The normal points into self. Velocity is self minus other, using pre-solve approach and post-solve tangential velocity. Approach is positive for closing motion in u/s. Sum the signed work over a pair before clamping to zero for dissipated energy. Normal impulses are in lb·u/s and work in lb·u²/s². Only final-substep witnesses with a cached pair have `touching` set. Reports are copied before stopping movers.

## Shape and query contracts

- Ordinary nonzero CM handles export once per map and share cooked shapes, including empty results. Signed native loops remain authoritative. Entity meshes can omit provably collinear records. For a merged model face beyond the ordinary patch span, every emitted triangle must agree with the CM normal to 0.01 per component. A bounded interval search preserves collinear subdivisions, and paired fronts reuse the exact same diagonals. No coordinate is projected. Coincident fronts use a single skin with alternate source metadata for masked entity rays.
- Trace-model keys use counted geometry and plane fields. A box requires actual axial corners. A solid needs a connected closed shell, consistent winding, paired edges and supporting faces. Custom brush corners come from incident native planes, with half-space, incidence, snap and common shrink checks. An unused vertex must lie on a certified merged edge. For a nonconvex custom input, a certified correction may recover mesh coordinates but never fills a hull. Uncertified nonconvex inputs retain their original mesh loops. Flat polygons preserve both sides.
- `SJ_ColliderRay` is a front-surface diagnostic. It filters clips, compound part masks, and individual CM faces before closest-hit selection. It supports excluded spawn IDs, owners, a nonzero collision group and selection of one incarnation. It does not perform start-solid tests. Convex face attribution returns an unsigned all-ones sentinel if there is no unique supporting normal. Gameplay sweeps and start-solid queries remain on native `idClip`.

## World ownership and diagnostics

- The host snapshots the finalized model-zero polygon table after CM preload. Each signed edge contributes its directed start vertex. The capture checks indices and closed loops, reads potentially unaligned records by value, and passes only transient arrays in Doom units. The mask matches the default moveable clip mask. No brush recooking or per-frame native geometry walk is involved.
- The mesh welds exact positions, preserves snapped patch corners, orients triangles to the native plane normal, keeps opposite fronts and retains straight-through seam vertices. A same-facing duplicate has one physical surface. For the fixed mask the lowest included native polygon ID supplies its material and contents. Conflicts are counted. Masked contacts can select an alternate coincident source when the first source is ineligible.
- Long and short coplanar edges meeting at a T can kick a body sideways even with enhanced internal edge removal. The cook groups exact supporting lines, sweeps the boundary intervals, and splits affected triangles at existing welded endpoints. It preserves creases. A non-manifold overlap with unresolved ownership blocks cuts on each affected edge, so a neighboring T can remain. The split count is the number of inserted corners. The ambiguity count measures excluded boundary edge records.
- For an isolated T on a rotated sheet, independent binary32 rounding can destroy exact collinearity. `SJ_RoundedSeams.inl` checks whether all three coordinates along a common segment can round to the stored endpoints and T vertex. Repair requires one unambiguous directed cycle, equal native normals, a continuing shared divider, an interior split, a change of direction with sine at most 0.0001 and displacement of at most 0.01 u. This can change a triangle boundary by a rounding sliver. No position is moved or created. More complex near misses remain separate.
- At an explicit reverse sheet, `SJ_Sheets.inl` assigns separate vertex indices to the connected fronts. This gives Jolt one matched neighbor per flat edge even with both sides present. At crossings with more than four users, the builder groups exact planes around the common edge before pairing. A unique continuation through a fold keeps its native dihedral angle for Jolt's active-edge test. Sheet copies have identical positions and are counted separately from unique welded positions. The CCD patch uses the center at the start of the sweep to select the front, with direction as the tie-breaker on the plane.
- The builder checks each triangle in SI and on the vendored 21-bit codec grid. Large meshes split validation into contiguous jobs of at least 2,048 triangles on the runtime pool. The owner handles the first batch. Failure is reported in source order after the barrier. Small meshes stay serial. Welding, triangle emission and the Jolt tree build run in a fixed order on the owner. Recheck the codec mirror and its regression fixture on Jolt updates.
- A failed build reports the stage or polygon and publishes no partial world. Native gameplay continues. An empty world has no static body. The map owns its Jolt registry, allocator, workers and static body through local restart. Shutdown releases the world and shapes before the workers and registry. Map operations and probes run synchronously between updates. The owner lock protects shared scratch across diagnostics.

## Console test & diagnostic commands

| Command | Scope | What it checks / reports |
|---|---|---|
| `sj_stats` | Map / world | Mesh counts, duplicate conflicts, seam cuts, ambiguous edges, sheet copies, validation batches, concurrency, dynamic/awake counts, impacts, and native fallbacks |
| `sj_selfTest` | Engine / map | Drops a 40 lb crate 128 units in an isolated world (using live map workers when loaded, or standalone startup/shutdown otherwise) |
| `sj_mapTest` | Developer map | Compares 25 downward native point traces against Jolt within 0.125 u and measures 2,048-tick sleeping idle update time |
| `sj_colliderTest` | Developer map | Compares six staggered object-local rays per placement against native clip models within 0.125 u |
| `sj_rigidTest` | Developer map | Exercises the rigid physics API on a disposable moveable |
| `sj_scaleTest [count]` | Developer map | Scale/settle/blast/idle/cleanup benchmark for 16..500 `sunkJolt` moveables |
| `sj_weaponImpulseTest` | Developer map | Unified weapon impulse resolution, rigid caps, ragdoll wake/distribution, live-AI guard, and `RadiusPush` deduplication |
| `sj_ragdollTest` | Developer map | `SJ5` Jolt/AF ragdoll backend selection, velocity handoff, `idCorpse::WriteActorPose`, weapon wake, and mask/gravity controls |
| `sj_destructTest` | Developer map | `SJ4-A` breakable containment (`DQ5`/`DQ6`, supported fracture, `FluidAperture` unsealing, `M4-B` light shards, dynamic hollow vessels) |
| `fluid_stats` | Developer map | `SJ4-B` live 16 u fluid, connected body, active fire, scorch, and gas telemetry |
| `sj_fluidTest` | Developer map | `SJ4-B` FS1–FS14 gate suite + live map breakable-dam, buoyancy, `CONTENTS_SLIME`, and `FL4-A2` AAS veto integration |
| `sj_containerTest` | Developer map | `SJ4-C` container slosh, spill, pool/source refill, glass shatter, `func_fluid_scale`/`info_fluid_goal`, and `M2-D` snapshot parity |

## Build and test

Use CMake 3.20 or newer, a C++17 compiler and Ninja from this directory.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSJ_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
build/sjharness --performance
```

Linux registers sixteen CTest targets. Other platforms omit the process-limit test (`sj_worker_failure`). The engine build provides the same targets under its `sunkjolt` subdirectory when `SJ_BUILD_TESTS` is on. The standalone build enables them by default. A nonzero exit denotes a failed check.

| Test / Program | Executable | What it checks |
|---|---|---|
| `sj_upstream` | `sj_jolt_tests` | The vendored upstream Jolt suite with the `sunkJolt` extensions off |
| `sj_trace` | `sj_trace_tests` | Native trace topology, plane recovery, shrink, rotated and thin solids, two-sided surfaces and malformed input |
| `sj_colliders` | `sj_collider_tests` | Lifecycle, stale batches, mask and owner filtering, full-capacity replacement, idle churn and dynamic crate contacts at 60 and 120 Hz on 1 and 4 threads |
| `sj_rigids` | `sj_rigid_tests` | Dynamic intake, fractional rates, alternating clock grants, SI conversion, tiny and asymmetric tensors, masks and owners, low-load contacts, opposing and crossing sweeps, moving supports, compressed stacks, mass offsets, angled troughs and sleep at 1 and 4 threads |
| `sj_sj23` | `sj_sj23_tests` | `SJ2`/`SJ3` `PushMotor`, standing-weight sleep guard, carry servo, mover crush, `WP-AD9` sleep events, state save/restore parity, and mixed world-mesh tolerances at 1 and 4 threads |
| `sj_ragdoll` | `sj_ragdoll_tests` | `SJ5` humanoid settle/impulse/wake, mixed rigid+ragdoll momentum & Halo non-regression, 25-ragdoll pile, capsule Z axis, dual joint axes, gravity, masks/lifecycle, and the 50-ragdoll-on-500-box pile stress gate (`<= 1.0 u` stretch, `< 2.0 ms` median on 4 threads) |
| `sj_compound` | `sj_compound_tests` | `SJ4-A` `SJ_CompoundCollider` `SubShapeID` attribution, 128-bit part masks, progressive piece retirement, wake neighbors, and mass/inertia updates |
| `sj_buoyancy` | `sj_buoyancy_tests` | `SJ4-B` Jolt `Body::GetSubmergedVolume` polyhedral buoyancy, sink/float density equilibrium, fluid current drag, and sleep/wake seeding |
| `sj_mesh` | `sj_mesh_tests` | Winding, exact welding, duplicate ownership, seams, quantization, rollback, serial and parallel triangle provenance and ordered failure reporting |
| `sj_sweeps` | `sj_sweep_tests` | Continuous impacts at 12,000 u/s across all three axes, exposed rims and tangential crossings on single, mixed and reversed sheets at positive and negative scale |
| `sj_map` | `sj_map_tests` | Invalid first startup, borrowed data lifetime, empty maps, repeated transitions, isolated probes, single-thread and four-way landing parity |
| `sj_worker_failure` | `sj_worker_failure` | Linux process-local worker refusal and recovery, skipped when the OS cannot enforce the soft process limit |
| `sj_lcp` | `sj_lcp_tests` | Positive definite and rank-deficient normal systems, independent solutions, infeasible inputs and failure rollback |
| `sj_core` | `sjharness --sj1-baseline` | The 40/800/16000 lb stack, both awake 35 deg slopes for 60 seconds, the 64 -> 65 -> 64 point switch, cold 17-crate chain, sleep archive, damping, impact work, one-point spin and mover veto |
| `sj_smoke` | `sjharness --self-test` | Startup and shutdown, worker and floating-point checks, free flight, F6–F10 inputs and the engine drop |
| `sj_replay` | `sjharness --replay` | Fourteen frozen streams at 1 and 4 total threads, sorted solved impulses, sleep, slide distance, F12 fresh-world continuation and S2 split jobs |
| — | `sjharness --performance` | The replay checks plus four-thread timing thresholds for F11 and S2. Run alone in release mode on the target machine. |

Running `sjharness` without arguments executes the functional groups. Wall-clock thresholds are separate from CTest so instrumentation and concurrent builds do not contaminate the measurements. S2 times 600 settling updates, 600 idle updates and 600 updates with 246 kicks. Timing includes `Update` and allocator validation. Input commands, hashing and serialization are outside the timer.

## Runtime contract

Initialize one `idSJRuntime` before constructing worlds. Pass it to `idSJWorld::Init` and check the result. Finish all world operations before shutdown. The runtime owns registration, a fixed worker pool and one 32 MiB temporary allocator. Step calls on that runtime must be serialized. The caller participates in `Update`, so four total threads use three workers. The world sizes its body-lock stripes to the actual pool. The two-layer test world supports `4,096` bodies (`8,192`+ via `SJ_LoadMapEx` / `sj_maxBodies`), `16,384` pairs and `8,192` contact constraints. `Update` returns capacity errors. Jolt's temporary allocator aborts if exhausted, so check budgets when changing world limits.

The adapter uses SI and a 120 Hz solver at 60 or 120 Hz outer cadence. Distances convert at `0.0254 m/u` and weights specified in pounds convert at `0.45359237 kg/lb`. SSE2, strict evaluation, disabled FMA contraction and scoped MXCSR `0x9fc0` apply on the tested x86-64 path. Other targets use Jolt's platform denormal scope. Same-host deterministic tests do not establish cross-platform equality.

## Solver and replay

- Set `PhysicsSettings::mSJEnabled` before the first update. The adapter opts in. Use `mSJSupportedDamping` to disable supported damping and `mSJDirectSolve` to exercise iterative solving. The direct path owns an unsplit, contact-only island of at most 64 normal points. Unsupported mass scaling, locked axes and jointed islands retain Jolt's general solver. Split piles keep the existing job graph and ten velocity iterations. Unsplit contact islands over the cap have a configurable minimum of 16 iterations to stabilize tall chains.
- The normal Gram solver factors independent rows in double precision and certifies every original row. An isolated supported manifold projects tangent masses through its active normals. A failed solve restores the warm-started velocities, impulses and anchor states before iterative fallback. Scratch is private to each solve and uses about 100 KiB of worker stack.
- The default static coefficient is four thirds of the combined kinetic coefficient. Listeners may override `mCombinedStaticFriction`, mark a held object through `mSJVolatile` or explicitly permit rest on a tracked mover frame. A moving belt has no fixed material anchor. The contact cache stores world friction impulses so changes of tangent basis preserve the warm start.
- The velocity barrier reduces load and slip after all batches have finished. Automatic sleep captures solved manifolds after the job barrier. Edits, shape changes, removal and ID reassignment invalidate stale entries. `OnContactSleep` calls `OnContactRemoved` by default. An archive hit after the live cache expired still follows the normal new-contact listener lifecycle.
- `PhysicsSystem::GetSJEvents` returns the last update's sorted, bounded buffer of rigid contact points, including rigid CCD impacts. Consume it before the next update or restore. Group contiguous body pairs and use `ContactConstraintManager::sDissipatedEnergy` to sum signed normal work before clamping. Mover tags and impulses supply inputs to later crush handling. The buffer is transient. `GetSJStats` reports direct passes, numerical fallbacks, split solves, restored manifolds and sleep diagnostics.
- Save and restore with the same fork, settings and body topology. The state format (`SJ_SaveStateBlob` / `SJ_RestoreStateBlob`, version 5) includes motion history, material anchors, pending invalidations, sleeping contacts and their original timestep, fluid sleep state, and dynamic compound mass/COM/inertia properties. Recreate contact listeners and input queues separately. F12 compares body state and public event words at each tick, including two restores into newly constructed worlds.

## Fixture provenance

The immutable `LegacyScenes.inl` arrays came from the SXS1 streams listed in `LegacyStreams.txt`. They preserve the commands, gravity, materials, poses, shapes and kg masses. Replay uses each scene's static and kinetic coefficients and damping and sleeping flags. The historical release drop was 64 units and its ramp was 30 deg. Independent SJ1 tests use a 128-unit drop, the named pound masses and 35 deg ramps. F6 and F8 exercise sweep geometry and prescribed inputs. F7 checks actual sleep and impulse transfer. F9 exercises controlled impulses and a visibility control. F10 runs three continuous 10,000-tick linear casts without resetting position.
