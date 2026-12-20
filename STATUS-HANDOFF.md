# AAS / DoD Overhaul — Multi-Machine Status & Handoff

**Last updated:** 2026-12-20
**Plans branch:** `origin/aas-dod-plans` (orphan documentation branch — zero engine code diff noise)
**Current code tip:** `origin/aas-dod-ad4` (`a66aced2`) on `github.com/puncho-toung/Sink`

Start by reading:
1. [aas-dod-overhaul-2026-12-18/HANDOFF.md](aas-dod-overhaul-2026-12-18/HANDOFF.md)
2. [aas-dod-overhaul-2026-12-18/00-PLAN.md](aas-dod-overhaul-2026-12-18/00-PLAN.md)
3. [aas-dod-overhaul-2026-12-18/RULINGS.md](aas-dod-overhaul-2026-12-18/RULINGS.md)
4. Your package spec under `aas-dod-overhaul-2026-12-18/packages/WP-AD<N>.md`

---

## 1. Completed & Pushed Packages (`WP-AD0` – `WP-AD4`)

All five packages below are built, adversarially reviewed (Gemini Carbon High + Claude Fable 5.2 Max `ultrathink`), gate-verified, and pushed linearly on top of `join-91m` (`b6b8836d`):

| Package | Branch | Commit | Status | Summary Ledger |
| :--- | :--- | :--- | :--- | :--- |
| Baseline | `join-91m` | `b6b8836d` | Base | — |
| **`WP-AD0`** | `origin/aas-dod-ad0` | `ef60fe46` | **DONE & PUSHED** | [WP-AD0-SUMMARY.md](aas-dod-overhaul-2026-12-18/summaries/WP-AD0-SUMMARY.md) |
| **`WP-AD1`** | `origin/aas-dod-ad1` | `b6248326` | **DONE & PUSHED** (`g_eventHeap 1`) | [WP-AD1-SUMMARY.md](aas-dod-overhaul-2026-12-18/summaries/WP-AD1-SUMMARY.md) |
| **`WP-AD2`** | `origin/aas-dod-ad2` | `436d4b81` | **DONE & PUSHED** (`r_areaEntityPack 1`; Sub-phase B2.3 deferred pending sibling `WP-F1`) | [WP-AD2-SUMMARY.md](aas-dod-overhaul-2026-12-18/summaries/WP-AD2-SUMMARY.md) |
| **`WP-AD3`** | `origin/aas-dod-ad3` | `6ee3687f` | **DONE & PUSHED** (`aas_flatReach 1`, `aas_routerLazyStock 1`) | [WP-AD3-SUMMARY.md](aas-dod-overhaul-2026-12-18/summaries/WP-AD3-SUMMARY.md) |
| **`WP-AD4`** | `origin/aas-dod-ad4` | `a66aced2` | **DONE & PUSHED** (`aas_obstacleFix 1`, `ai_flowFieldOriginFree 1`) | [WP-AD4-SUMMARY.md](aas-dod-overhaul-2026-12-18/summaries/WP-AD4-SUMMARY.md) |

---

## 2. Ready-Now Parallel Work Waves (for Independent Machines)

### Wave 1 — Ready Immediately off `origin/aas-dod-ad4` (`a66aced2`)
Both packages depend **only** on `WP-AD4` (zero dependency on each other or unpushed siblings) and can run simultaneously on separate computers:

- **`WP-AD5` → branch `aas-dod-ad5`** ([packages/WP-AD5.md](aas-dod-overhaul-2026-12-18/packages/WP-AD5.md))
  - Settle-triggered Tier-2A/2B dynamic obstacle overlay (`Rest()`/`Activate()`/`SetOrigin()` hooks, `IsAtRest() && time - GetRestStartTime() >= ms`, tic-boundary drain at `Game_local_frame.cpp:1237`), dynamically sized persistent 64u prop grid, `TraceBounds` arch guard, `E-R77-3` 192-prop stall fix (`ai_avoidStaticProps`, `ai_lightPropWalkthrough`, `ai_dynObstacles`, `ai_blockedFailSafeNoEnemy`).
- **`WP-AD6` → branch `aas-dod-ad6`** ([packages/WP-AD6.md](aas-dod-overhaul-2026-12-18/packages/WP-AD6.md))
  - General AI Navigation Toolkit: 512-slot (~22 KB) exact-origin AAS area memo (`C3`), 32-bit exact directed unreachable rejection (`C2`, plugs into `WP-AD4`'s `idAASRouter::SetDetourHook` / `GetPortalGraphRev()` / `GetAreaStateRev()`), and 24 B / 48 KB history N-grams (`C1` + 8 `AAS_vis.cpp` sites).
- **Merge note:** `WP-AD5` and `WP-AD6` share minor additive hooks in `Game_local.h/.cpp`, `Game_local_frame.cpp` (`:1237-1238` post-physics tic boundary), and `AI_*.cpp` — trivial to merge once both push.

### Wave 2 — Ready After `WP-AD6` Pushes
- **`WP-AD7` → branch `aas-dod-ad7`** ([packages/WP-AD7.md](aas-dod-overhaul-2026-12-18/packages/WP-AD7.md))
  - Zero-copy normalized flat global `.baas` v1 (`CRC@12` aligned with sibling `WP-CQ6` `CMBF` v2, dropping `RVOF`/`RREV`), 64-bit FNV-1a, `RTG2`/`"stamp"`, `Prefetch_Take` fixes, and `nlw5` (`iob <= 24`, `NL_FORMAT`).
  - Depends on `WP-AD3`, `WP-AD4`, and **`WP-AD6`** (`SCC1` section). Nearly zero file overlap with `WP-AD5`.

### Wave 3 & 4 — Blocked Pending Sibling Merges
- **`WP-AD8`** ([packages/WP-AD8.md](aas-dod-overhaul-2026-12-18/packages/WP-AD8.md)): Requires `WP-AD5` + `WP-AD7` **plus** sibling packages `WP-CQ6`, `WP-SL0..SL6`, and `WP-EC1..EC3`.
- **`WP-AD9`** ([packages/WP-AD9.md](aas-dod-overhaul-2026-12-18/packages/WP-AD9.md)): Requires linked `idSinkXWorld` facade + moveables on SinkX, plus `WP-AD5`, `WP-AD7`, `WP-AD8` (and `WP-SK1`/`SK2` for 300-AI acceptance).
- **`WP-AD2` Sub-phase B2.3 (`r_poseBatchSort`):** Awaits sibling `WP-F1`.

---

## 3. Quick-Start Commands for Another Computer

```bash
# 1. Fetch code base and plans branch
git fetch origin aas-dod-ad4 aas-dod-plans

# 2. Check out the plans into a sibling directory (stays out of engine code diffs)
git worktree add ../aas-dod-plans origin/aas-dod-plans

# 3. Create your package branch off origin/aas-dod-ad4 (e.g. WP-AD5 or WP-AD6)
git checkout -b aas-dod-ad5 origin/aas-dod-ad4
# (or: git checkout -b aas-dod-ad6 origin/aas-dod-ad4)

# 4. Push your branch back when implemented & verified
git push -u origin aas-dod-ad5
```

---

## 4. Standing Rules & External Gate Assets

- **Invariants (`RULINGS.md`):** Preserve all 10 standing invariants — in particular **zero `BUILD_NUMBER` savegame bumps (`ED4`)** through `WP-AD8`, **immutable `idAASFile` reach arrays**, **dedicated scratch buffers** (never touch `areaUpdate[]`/`portalUpdate[]` from new BFS/A\* helpers), **CVar rollout `0 -> 1` only after acceptance gates pass**, and **Windows (MSVC) + Linux (GCC/Clang) parity**.
- **Runtime Gate Assets (outside this repo):** Running live map acceptance gates (such as `WP-AD5`'s `E-R77-3` 192-prop strip gate on `r77/om64k_strip_d200` or `om32k`/`om64k` router tests) requires the Doom 3 BFG base game assets and the `gates-2b` map fixtures. If the second machine does not have those maps locally, implement + compile-verify (`RBDoom3BFG`, `rbdmap`, `aasrouterbake`) + review and push the branch so runtime gates can be executed on the host machine with the fixtures.
- **Hardware-Specific Performance Baselines:** The timings in `WP-AD0-SUMMARY.md` through `WP-AD4-SUMMARY.md` were measured on the primary build machine. Any A/B performance comparison run on a different computer must compare against a baseline built on **that same computer** (off `origin/aas-dod-ad4` or `join-91m`).
