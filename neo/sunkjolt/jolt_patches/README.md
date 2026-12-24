# Jolt provenance

The vendor directory contains Jolt, UnitTests and LICENSE from JoltPhysics commit `5d5275c38074c44b14f38b85bc9c73573078c808`. The public header identifies 5.6.1. The license is MIT. The upstream top-level project is intentionally omitted. This build includes Jolt.cmake under a directory-local compiler configuration.

The vehicle guard patch below is already applied in the vendor directory. Three optional vehicle collectors asserted successful lookup in debug builds and dereferenced the result unconditionally in release. Each collector now skips a missing body before accessing its sensor flags. The assertion remains active in debug. The patch also resolves three GCC 16 atomic-load diagnostics without suppressing warnings.

The SJ1 core patch adds the opt-in contact solver, archive, support and sleep state, impulse reports and rigid CCD reporting. It depends on the matching SJ_Lcp header and implementation at the module root. The module CMake file compiles that implementation into Jolt to avoid circular static libraries.

The worker startup patch constructs each thread before appending it to the reserved array. A failed start destroys the dummy node or joins all successfully started workers before propagating the error. The runtime reports OS refusal to the host and releases the registry.

The CCD patch opts sunkJolt rigid casts into the same starting-side test as discrete triangle contacts. Only a center exactly on the plane uses cast direction as the tie-breaker. This keeps a tangential sweep from snagging the reverse rim of a partially double-sided sheet while preserving hits on an exposed edge when moving slightly away from the plane. Ordinary casts and explicit backface queries retain their previous behavior.

The detached cache patch bounds the SJ invalidation queue when the game continually adds and removes prescribed colliders without any active dynamic solve. Detachment removes only the old ID under the queue mutex. Live invalidations remain pending through zero-time broadphase updates.

The map rigid patch enables full witness reporting and conservative relative sweeps through `mSJMapRigids`. The stock broadphase casts against the other body's starting bounds. This can miss two approaching bodies when each travels less than the gap in one substep. The map path reduces the largest two per-axis travel distances once at the integration barrier. The faster caster owns a moving pair, with the lower body ID breaking ties. The candidate query expands only by the possible travel of a partner, bounded by the caster's own maximum-axis travel. The true relative cast still decides the time of impact and penetration allowance. A single fast body cannot enlarge every other sweep to its speed. For a moving pair, both impulse arms use the centers at impact. This prevents a shared sideways velocity from creating spurious spin. The extra movement after impact respects both bodies’ penetration budgets, including when overtaking a slower target. Only bodies with deferred travel supply relative motion. After integration, the map world updates bounds for rotations and bodies that have already advanced. On steps with multiple deferred bodies, extra motion after a hit is also bounded by the magnitude of travel. This prevents a grazing contact from shifting a stopped obstacle far sideways.

The map resolution job reuses Jolt’s temporary pointer array as an indexed min-heap ordered by impact time and body ID. Each stopped convex prop is queried against potential followers using the remaining motion bounds. A filtered shape cast over the remaining interval may shorten another trajectory and cancel its obsolete impulse. Each stop is processed once before transforms move. A newly blocked body keeps its velocity for the next substep, which handles the secondary impulse. A predicted collision that becomes obsolete can still consume the remainder of that body's step. This is conservative linear CCD with a single primary hit per cast. It does not recompute every trajectory or sweep angular motion.

On a one-sided triangle covering the projected convex bounds, the plane supplies stable contact witnesses after GJK/EPA accepts the collision. For partial coverage, recovery requires both an interior support projection and an axis placing the local center outside the reported supporting plane. A tilted prop can legitimately touch an open edge from below. Exposed rims retain their geometric axes. When enhanced edge removal asks for all edges, a reverse-facing contact on an inactive seam uses Jolt’s edge classification and the signed separation of the retained witnesses along the corrected axis. The solver also retains low-load persistent contacts for native contact lists.

The map solver delegates contact islands touching multiple distinct immovable bodies, including at least one kinematic body, to Jolt’s iterative path. Independent prescribed motions can impose nearly incompatible velocity constraints. Solving them exactly can produce extreme lateral velocity in a narrow wedge. Multiple contacts against one prescribed body still use the direct solver when eligible. The contact count is checked before choosing the path so the large-island iteration budget takes precedence.

When a prescribed body squeezes a stack against fixed geometry, the coupled position solve can put a dynamic body through a one-sided surface even with a correctly oriented contact. After the last position batch joins and before updating bounds, the map island projects deep static contact residuals along their cached normals with orientation fixed. The inscribed sphere supplies a rotation-independent lower bound on the extent along each active contact normal. Its center follows the original convex geometry, accounting for any adapter mass offset. The allowance is the greater of the existing linear-cast penetration allowance and the ordinary penetration slop. Each correction is capped by the existing maximum penetration distance. An oblique neighbor can reopen a contact, so a changed island may repeat the pass up to the configured position step count. These bounded passes prioritize known fixed contacts over an incompatible proxy. They cannot guarantee a solution to interlocking geometry or detect a surface absent from the contact set.

To refresh, extract the same three upstream paths and apply the following files in order from the vendor directory. All six patches are already present in the checked-in source.

```sh
git apply ../jolt_patches/0001-vehicle-lock-check.patch
git apply ../jolt_patches/0002-sj1-core.patch
git apply ../jolt_patches/0003-worker-startup.patch
git apply ../jolt_patches/0004-ccd-triangle-front.patch
git apply ../jolt_patches/0005-detached-cache.patch
git apply ../jolt_patches/0006-map-rigids.patch
```

Review any upstream changes to cache placement, constraint layout and job dependencies before resolving conflicts. Run all available CTest targets and the separate release timing check described in the module README.
