# AAS / DoD & Skinning / Collision Overhaul — Multi-Machine Status & Handoff

**Last updated:** 2026-12-20
**Plans branch:** `origin/aas-dod-plans` (orphan documentation branch — zero engine code diff noise)
**Current code tip:** `origin/aas-dod-ad5` (`94e72b70`) on `github.com/puncho-toung/Sink`

Start by reading:
- **AAS / DoD Overhaul (`WP-AD0`–`WP-AD9`):**
  1. [aas-dod-overhaul-2026-12-18/HANDOFF.md](aas-dod-overhaul-2026-12-18/HANDOFF.md)
  2. [aas-dod-overhaul-2026-12-18/00-PLAN.md](aas-dod-overhaul-2026-12-18/00-PLAN.md)
  3. [aas-dod-overhaul-2026-12-18/RULINGS.md](aas-dod-overhaul-2026-12-18/RULINGS.md)
  4. Your package spec under `aas-dod-overhaul-2026-12-18/packages/WP-AD<N>.md`
- **Coordinated Sibling Plan — Skinning, Animation, Collision, Sharelocks & Editor Compile (`WP-F1`, `WP-CQ1..CQ6`, `WP-SK1..SK3`, `WP-SL0..SL6`, `WP-PK1`, `WP-EC1..EC3`):**
  1. [skinning-anim-collision-2026-12-14/00-PROPOSAL.md](skinning-anim-collision-2026-12-14/00-PROPOSAL.md)
  2. Your package spec under `skinning-anim-collision-2026-12-14/packages/WP-<ID>.md`

---

## 1. Completed & Pushed Packages (`WP-AD0` – `WP-AD5`)

All six packages below are built, adversarially reviewed (Gemini Carbon High + Claude Fable 5.2 Max `ultrathink`), gate-verified, and pushed linearly on top of `join-91m` (`b6b8836d`):

| Package | Branch | Commit | Status | Summary Ledger |
| :--- | :--- | :--- | :--- | :--- |
| Baseline | `join-91m` | `b6b8836d` | Base (`WP-CQ2`, `WP-F2` `GLMB_VERSION 109`, `WP-SK3` SSE2 already live) | — |
| **`WP-AD0`** | `origin/aas-dod-ad0` | `ef60fe46` | **DONE & PUSHED** (includes split `WP-U0` anim/skin census port + `clipCensus` commands) | [WP-AD0-SUMMARY.md](aas-dod-overhaul-2026-12-18/summaries/WP-AD0-SUMMARY.md) |
| **`WP-AD1`** | `origin/aas-dod-ad1` | `b6248326` | **DONE & PUSHED** (`g_eventHeap 1`) | [WP-AD1-SUMMARY.md](aas-dod-overhaul-2026-12-18/summaries/WP-AD1-SUMMARY.md) |
| **`WP-AD2`** | `origin/aas-dod-ad2` | `436d4b81` | **DONE & PUSHED** (`r_areaEntityPack 1`; Sub-phase B2.3 `r_poseBatchSort` deferred pending `WP-F1`) | [WP-AD2-SUMMARY.md](aas-dod-overhaul-2026-12-18/summaries/WP-AD2-SUMMARY.md) |
| **`WP-AD3`** | `origin/aas-dod-ad3` | `6ee3687f` | **DONE & PUSHED** (`aas_flatReach 1`, `aas_routerLazyStock 1`) | [WP-AD3-SUMMARY.md](aas-dod-overhaul-2026-12-18/summaries/WP-AD3-SUMMARY.md) |
| **`WP-AD4`** | `origin/aas-dod-ad4` | `a66aced2` | **DONE & PUSHED** (`aas_obstacleFix 1`, `ai_flowFieldOriginFree 1`) | [WP-AD4-SUMMARY.md](aas-dod-overhaul-2026-12-18/summaries/WP-AD4-SUMMARY.md) |
| **`WP-AD5`** | `origin/aas-dod-ad5` | `94e72b70` | **DONE & PUSHED** (`ai_dynObstacles 1`, `ai_avoidStaticProps 1`, `ai_lightPropWalkthrough 1`, `ai_blockedFailSafeNoEnemy 1`; `E-R77-3` **0/64** stalls under both `ai_flowField 1` and `2`) | [WP-AD5-SUMMARY.md](aas-dod-overhaul-2026-12-18/summaries/WP-AD5-SUMMARY.md) |

---

## 2. Sibling Plan (`skinning-anim-collision-2026-12-14`) Status vs `origin/aas-dod-ad5`

> **Important baseline note:** `skinning-anim-collision-2026-12-14` was originally drafted against `UnifiedRenderer0.92` (`daa03cbc`), while our active engine tip is `origin/aas-dod-ad5` (built on post-29-file-split `join-91m` `b6b8836d`). Check live files first — some foundations are already merged:

- **Already LIVE on `origin/aas-dod-ad5`:**
  - `WP-U0` telemetry (`clipCensus`/`clipTraceTest`/`clipSectorTest` + split `Anim_Animator.cpp`/`Anim_Channel.cpp`/`RenderBackend_skincensus.cpp` port landed in `WP-AD0`)
  - `WP-CQ2` packed static clip sectors (`g_clipSectorPack=1`, `Clip_local.h`, `Clip_model.cpp`)
  - `WP-F2` `GLMB_VERSION 109`
  - `WP-SK3` 64-bit SSE2 joint math (`Simd_AVX2` is NOT yet merged)
- **Ready Now for Asynchronous Parallel Builds (Zero or Trivial Overlap with `WP-AD7`):**
  - **`WP-CQ6`** ([packages/WP-CQ6.md](skinning-anim-collision-2026-12-14/packages/WP-CQ6.md)) — Direct compiled binary `CMBF` v2 `.cm` / `CMBM` v2 `.bcmodel` (`neo/cm/` + `dmap`). **High priority:** unblocks `WP-AD8`, `WP-CQ4`, `WP-SL4`, and `WP-EC2`. Shares only `MapGraphDirector.cpp` (separate `.cm` vs `.baas` sniff blocks) with `WP-AD7`.
  - **`WP-F1`** ([packages/WP-F1.md](skinning-anim-collision-2026-12-14/packages/WP-F1.md)) — `poseVersion` + serial callback/fog pre-pass + `SsrRtPass` (`neo/renderer/` + `Anim_*`). **Zero file overlap with `WP-AD7`**. Unblocks `WP-AD2` Sub-phase B2 (`r_poseBatchSort`), `WP-CQ3`, and `WP-SK2`.
  - **`WP-CQ1`** ([packages/WP-CQ1.md](skinning-anim-collision-2026-12-14/packages/WP-CQ1.md)) — Analytical rotated-margin world bounds culling (`neo/d3xp/physics/Clip*`). **Zero file overlap with `WP-AD7` or `WP-F1`**.
  - **`WP-SK1`** ([packages/WP-SK1.md](skinning-anim-collision-2026-12-14/packages/WP-SK1.md)) — Bindless joint SRV (`t11`/`b3`) + `VS_OPT` shaders (`neo/renderer/` + `neo/shaders/`). **Zero file overlap with `WP-AD7` or `WP-CQ*`**.
  - **`WP-SK3` (AVX2/FMA completion)** ([packages/WP-SK3.md](skinning-anim-collision-2026-12-14/packages/WP-SK3.md)) — Isolated `Simd_AVX2` + `com_simdMode` + root scan (`neo/idlib/math/Simd*`). **Zero file overlap with `WP-AD7`**.
  - **`WP-PK1` / `WP-EC1` / `WP-SL0`** (TrenchBroom sharelock UI, editor compile dialog, town-map prefab census) — Separate TrenchBroom repo / census scripts; **zero overlap with engine**.
- **Sequenced Behind Above:**
  - **`WP-CQ3`** (after `WP-F1`), **`WP-CQ4`** (after `WP-CQ6`), **`WP-SK2`** (census-gated after `WP-F1` + `WP-SK1`), **`WP-EC2`–`WP-EC3`** & **`WP-SL1`–`WP-SL6`** (after `WP-CQ6` + `WP-PK1`/`WP-EC1`).

---

## 3. Remaining `WP-AD` Waves (`WP-AD6` – `WP-AD9`)

- **`WP-AD6` → branch `aas-dod-ad6`** ([packages/WP-AD6.md](aas-dod-overhaul-2026-12-18/packages/WP-AD6.md)): Built on second PC off `aas-dod-ad4`; once pushed, merge `aas-dod-ad5` + `aas-dod-ad6` to complete all of Phase 1 (`WP-AD0`–`WP-AD6`).
- **`WP-AD7` → branch `aas-dod-ad7`** ([packages/WP-AD7.md](aas-dod-overhaul-2026-12-18/packages/WP-AD7.md)): Ready immediately once `aas-dod-ad5` + `aas-dod-ad6` are merged (needs `WP-AD6`'s `SCC1`). Can run in parallel with `WP-CQ6`, `WP-F1`, `WP-CQ1`, `WP-SK1`, `WP-SK3`, or `WP-PK1`/`WP-EC1`.
- **`WP-AD8` → branch `aas-dod-ad8`** ([packages/WP-AD8.md](aas-dod-overhaul-2026-12-18/packages/WP-AD8.md)): Requires `WP-AD5` + `WP-AD7` + sibling `WP-CQ6`, `WP-SL0..SL6`, and `WP-EC1..EC3`.
- **`WP-AD9` → branch `aas-dod-ad9`** ([packages/WP-AD9.md](aas-dod-overhaul-2026-12-18/packages/WP-AD9.md)): Requires linked `idSinkXWorld` facade + moveables on SinkX, plus `WP-AD5`, `WP-AD7`, `WP-AD8` (and `WP-SK1`/`SK2` for 300-AI acceptance).

---

## 4. Quick-Start Commands for Another Computer

```bash
# 1. Fetch latest code tip and updated plans branch
git fetch origin aas-dod-ad5 aas-dod-plans

# 2. Update existing plans worktree (or add it if first time)
git -C ../aas-dod-plans pull --ff-only origin aas-dod-plans
# (First time only: git worktree add ../aas-dod-plans origin/aas-dod-plans)

# 3. Create your new package branch off origin/aas-dod-ad5 (e.g. WP-CQ6 or WP-F1)
git checkout -b skin-cq6 origin/aas-dod-ad5
# (or: git checkout -b skin-f1 origin/aas-dod-ad5)

# 4. Push your branch back when implemented & verified
git push -u origin <your-branch>
```

---

## 5. Standing Rules & External Gate Assets

- **Invariants (`RULINGS.md`):** Preserve all 10 standing invariants — in particular **zero `BUILD_NUMBER` savegame bumps (`ED4`)** through `WP-AD8`, **immutable `idAASFile` reach arrays**, **dedicated scratch buffers** (never touch `areaUpdate[]`/`portalUpdate[]` from new BFS/A\* helpers), **CVar rollout `0 -> 1` only after acceptance gates pass**, and **Windows (MSVC) + Linux (GCC/Clang) parity**.
- **Runtime Gate Assets (outside this repo):** Running live map acceptance gates requires the Doom 3 BFG base game assets and the `gates-2b` map fixtures. If the second machine does not have those maps locally, implement + compile-verify (`RBDoom3BFG`, `rbdmap`, `aasrouterbake`) + review and push the branch so runtime gates can be executed on the host machine with the fixtures.
- **Hardware-Specific Performance Baselines:** Timings in `WP-AD0-SUMMARY.md` through `WP-AD5-SUMMARY.md` were measured on the primary build machine. Any A/B performance comparison run on a different computer must compare against a baseline built on **that same computer**.
