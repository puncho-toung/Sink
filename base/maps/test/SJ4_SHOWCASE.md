# UAC Hydro-Chem Sector 4 (`test/sj4_showcase`) -- Walkthrough & TrenchBroom Guide

`base/maps/test/sj4_showcase.map` (**"UAC Hydro-Chem Sector 4"**) is the interactive showcase and integration testbed for **sunkJolt `SJ4-SJ5`**:

- **`SJ4-A` Breakable Containment (`Destructible.*`, `DestructCooker.*`):** Compile-time Voronoi fracture (`UBC1` `'BPRC'` `'DSTR'`), `supported` masonry collapse, translucent breakable containment glass, pressurized dynamic fluid vessels, two-tier rigid/light debris (`M4-B`), and same-tick `FluidAperture` unsealing.
- **`SJ4-B` Interactive 16 u Layered Liquids, Reactions & Buoyancy (`Fluid*.*`):** Sparse `16 u` multi-span height-field fluids (`water`, `slime`, `blood`, `oil`, `lava`), `PG1` dry surface-fuel flame trails (`fuel oil`), `PG3` permanent surface burnout, `lava_water` boiling & crusting, `smoke`/`steam`/`toxic` ceiling gas plumes, Jolt polyhedral buoyancy, and `FL4-A2` dynamic AAS hazard routing vetoes.
- **`SJ4-C` Handheld Container Slosh, Spill & Fill (`FluidContainer.*`):** Hollow 5-part compound `idFluidContainer` props coupled to the weighted `idGrabber` carry servo, 2-DOF damped pendulum slosh, Francis weir / Torricelli orifice rim-overflow spill parcels, pool dipping & overhead spout refilling, fragile glass flask shattering, and `func_fluid_scale` + `info_fluid_goal` puzzle triggers.
- **`SJ5` Jolt Ragdoll Backend (`Physics_SJRagdoll.*`):** Articulated monster ragdolls interacting with rigid crate collapses, blast impulses, and buoyant/hazardous liquids.

---

## 1. Quick Start: Compile & Launch

From the engine console (or command line with `+set com_allowConsole 1`):

```text
dmap test/sj4_showcase
runAAS test/sj4_showcase
devmap test/sj4_showcase
```

> **Note:** Running `runAAS test/sj4_showcase` compiles the `aas48` navigation file used in **Bay 1** to demonstrate live `FL4-A2` AAS hazard vetoes and dry-catwalk rerouting when the lower trench floods with toxic `slime`.

---

## 2. Facility Layout & Coordinate Envelope

The entire facility is enclosed in a **`64 u`-thick airtight `worldspawn` structural box** (`[-1216..1216, -1216..1216, -128..448]`, interior air envelope `[-1152..1152, -1152..1152, -64..384]`), with every `worldspawn` structural slab, wall, curb, basin, and stair aligned to **`16 u` multiples** (`SJ_FLUID_CELL_SIZE = 16.0f`):

| Zone | World Bounds (`X`, `Y`, `Z`) | Theme / Lighting | Primary Subsystems |
|---|---|---|---|
| **Central Hub** | `X = [-512..512]`, `Y = [-512..512]`, `Z = [0..320]` | Cool UAC White + 4 Color-Coded Archways | Spawn (`0 -160 0`), `16 u` steppable Armory Plinth (`def_player "sj4_player_doommarine"`), `sj4_fluid_controller` (`info_fluid`), Live Telemetry Pad |
| **Bay 1 (North)** | `X = [-384..384]`, `Y = [512..1152]`, `Z = [-48..384]` | Emerald-Cyan | `bay1_masonry_dam` (`supported`), `bay1_sluice_door` (`FluidAperture`), `1.8x` sinking chunks vs `0.002` buoyant crates, monster flood trench + `+32 u` dry catwalk |
| **Bay 2 (East)** | `X = [512..1152]`, `Y = [-384..384]`, `Z = [-64..384]` | Fiery Amber-Orange | Stratified `oil`-on-`water` basin, `PG1` `fuel_floor_oil` dry runway, `bay2_lava_glass` + `bay2_crucible_lava` boil, `bay2_douse_spout` + `bay2_sump_drain` |
| **Bay 3 (South)** | `X = [-384..384]`, `Y = [-1152..-512]`, `Z = [-48..384]` | Clean Lab Aqua-Blue | `moveable_water_bucket` x2, `moveable_oil_can`, dipping pool + `60 GPM` refill spout, Stage A `func_fluid_scale`, Stage B `info_fluid_goal`, BFG Reward Vault |
| **Bay 4 (West)** | `X = [-1152..-512]`, `Y = [-384..384]`, `Z = [-32..384]` | Biohazard Lime | `moveable_acid_flask` x4, 5-crate `moveable_base_brick` pyramid, `bay4_acid_vessel` (`15.0 gal` pressurized `slime`, `45 lb` dry shell), `monster_zsec_pistol` x2 (`idPhysics_SJRagdoll`) |

At the **Central Hub Armory Plinth** directly in front of spawn (`X = [-144..144], Y = [-48..16], Z = [0..16]`), `worldspawn` sets `"def_player" "sj4_player_doommarine"` (inheriting `d3xp_player_doommarine` with `"current_weapon" "2"`) so the player spawns cleanly holding `weapon_pistol` while `weapon_grabber` is registered in slot 1 for in-map pickup. The plinth top sits at `Z = 16` (`<= pm_stepsize = 16`), letting you step right up without jumping: `weapon_grabber` sits flush on the plinth directly ahead of `info_player_start` at `(0, -32, 16)` with its front trigger edge aligned to `Y = -48`, flanked at `56 u` spacing on the front row (`Y = -32`) by `weapon_shotgun`, `weapon_plasmagun`, `weapon_rocketlauncher`, and `weapon_handgrenade`, with ammo packs and medkits spaced `56 u` apart on the back row (`Y = 0`, `Z = 16`). Step onto the nearby **Telemetry Pad** (`X = [176..240], Y = [-48..16]`) at any time to print live fluid volumes and puzzle states across all four bays.

---

## 3. Four-Bay Interactive Walkthrough

### Bay 1 (North) -- Hydro-Containment Dam, Floodgate, Buoyancy & Monster Flood Trench (`SJ4-A` + `SJ4-B`)

1. **Live `FluidAperture` Sluice Gate (`bay1_sluice_door`):**
   - Step onto the walk-in control pad (`bay1_sluice_pad`, `wait = 4.5`) on the right side of the observation deck -- or shoot the `func_damagable` parapet relay button (`bay1_sluice_shoot_btn`, seated flush on `bay1_obs_parapet` at `Z = [32..64]`) -- to call `sj4_toggle_sluice()`.
   - `bay1_sluice_door` lifts vertically (`movedir = -1`), opening its `FluidAperture` and releasing `96 u`-deep reservoir water (`bay1_reservoir_water`) into the `Z = -48` trench. Toggle it again mid-flow to watch `FluidAperture` reseal live and flip `bay1_sluice_light` between cyan-green and amber-red.
2. **Supported Masonry Breach & Archimedes Density Contrast (`bay1_masonry_dam`):**
   - Fire the shotgun or rocket launcher along the **base** of the left breach wall (`bay1_masonry_dam`, `"break_mode" "supported"`, textured with `textures/sj4_showcase/dam_masonry`).
   - Once the lower anchored pieces break free from the `worldspawn` sill and piers, the unsupported upper wall collapses into the floodway, unsealing `96 u` of toxic green `slime` (`bay1_reservoir_slime`).
   - Observe **`1.8x`-density masonry chunks sink** to the `Z = -48` trench floor while the **`moveable_base_brick` wooden crates and raft** (`textures/sj4_showcase/buoyant_wood`, `"density" "0.002"`, `~65.5 lb` crates / `~32.8 lb` raft -- floating high at `~0.055x` water density and grabbable under the `100 lb` Grabber carry cap) lift off the floor, bob, and self-right via polyhedral buoyancy.
3. **Monster Hazard Damage & `FL4-A2` AAS Veto:**
   - Alert `bay1_trench_zsec` and `bay1_trench_imp` in the flooded trench. Monsters wading in waist-deep `slime` take continuous hazard damage, while `FL4-A2` dynamically vetoes flooded AAS areas so pathfinding prefers the `16 u` stairs up to the `+32 u` dry bypass catwalk along the East wall (`X = [256..384]`).

### Bay 2 (East) -- Pyro-Chem Layered Fluids, `PG1` `fuel oil` Trail, Lava-Water Boil & Overhead Douse (`SJ4-B`)

1. **`PG1` Dry Surface-Fuel Trail into Stratified Oil-on-Water:**
   - The sunken pit (`X = [768..1056], Y = [-256..128]`) holds `32 u` of water (`z = -64..-32`) topped by `16 u` of lighter floating oil (`z = -32..-16`).
   - Aim at the start of the stained concrete strip (`textures/sj4_showcase/fuel_floor_oil` at `X = 592, Y = -64, Z = 0`) and fire `weapon_plasmagun`, `weapon_rocketlauncher`, or `weapon_handgrenade`.
   - Flame ignites on the dry `PG1` `fuel oil` floor, propagates East down the `16 u` step (`Z = 0 -> -16`) straight onto the floating oil slick, billows dark `smoke` gas across the ceiling, leaves persistent scorch decals, and permanently marks the dry strip `PG3` `spentSurfaceFuel` (so spent dry floor cannot re-ignite).
2. **Lava-Water Crucible Shatter (`bay2_lava_glass`):**
   - Shoot the translucent containment pane (`bay2_lava_glass`, `func_destruct_glass`, `textures/sj4_showcase/containment_glass`) on the North side of the pit.
   - `1100 C` molten `lava` (`bay2_crucible_lava`) spills over the `Z = 0` sill into the water basin, triggering vigorous `lava_water` boiling, basalt crust formation, and rising `steam` ceiling clouds.
3. **Overhead Douse & Sump Drain (`bay2_douse_pad`):**
   - Step onto the walk-in control pad (`bay2_douse_pad`, `wait = 4.5`) on the South-West deck to call `sj4_toggle_douse()`.
   - Activates `bay2_douse_spout` (`16,384 u^3/s` overhead water quench -> `4x` scalding steam on active oil fire) and `bay2_sump_drain` (`24,576 u^3/s` floor sump), flipping `bay2_douse_light` cool blue. Step on the pad again to return both to standby.

### Bay 3 (South) -- Handheld Container Slosh Course, Dip/Spout Refill & Two-Stage Vault (`SJ4-C`)

1. **Refill & Slosh Carry (`weapon_grabber`):**
   - Equip `weapon_grabber` (note the `3.0 s` `g_grabberHoldSeconds` hold window per grab; release and re-grab on longer carries) and pick up `bay3_bucket_1` (`25%` initial water), `bay3_bucket_2` (`85%` initial water), or `bay3_oil_can_1` (`80%` oil) from the West bench.
   - Refill `bay3_bucket_1` either by **dipping its rim** into the sunken `bay3_dip_pool` (via the `16 u` grill step) or by **holding its open mouth underneath** the continuous `60 GPM` (`1.0 gal/s`) overhead faucet (`bay3_refill_spout` at `-112 -880 96`, refilling `+2.0 gal` in `2.0 s` well within the `3.0 s` Grabber hold window, backed by `bay3_spout_overflow_drain` at `16,384 u^3/s`).
   - Walk smoothly across the `16 u` chicane step (`CG2` zero-spill gentle walk); whipping the view or sprinting violently sloshes the 2-DOF pendulum over the lip into ballistic `sjSpillParcel_t` droplets!
2. **Stage A -- Scale Pedestal (`bay3_scale_plate`):**
   - Place (and release from the Grabber!) a `>= 75%` full **water** bucket onto `bay3_scale_plate` (`X = [128..192], Y = [-672..-608], Z = 16`). Note that `bay3_oil_can_1` is rejected because `"element" "water"` is enforced, and midair grabbed containers are excluded (`NB-21`).
   - `bay3_scale_light` turns bright green and `bay3_inner_gate` slides open into its East pocket. (Removing the bucket before solving Stage B closes `bay3_inner_gate` via `"fire_on_unsatisfy" "1"`.)
3. **Stage B -- Receiving Basin Goal (`bay3_basin_goal`) & BFG Vault:**
   - Carry a second refilled water bucket through `bay3_inner_gate` into the Stage B chamber and **tilt/pour** (or set) `>= 2.0 gal` (`7,392 Q`) of water into the recessed `[64 x 64 x 32]` basin (`X = [208..272], Y = [-944..-880], Z = [-32..0]`).
   - `sj4_on_basin_goal()` opens `bay3_vault_door` (revealing `weapon_bfg` + `ammo_bfg_small` seated flush on `bay3_bfg_pedestal` at `Z = 16`), latches `bay3_inner_gate` open, switches `bay3_goal_light` to bright gold, and logs full pool/container/goal telemetry to the console.

### Bay 4 (West) -- Fragile Acid Flasks, Pressurized Breakable Vessel & Ragdoll Gallery (`SJ4-A` + `SJ4-C` + `SJ5`)

1. **Fragile Acid Flasks (`bay4_flask_1..4`):**
   - Grab any of the four `1.0 gal` closed slime bottles (`moveable_acid_flask`) from the throwing table with `weapon_grabber` and hurl it into the target pit.
   - Impact above `200 u/s` (or weapon fire `>= 8` damage) shatters the glass into `M4-B` swept glass shards, splashes actors within a `72 u` radius (`SJ_CONTAINER_SPLASH_RADIUS_U`) with acid hazard damage, and deposits exact conserved `slime` volume onto the `16 u` fluid grid.
2. **Pressurized Dynamic Vessel & Jolt Pyramid + Ragdolls (`bay4_acid_vessel`):**
   - Shoot or blast `bay4_acid_vessel` (`func_destruct_vessel`, `"dynamic_vessel" "1"`, `"mass" "45"` -> `45 lb` dry shell + `~138 lb` slime = `~183 lb` loaded, `"fluid_element" "1"`, `"sealed_volume_q" "55440"`) perched atop the 5-crate `moveable_base_brick` pyramid, or pull a supporting base crate out from underneath it with `weapon_grabber` to topple the stack.
   - Each fractured piece unseals its share of the `15.0 gal` (`55,440 Q`) pressurized `slime` payload across the collapsing crates and flanking `monster_zsec_pistol` targets (`bay4_target_zsec_1..2`), whose corpses transition into `SJ5` `idPhysics_SJRagdoll` bodies interacting with both rigid crates and the pooling acid.

---

## 4. Console Diagnostics, Gate Tests & Script Commands

Run these commands in the console (`~`) while loaded into `devmap test/sj4_showcase`:

| Command | Description |
|---|---|
| `runScriptFunction sj4_print_telemetry` | Calls `sj4_print_telemetry()` in `sj4_showcase.script`, printing live reservoir/basin/pit volumes, drained totals, scale weight/volume, goal progress, and container fill percentages |
| `runScriptFunction sj4_toggle_sluice` | Remotely toggles Bay 1's `bay1_sluice_door` (`FluidAperture`) |
| `runScriptFunction sj4_toggle_douse` | Remotely toggles Bay 2's overhead water douse spout & floor sump drain |
| `runScriptFunction sj4_run_showcase_demo` | Automated 4-bay live mechanics demonstration (breaches dam & sluice gate, ignites `fuel oil` trail & shatters lava glass, solves Stage A scale & Stage B BFG vault goal, shatters pressurized acid vessel & hurls acid flask) |
| `fluid_stats` | Prints live `16 u` sparse tile count, active cell count (`<= 64,000`), quiescent sleep state, connected fluid bodies, active fires, scorch marks, and ceiling gas volumes |
| `sj_stats` | Prints `sunkJolt` world mesh counts, dynamic/awake rigid body counts, compound colliders, impacts, and solver telemetry |
| `sj_destructTest` | Runs the `SJ4-A` breakable containment, `supported` collapse, `M4-B` shard, and `FluidAperture` verification gate suite |
| `sj_fluidTest` | Runs the `SJ4-B` `FS1-FS14` conservation/reaction gates + live map dam-breach, buoyancy, and `FL4-A2` AAS veto integration test |
| `sj_containerTest` | Runs the `SJ4-C` `CG1-CG4` pendulum slosh, zero-spill walk, weir/orifice pour conservation, hollow ray, `func_fluid_scale`, and `info_fluid_goal` gate suite |
| `sj_ragdollTest` | Runs the `SJ5` Jolt ragdoll backend, velocity handoff, weapon wake, and pose snapshot verification suite |
| `sj_weaponImpulseTest` | Verifies unified hitscan/projectile/explosion rigid & ragdoll impulses |

---

## 5. Liquid Materials, TrenchBroom Workflow & Deterministic Map Regeneration

### Runtime Liquid Materials (`base/materials/sj4_showcase.mtr`)

`SJ4-B` fluid surfaces render through the standard Doom 3 / RBDOOM `.mtr` FX/shader stage pipeline (replacing the retired `program refract` graphics layer):

- **`_sj_fluid_water`, `_sj_fluid_slime`, `_sj_fluid_blood`, `_sj_fluid_oil`:** Standard `.mtr` translucent `SS_MEDIUM` (`sort medium`) shaders using a 2-stage `alpha`-crossfaded animated sprite-sheet pipeline (no `heatHaze.vfp` screen-copy pass) over `2048x2048` `2x2`-guttered 16-frame sheets for smooth animated surface ripples, tinting, and reflection highlights without seam bleed across atlas tiles.
- **`_sj_fluid_lava`:** Authentic scrolling PBR surface combined with the `lava1fx` `fireballtable` emissive stage pipeline for pulsing molten glow and crust contrast.
- **TrenchBroom Editor Seed Materials (`textures/sj4_showcase/fluid_{water,slime,oil,lava,blood}`):** Color-coded translucent preview materials applied to `func_fluid*` seed brushes in the editor; at map load the engine captures the seed brush bounds, hides the static brush geometry, and drives live dynamic surface rendering with the corresponding `_sj_fluid_*` runtime material.

### Opening & Editing in TrenchBroom

1. Export the latest Forge Game Data definition from the engine console if entity schemas changed:
   ```text
   exportFGD
   ```
2. Open `base/maps/test/sj4_showcase.map` in **TrenchBroom** configured for RBDOOM-3-BFG.
3. Follow these **`SJ4` mapping rules** when adding or modifying rooms:
   - **`16 u` Fluid Grid Alignment:** Snap all basin walls, curbs, sills, steps, and `func_fluid*` seed brushes to **`16 u` grid multiples** (`SJ_FLUID_CELL_SIZE = 16`) so cells align cleanly without sub-cell stair-stepping.
   - **Airtight Void Seal:** Keep outer structural `worldspawn` slabs `>= 32 u` thick with `0` gaps to the void, and keep `func_fluid*` seed brushes flush against (never overlapping into) solid `worldspawn` or closed `func_destruct*` / `func_door` containment walls.
   - **Visual Fluid Seed Materials:** Paint `func_fluid*` brushes with `textures/sj4_showcase/fluid_water`, `fluid_slime`, `fluid_oil`, `fluid_lava`, or `fluid_blood` for clear color-coded visibility in TrenchBroom (the engine captures their brush bounds at map load and hides the static brush geometry automatically).
   - **Supported Fracture Anchoring:** For `func_destruct_masonry` with `"break_mode" "supported"`, ensure anchored faces touch solid drawn `worldspawn` brushes (or specify `"anchor_sides"` / `"pNNN_fixed"`), leaving unanchored edges free to collapse when undercut.
   - **Recompiling After Edits:** Run `dmap test/sj4_showcase` and `runAAS test/sj4_showcase` so `'BPRC'` `'DSTR'` fracture data, `.cm` collision models, and `aas48` routing stay synchronized.

### Deterministic Python Generator (`neo/tools/verify/make_sj4_showcase.py`)

To regenerate `base/maps/test/sj4_showcase.map` deterministically or validate all geometric invariants in CI:

```sh
# Regenerate base/maps/test/sj4_showcase.map and run all 3D half-space / non-overlap assertions:
python3 neo/tools/verify/make_sj4_showcase.py

# Verify byte-for-byte determinism and geometry invariants without modifying files:
python3 neo/tools/verify/make_sj4_showcase.py --check
```

`make_sj4_showcase.py` independently reconstructs every `brushDef3` polyhedron from its serialized `( nx ny nz d )` plane equations, asserting positive volume, strict convexity, `16 u` `worldspawn` & fluid-seed grid alignment, agreed material allowlist membership, target referential integrity, and zero pairwise solid/fluid interior overlaps.
