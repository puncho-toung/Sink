#!/usr/bin/env python3
"""Deterministic generator and geometry verifier for base/maps/test/sj4_showcase.map.

Generates "UAC Hydro-Chem Sector 4" (sj4_showcase.map) in Doom 3 Version 2 brushDef3
format for SunkJolt Session 3 (SJ4-A breakable containment, SJ4-B 16u layered fluids &
reactions, SJ4-C handheld slosh/spill/fill containers, and SJ5 Jolt ragdolls).

All worldspawn structural and interior geometry is aligned to exact 16u multiples
(SJ_FLUID_CELL_SIZE = 16.0) inside a 64u-thick airtight outer shell, and every emitted
brush is verified for convexity, positive volume, material contract compliance, target
referential integrity, and pairwise non-overlap before writing to disk.
"""

from __future__ import annotations

import argparse
import math
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

Vec3 = Tuple[float, float, float]
Bounds = Tuple[Vec3, Vec3]

TEX_MAT_DEFAULT = "( ( 0.0078125 0 0 ) ( 0 0.0078125 0 ) )"
GRID_STEP = 16

# Agreed material contract (retail smffarm + custom sj4_showcase.mtr).
ALLOWED_MATERIALS = frozenset(
    {
        "textures/common/trigger",
        "textures/base_wall/minwall8",
        "textures/base_wall/minwall8blu",
        "textures/base_floor/conc_panel02",
        "textures/base_floor/grill_floor5",
        "textures/rock/lanrock1",
        "textures/rock/rock01",
        "textures/sj4_showcase/fuel_floor_oil",
        "textures/sj4_showcase/dam_masonry",
        "textures/sj4_showcase/containment_glass",
        "textures/sj4_showcase/buoyant_wood",
        "textures/sj4_showcase/fluid_water",
        "textures/sj4_showcase/fluid_slime",
        "textures/sj4_showcase/fluid_oil",
        "textures/sj4_showcase/fluid_lava",
    }
)

MAT_CONCRETE = "textures/base_floor/conc_panel02"
MAT_GRILL = "textures/base_floor/grill_floor5"
MAT_WALL = "textures/base_wall/minwall8"
MAT_WALL_BLU = "textures/base_wall/minwall8blu"
MAT_ROCK_DARK = "textures/rock/rock01"
MAT_ROCK_DAM = "textures/rock/lanrock1"
MAT_TRIGGER = "textures/common/trigger"

MAT_FUEL_OIL = "textures/sj4_showcase/fuel_floor_oil"
MAT_DAM_MASONRY = "textures/sj4_showcase/dam_masonry"
MAT_CONT_GLASS = "textures/sj4_showcase/containment_glass"
MAT_BUOYANT_WOOD = "textures/sj4_showcase/buoyant_wood"
MAT_FLUID_WATER = "textures/sj4_showcase/fluid_water"
MAT_FLUID_SLIME = "textures/sj4_showcase/fluid_slime"
MAT_FLUID_OIL = "textures/sj4_showcase/fluid_oil"
MAT_FLUID_LAVA = "textures/sj4_showcase/fluid_lava"

# Interior void-sealed air envelope (enclosed by 64u-thick outer worldspawn shell).
INTERIOR_MIN: Vec3 = (-1152.0, -1152.0, -64.0)
INTERIOR_MAX: Vec3 = (1152.0, 1152.0, 384.0)
SHELL_THICKNESS = 64.0


def fmt_num(val: float) -> str:
    if abs(val) < 1e-9:
        return "0"
    rounded = round(val)
    if abs(val - rounded) < 1e-6:
        return str(int(rounded))
    text = f"{val:.6f}".rstrip("0").rstrip(".")
    return "0" if text == "-0" else text


def fmt_vec3(v: Vec3) -> str:
    return f"{fmt_num(v[0])} {fmt_num(v[1])} {fmt_num(v[2])}"


@dataclass(frozen=True)
class AxialBrush:
    """Axis-aligned box brush stored in local/world coordinates matching Doom 3 brushDef3."""

    mins: Vec3
    maxs: Vec3
    materials: Dict[str, str]
    label: str = ""

    @staticmethod
    def uniform(
        x0: float,
        y0: float,
        z0: float,
        x1: float,
        y1: float,
        z1: float,
        material: str,
        label: str = "",
        face_overrides: Optional[Dict[str, str]] = None,
    ) -> "AxialBrush":
        mats = {
            "+z": material,
            "-z": material,
            "+x": material,
            "-x": material,
            "+y": material,
            "-y": material,
        }
        if face_overrides:
            for k, v in face_overrides.items():
                if k not in mats:
                    raise ValueError(f"Invalid face key '{k}' on brush '{label}'")
                mats[k] = v
        return AxialBrush(mins=(x0, y0, z0), maxs=(x1, y1, z1), materials=mats, label=label)

    def world_bounds(self, origin: Vec3 = (0.0, 0.0, 0.0)) -> Bounds:
        return (
            (self.mins[0] + origin[0], self.mins[1] + origin[1], self.mins[2] + origin[2]),
            (self.maxs[0] + origin[0], self.maxs[1] + origin[1], self.maxs[2] + origin[2]),
        )

    def planes(self) -> List[Tuple[float, float, float, float, str]]:
        """Return Doom 3 brushDef3 planes (nx, ny, nz, d, material) where n.x + d = 0."""
        x0, y0, z0 = self.mins
        x1, y1, z1 = self.maxs
        return [
            (0.0, 0.0, -1.0, z0, self.materials["-z"]),
            (0.0, 0.0, 1.0, -z1, self.materials["+z"]),
            (-1.0, 0.0, 0.0, x0, self.materials["-x"]),
            (1.0, 0.0, 0.0, -x1, self.materials["+x"]),
            (0.0, -1.0, 0.0, y0, self.materials["-y"]),
            (0.0, 1.0, 0.0, -y1, self.materials["+y"]),
        ]

    def to_map_text(self, prim_idx: int) -> str:
        lines = [
            f"// primitive {prim_idx}",
            "{",
            " brushDef3",
            " {",
        ]
        for nx, ny, nz, d, mat in self.planes():
            lines.append(
                f'  ( {fmt_num(nx)} {fmt_num(ny)} {fmt_num(nz)} {fmt_num(d)} ) '
                f'{TEX_MAT_DEFAULT} "{mat}" 0 0 0'
            )
        lines.append(" }")
        lines.append("}")
        return "\n".join(lines)


@dataclass
class MapEntity:
    classname: str
    epairs: List[Tuple[str, str]] = field(default_factory=list)
    brushes: List[AxialBrush] = field(default_factory=list)
    comment: str = ""

    def get_key(self, key: str) -> Optional[str]:
        key_lower = key.lower()
        for k, v in self.epairs:
            if k.lower() == key_lower:
                return v
        return None

    def origin(self) -> Vec3:
        raw = self.get_key("origin")
        if not raw:
            return (0.0, 0.0, 0.0)
        parts = [float(x) for x in raw.split()]
        if len(parts) != 3:
            raise ValueError(f"Malformed origin '{raw}' on {self.classname}")
        return (parts[0], parts[1], parts[2])

    def to_map_text(self, ent_idx: int) -> str:
        header = f"// entity {ent_idx}"
        if self.comment:
            header += f" ({self.comment})"
        lines = [header, "{", f'"classname" "{self.classname}"']
        for k, v in self.epairs:
            lines.append(f'"{k}" "{v}"')
        for p_idx, b in enumerate(self.brushes):
            lines.append(b.to_map_text(p_idx))
        lines.append("}")
        return "\n".join(lines)


# ---------------------------------------------------------------------------
# Map Construction: "UAC Hydro-Chem Sector 4"
# ---------------------------------------------------------------------------


def build_worldspawn() -> MapEntity:
    ws = MapEntity(
        classname="worldspawn",
        epairs=[("def_player", "sj4_player_doommarine")],
        comment="Airtight 64u structural shell + 16u-aligned 4-bay facility",
    )
    b = ws.brushes.append

    # 1. Outer 64u airtight void-sealing box around [-1152..1152] x [-1152..1152] x [-64..384]
    b(AxialBrush.uniform(-1216, -1216, -128, 1216, 1216, -64, MAT_CONCRETE, "outer_subfloor"))
    b(AxialBrush.uniform(-1216, -1216, 384, 1216, 1216, 448, MAT_WALL, "outer_roof"))
    b(AxialBrush.uniform(-1216, -1216, -64, -1152, 1216, 384, MAT_WALL, "outer_west_wall"))
    b(AxialBrush.uniform(1152, -1216, -64, 1216, 1216, 384, MAT_WALL, "outer_east_wall"))
    b(AxialBrush.uniform(-1152, -1216, -64, 1152, -1152, 384, MAT_WALL, "outer_south_wall"))
    b(AxialBrush.uniform(-1152, 1152, -64, 1152, 1216, 384, MAT_WALL, "outer_north_wall"))

    # 2. Eight solid corner/wing-flank blocks partitioning the cruciform 4-bay footprint
    b(AxialBrush.uniform(-1152, 512, -64, -384, 1152, 384, MAT_WALL, "corner_nw_fill"))
    b(AxialBrush.uniform(384, 512, -64, 1152, 1152, 384, MAT_WALL, "corner_ne_fill"))
    b(AxialBrush.uniform(-1152, -1152, -64, -384, -512, 384, MAT_WALL, "corner_sw_fill"))
    b(AxialBrush.uniform(384, -1152, -64, 1152, -512, 384, MAT_WALL, "corner_se_fill"))
    b(AxialBrush.uniform(512, -512, -64, 1152, -384, 384, MAT_WALL, "flank_es_fill"))
    b(AxialBrush.uniform(512, 384, -64, 1152, 512, 384, MAT_WALL, "flank_en_fill"))
    b(AxialBrush.uniform(-1152, -512, -64, -512, -384, 384, MAT_WALL, "flank_ws_fill"))
    b(AxialBrush.uniform(-1152, 384, -64, -512, 512, 384, MAT_WALL, "flank_wn_fill"))

    # 3. Central Hub: X = [-512..512], Y = [-512..512], interior Z = [0..320]
    b(AxialBrush.uniform(-512, -512, -64, 512, 512, 0, MAT_CONCRETE, "hub_floor"))
    b(AxialBrush.uniform(-512, -512, 320, 512, 512, 384, MAT_WALL, "hub_ceiling_trim"))

    # North archway (Y = [480..512], open portal X = [-192..192], Z = [0..256])
    b(AxialBrush.uniform(-512, 480, 0, -192, 512, 320, MAT_WALL_BLU, "hub_arch_n_left"))
    b(AxialBrush.uniform(192, 480, 0, 512, 512, 320, MAT_WALL_BLU, "hub_arch_n_right"))
    b(AxialBrush.uniform(-192, 480, 256, 192, 512, 320, MAT_WALL_BLU, "hub_arch_n_lintel"))

    # South archway (Y = [-512..-480], open portal X = [-192..192], Z = [0..256])
    b(AxialBrush.uniform(-512, -512, 0, -192, -480, 320, MAT_WALL_BLU, "hub_arch_s_left"))
    b(AxialBrush.uniform(192, -512, 0, 512, -480, 320, MAT_WALL_BLU, "hub_arch_s_right"))
    b(AxialBrush.uniform(-192, -512, 256, 192, -480, 320, MAT_WALL_BLU, "hub_arch_s_lintel"))

    # East archway (X = [480..512], Y = [-480..480], open portal Y = [-192..192], Z = [0..256])
    b(AxialBrush.uniform(480, -480, 0, 512, -192, 320, MAT_WALL_BLU, "hub_arch_e_south"))
    b(AxialBrush.uniform(480, 192, 0, 512, 480, 320, MAT_WALL_BLU, "hub_arch_e_north"))
    b(AxialBrush.uniform(480, -192, 256, 512, 192, 320, MAT_WALL_BLU, "hub_arch_e_lintel"))

    # West archway (X = [-512..-480], Y = [-480..480], open portal Y = [-192..192], Z = [0..256])
    b(AxialBrush.uniform(-512, -480, 0, -480, -192, 320, MAT_WALL_BLU, "hub_arch_w_south"))
    b(AxialBrush.uniform(-512, 192, 0, -480, 480, 320, MAT_WALL_BLU, "hub_arch_w_north"))
    b(AxialBrush.uniform(-512, -192, 256, -480, 192, 320, MAT_WALL_BLU, "hub_arch_w_lintel"))

    # Hub Armory Rack Plinth (16u steppable) & Telemetry Console Pad
    b(AxialBrush.uniform(-144, -48, 0, 144, 16, 16, MAT_WALL_BLU, "hub_armory_table"))
    b(AxialBrush.uniform(176, -48, 0, 240, 16, 16, MAT_GRILL, "hub_telemetry_plinth"))

    # 4. Bay 1 (North): X = [-384..384], Y = [512..1152]
    # Observation deck (Y = [512..640]), parapet, sluice pad, and 16u steps to +32u catwalk
    b(AxialBrush.uniform(-384, 512, -64, 384, 640, 0, MAT_CONCRETE, "bay1_obs_deck_floor"))
    b(AxialBrush.uniform(-384, 624, 0, 256, 640, 32, MAT_WALL_BLU, "bay1_obs_parapet"))
    b(AxialBrush.uniform(96, 560, 0, 160, 624, 16, MAT_GRILL, "bay1_sluice_pad_plinth"))
    b(AxialBrush.uniform(256, 576, 0, 384, 608, 16, MAT_GRILL, "bay1_catwalk_step1"))
    b(AxialBrush.uniform(256, 608, 0, 384, 640, 32, MAT_GRILL, "bay1_catwalk_step2"))

    # Lower monster flood trench (Y = [640..928], Z = -48 floor) + East 32u dry bypass catwalk
    b(AxialBrush.uniform(-384, 640, -64, 256, 928, -48, MAT_ROCK_DARK, "bay1_trench_floor"))
    b(AxialBrush.uniform(256, 640, -64, 384, 928, 32, MAT_GRILL, "bay1_dry_catwalk"))

    # 16u stepped escape stairs from trench (Z = -48) up to dry bypass catwalk (Z = +32)
    b(AxialBrush.uniform(192, 768, -48, 256, 800, -32, MAT_ROCK_DAM, "bay1_trench_stair1"))
    b(AxialBrush.uniform(192, 800, -48, 256, 832, -16, MAT_ROCK_DAM, "bay1_trench_stair2"))
    b(AxialBrush.uniform(192, 832, -48, 256, 864, 0, MAT_ROCK_DAM, "bay1_trench_stair3"))
    b(AxialBrush.uniform(192, 864, -48, 256, 896, 16, MAT_ROCK_DAM, "bay1_trench_stair4"))
    b(AxialBrush.uniform(192, 896, -48, 256, 928, 32, MAT_ROCK_DAM, "bay1_trench_stair5"))

    # Dam structural wall & piers (Y = [928..944]) anchoring bay1_masonry_dam & bay1_sluice_door
    b(AxialBrush.uniform(-384, 928, -64, 384, 944, 32, MAT_ROCK_DAM, "bay1_dam_sill"))
    b(AxialBrush.uniform(-384, 928, 32, -288, 944, 288, MAT_WALL, "bay1_dam_pier_left"))
    b(AxialBrush.uniform(-64, 928, 32, 64, 944, 288, MAT_WALL, "bay1_dam_pier_center"))
    b(AxialBrush.uniform(192, 928, 32, 384, 944, 288, MAT_WALL, "bay1_dam_pier_right"))
    b(AxialBrush.uniform(-384, 928, 288, 384, 944, 384, MAT_WALL, "bay1_dam_header"))
    # Sluice gate front valence (Y = [912..928], Z = [160..288]) sealing upper gate housing
    b(AxialBrush.uniform(64, 912, 160, 192, 928, 288, MAT_WALL_BLU, "bay1_sluice_valence"))

    # Upper two-chamber reservoir basin (Y = [944..1152], floor at Z = +32)
    b(AxialBrush.uniform(-384, 944, -64, 384, 1152, 32, MAT_ROCK_DAM, "bay1_reservoir_floor"))
    b(AxialBrush.uniform(-384, 944, 32, -352, 1152, 288, MAT_ROCK_DAM, "bay1_reservoir_west"))
    b(AxialBrush.uniform(-32, 944, 32, 32, 1136, 224, MAT_ROCK_DAM, "bay1_reservoir_divider"))
    b(AxialBrush.uniform(256, 944, 32, 384, 1152, 288, MAT_ROCK_DAM, "bay1_reservoir_east"))
    b(AxialBrush.uniform(-352, 1136, 32, 256, 1152, 288, MAT_ROCK_DAM, "bay1_reservoir_north"))

    # 5. Bay 2 (East): X = [512..1152], Y = [-384..384]
    # Firing line deck (X = [512..704]) with PG1 fuel_floor_oil dry runway strip
    b(AxialBrush.uniform(512, -384, -64, 704, -96, 0, MAT_CONCRETE, "bay2_deck_south"))
    b(AxialBrush.uniform(512, -96, -64, 576, -32, 0, MAT_CONCRETE, "bay2_runway_lead"))
    b(AxialBrush.uniform(576, -96, -64, 704, -32, 0, MAT_FUEL_OIL, "bay2_fuel_runway_z0"))
    b(AxialBrush.uniform(512, -32, -64, 704, 384, 0, MAT_CONCRETE, "bay2_deck_north"))
    b(AxialBrush.uniform(560, -288, 0, 640, -208, 16, MAT_GRILL, "bay2_douse_pad_plinth"))

    # Basin West rim & 16u fuel step (X = [704..768]) meeting floating oil at Z = -16
    b(AxialBrush.uniform(704, -384, -64, 768, -96, 0, MAT_CONCRETE, "bay2_rim_west_south"))
    b(AxialBrush.uniform(752, -256, 0, 768, -96, 16, MAT_WALL, "bay2_curb_west_south"))
    b(AxialBrush.uniform(704, -96, -64, 768, -32, -16, MAT_FUEL_OIL, "bay2_fuel_runway_zm16"))
    b(AxialBrush.uniform(704, -32, -64, 768, 384, 0, MAT_CONCRETE, "bay2_rim_west_north"))
    b(AxialBrush.uniform(752, -32, 0, 768, 128, 16, MAT_WALL, "bay2_curb_west_north"))
    b(AxialBrush.uniform(736, 128, 0, 768, 352, 128, MAT_ROCK_DAM, "bay2_crucible_wall_west"))

    # Stratified basin (X = [768..1056], Y = [-256..128], floor is outer_subfloor Z = -64)
    b(AxialBrush.uniform(768, -384, -64, 1056, -256, 0, MAT_CONCRETE, "bay2_rim_south"))
    b(AxialBrush.uniform(768, -272, 0, 1056, -256, 16, MAT_WALL, "bay2_curb_south"))

    # Crucible containment sill & side piers (X = [768..1056], Y = [128..144])
    b(AxialBrush.uniform(768, 128, -64, 1056, 144, 0, MAT_ROCK_DAM, "bay2_crucible_sill"))
    b(AxialBrush.uniform(768, 128, 0, 800, 144, 128, MAT_ROCK_DAM, "bay2_glass_pier_west"))
    b(AxialBrush.uniform(1024, 128, 0, 1056, 144, 128, MAT_ROCK_DAM, "bay2_glass_pier_east"))

    # Raised lava crucible floor & north retaining wall (X = [768..1056], Y = [144..384])
    b(AxialBrush.uniform(768, 144, -64, 1056, 320, 0, MAT_ROCK_DAM, "bay2_crucible_floor"))
    b(AxialBrush.uniform(768, 320, -64, 1056, 384, 0, MAT_CONCRETE, "bay2_rim_north"))
    b(AxialBrush.uniform(768, 320, 0, 1056, 352, 128, MAT_ROCK_DAM, "bay2_crucible_wall_north"))

    # East basin walkway & retaining walls (X = [1056..1152])
    b(AxialBrush.uniform(1056, -384, -64, 1152, 384, 0, MAT_CONCRETE, "bay2_rim_east"))
    b(AxialBrush.uniform(1056, -256, 0, 1072, 128, 16, MAT_WALL, "bay2_curb_east"))
    b(AxialBrush.uniform(1056, 128, 0, 1088, 352, 128, MAT_ROCK_DAM, "bay2_crucible_wall_east"))

    # 6. Bay 3 (South): X = [-384..384], Y = [-1152..-512]
    # West Refill & Slosh Hall (X = [-384..96])
    b(AxialBrush.uniform(-384, -768, -64, 96, -512, 0, MAT_CONCRETE, "bay3_west_north_floor"))
    b(AxialBrush.uniform(-352, -672, 0, -192, -608, 32, MAT_WALL_BLU, "bay3_container_bench"))
    b(AxialBrush.uniform(-48, -688, 0, 48, -624, 16, MAT_GRILL, "bay3_slosh_chicane_step"))

    # Middle refill band (Y = [-928..-768]): sunken dipping pool + spout catch grate
    b(AxialBrush.uniform(-384, -928, -64, -352, -768, 0, MAT_CONCRETE, "bay3_pool_west_rim"))
    b(AxialBrush.uniform(-352, -928, -64, -192, -768, -48, MAT_CONCRETE, "bay3_dip_pool_floor"))
    b(AxialBrush.uniform(-224, -928, -48, -192, -768, -16, MAT_GRILL, "bay3_dip_pool_step"))
    b(AxialBrush.uniform(-192, -928, -64, -160, -768, 0, MAT_CONCRETE, "bay3_pool_spout_divider"))
    b(AxialBrush.uniform(-160, -928, -64, -64, -832, -16, MAT_GRILL, "bay3_spout_catch_floor"))
    b(AxialBrush.uniform(-160, -832, -64, -64, -768, 0, MAT_CONCRETE, "bay3_spout_north_floor"))
    b(AxialBrush.uniform(-64, -928, -64, 96, -768, 0, MAT_CONCRETE, "bay3_spout_east_floor"))
    b(AxialBrush.uniform(-384, -1152, -64, 96, -928, 0, MAT_CONCRETE, "bay3_west_south_floor"))

    # East Two-Stage Vault Suite (X = [96..384])
    # Stage A scale anteroom (Y = [-784..-512])
    b(AxialBrush.uniform(96, -784, -64, 384, -512, 0, MAT_CONCRETE, "bay3_stage_a_floor"))

    # Inner gate partition & horizontal sliding door pocket (Y = [-816..-768])
    b(AxialBrush.uniform(288, -784, 0, 384, -768, 128, MAT_WALL_BLU, "bay3_gate_pocket_north"))
    b(AxialBrush.uniform(96, -800, -64, 384, -784, 0, MAT_CONCRETE, "bay3_gate_sill_floor"))
    b(AxialBrush.uniform(96, -800, 0, 192, -784, 384, MAT_WALL_BLU, "bay3_gate_jamb_west"))
    b(AxialBrush.uniform(192, -800, 128, 384, -784, 384, MAT_WALL_BLU, "bay3_gate_lintel"))
    b(AxialBrush.uniform(288, -816, 0, 384, -800, 128, MAT_WALL_BLU, "bay3_gate_pocket_south"))
    b(AxialBrush.uniform(288, -816, 128, 384, -800, 384, MAT_WALL_BLU, "bay3_gate_pocket_s_cap"))
    b(AxialBrush.uniform(288, -784, 128, 384, -768, 384, MAT_WALL_BLU, "bay3_gate_pocket_n_cap"))

    # West security wall enclosing Stage B + Reward Vault (X = [96..112], Y = [-1152..-800])
    b(AxialBrush.uniform(96, -1152, -64, 112, -800, 0, MAT_CONCRETE, "bay3_suite_west_base"))
    b(AxialBrush.uniform(96, -1152, 0, 112, -800, 384, MAT_WALL_BLU, "bay3_suite_west_wall"))

    # Stage B receiving chamber (X = [112..384], Y = [-1024..-800]) with [64x64x32] basin
    b(AxialBrush.uniform(112, -880, -64, 288, -800, 0, MAT_CONCRETE, "bay3_stage_b_floor_nw"))
    b(AxialBrush.uniform(288, -816, -64, 384, -800, 0, MAT_CONCRETE, "bay3_gate_pocket_s_base"))
    b(AxialBrush.uniform(288, -880, -64, 384, -816, 0, MAT_CONCRETE, "bay3_stage_b_floor_ne"))
    b(AxialBrush.uniform(112, -944, -64, 208, -880, 0, MAT_CONCRETE, "bay3_stage_b_floor_w"))
    b(AxialBrush.uniform(208, -944, -64, 272, -880, -32, MAT_GRILL, "bay3_goal_basin_floor"))
    b(AxialBrush.uniform(272, -944, -64, 384, -880, 0, MAT_CONCRETE, "bay3_stage_b_floor_e"))
    b(AxialBrush.uniform(112, -1024, -64, 384, -944, 0, MAT_CONCRETE, "bay3_stage_b_floor_s"))
    # Vault door upper valence (Y = [-1024..-1008], Z = [128..256]) sealing vertical door housing
    b(AxialBrush.uniform(192, -1024, 128, 288, -1008, 256, MAT_WALL_BLU, "bay3_vault_valence"))

    # Reward Vault wall & chamber (X = [112..384], Y = [-1152..-1024])
    b(AxialBrush.uniform(112, -1040, -64, 384, -1024, 0, MAT_CONCRETE, "bay3_vault_sill_floor"))
    b(AxialBrush.uniform(112, -1040, 0, 192, -1024, 384, MAT_WALL_BLU, "bay3_vault_jamb_west"))
    b(AxialBrush.uniform(192, -1040, 256, 288, -1024, 384, MAT_WALL_BLU, "bay3_vault_lintel"))
    b(AxialBrush.uniform(288, -1040, 0, 384, -1024, 384, MAT_WALL_BLU, "bay3_vault_jamb_east"))
    b(AxialBrush.uniform(112, -1152, -64, 384, -1040, 0, MAT_CONCRETE, "bay3_vault_room_floor"))
    b(AxialBrush.uniform(208, -1120, 0, 272, -1072, 16, MAT_GRILL, "bay3_bfg_pedestal"))

    # 7. Bay 4 (West): X = [-1152..-512], Y = [-384..384]
    b(AxialBrush.uniform(-704, -384, -64, -512, 384, 0, MAT_CONCRETE, "bay4_deck_floor"))
    b(AxialBrush.uniform(-672, -128, 0, -608, 128, 32, MAT_WALL_BLU, "bay4_flask_table"))

    # Pit transition curb & 16u access step (X = [-736..-704])
    b(AxialBrush.uniform(-736, -384, -64, -704, -288, 0, MAT_CONCRETE, "bay4_rim_se"))
    b(AxialBrush.uniform(-736, -288, -64, -704, 192, 0, MAT_CONCRETE, "bay4_curb_base"))
    b(AxialBrush.uniform(-736, -288, 0, -704, 192, 16, MAT_WALL_BLU, "bay4_curb_parapet"))
    b(AxialBrush.uniform(-736, 192, -64, -704, 288, -16, MAT_GRILL, "bay4_pit_step"))
    b(AxialBrush.uniform(-736, 288, -64, -704, 384, 0, MAT_CONCRETE, "bay4_rim_ne"))

    # Sunken target pit (X = [-1088..-736], Y = [-288..288], Z = -32 floor) & perimeter rims
    b(AxialBrush.uniform(-1152, -384, -64, -736, -288, 0, MAT_CONCRETE, "bay4_rim_south"))
    b(AxialBrush.uniform(-1152, 288, -64, -736, 384, 0, MAT_CONCRETE, "bay4_rim_north"))
    b(AxialBrush.uniform(-1152, -288, -64, -1088, 288, 0, MAT_CONCRETE, "bay4_rim_west"))
    b(AxialBrush.uniform(-1088, -288, -64, -736, 288, -32, MAT_CONCRETE, "bay4_pit_floor"))

    return ws


def make_point_entity(
    classname: str,
    origin: Vec3,
    name: Optional[str] = None,
    extra: Sequence[Tuple[str, str]] = (),
    comment: str = "",
) -> MapEntity:
    epairs: List[Tuple[str, str]] = []
    if name:
        epairs.append(("name", name))
    epairs.append(("origin", fmt_vec3(origin)))
    epairs.extend(extra)
    return MapEntity(classname=classname, epairs=epairs, comment=comment)


def make_moveable_brick(
    name: str,
    center: Vec3,
    half_extents: Vec3,
    material: str,
    density: float,
    friction: float = 0.45,
    bouncyness: float = 0.1,
    comment: str = "",
) -> MapEntity:
    hx, hy, hz = half_extents
    brush = AxialBrush.uniform(-hx, -hy, -hz, hx, hy, hz, material, label=name)
    return MapEntity(
        classname="moveable_base_brick",
        epairs=[
            ("name", name),
            ("model", name),
            ("origin", fmt_vec3(center)),
            ("density", fmt_num(density)),
            ("friction", fmt_num(friction)),
            ("bouncyness", fmt_num(bouncyness)),
        ],
        brushes=[brush],
        comment=comment,
    )


def build_showcase_entities() -> List[MapEntity]:
    entities: List[MapEntity] = [build_worldspawn()]
    add = entities.append

    # -----------------------------------------------------------------------
    # Central Hub: Spawn, Global Fluid Config, Armory Plinth & Telemetry Pad
    # -----------------------------------------------------------------------
    add(
        make_point_entity(
            "info_player_start",
            (0, -160, 0),
            name="player_start_hub",
            extra=[("angle", "90")],
            comment="Faces North directly toward hub_weapon_grabber on Armory Plinth & Bay 1",
        )
    )
    add(
        make_point_entity(
            "info_fluid",
            (0, 0, 160),
            name="sj4_fluid_controller",
            extra=[
                ("max_active_cells", "64000"),
                ("reach", "8"),
                ("film_drying", "1"),
            ],
            comment="Global 16u fluid grid budget & blood-water reach config",
        )
    )

    # Armory weapons (front row Y = -32, 56u spacing) & ammo/medkits (back row Y = 0)
    # seated flush on steppable 16u hub_armory_table (top Z = 16)
    armory_items = [
        ("weapon_grabber", "hub_weapon_grabber", (0, -32, 16)),
        ("weapon_shotgun", "hub_weapon_shotgun", (-56, -32, 16)),
        ("weapon_plasmagun", "hub_weapon_plasmagun", (56, -32, 16)),
        ("weapon_rocketlauncher", "hub_weapon_rl", (-112, -32, 16)),
        ("weapon_handgrenade", "hub_weapon_grenade", (112, -32, 16)),
        ("item_medkit", "hub_medkit_1", (-112, 0, 16)),
        ("ammo_shells_large", "hub_ammo_shells", (-56, 0, 16)),
        ("ammo_cells_large", "hub_ammo_cells", (0, 0, 16)),
        ("ammo_rockets_large", "hub_ammo_rockets", (56, 0, 16)),
        ("item_medkit", "hub_medkit_2", (112, 0, 16)),
    ]
    for cls, item_name, pos in armory_items:
        add(make_point_entity(cls, pos, name=item_name, comment="Hub armory plinth"))

    # Hub live telemetry walk-on pad
    add(
        MapEntity(
            classname="trigger_multiple",
            epairs=[
                ("name", "hub_telemetry_pad"),
                ("model", "hub_telemetry_pad"),
                ("wait", "3.0"),
                ("call", "sj4_print_telemetry"),
            ],
            brushes=[AxialBrush.uniform(176, -48, 16, 240, 16, 80, MAT_TRIGGER, "hub_telemetry_pad")],
            comment="Prints live SJ4 fluid/container telemetry to console",
        )
    )

    # -----------------------------------------------------------------------
    # Bay 1 (North): Masonry Dam, Sluice Gate, Buoyant Crates & Monster Trench
    # -----------------------------------------------------------------------
    add(
        MapEntity(
            classname="func_destruct_masonry",
            epairs=[
                ("name", "bay1_masonry_dam"),
                ("break_mode", "supported"),
                ("require_support", "1"),
                ("piece_count", "18"),
                ("fracture_seed", "401"),
                ("health", "35"),
                ("min_damage", "8"),
                ("fluid_seal", "1"),
            ],
            brushes=[
                AxialBrush.uniform(-288, 928, 32, -64, 944, 160, MAT_DAM_MASONRY, "bay1_masonry_dam")
            ],
            comment="Bay 1 supported masonry breach wall (1.8x density chunks sink)",
        )
    )

    add(
        MapEntity(
            classname="func_door",
            epairs=[
                ("name", "bay1_sluice_door"),
                ("model", "bay1_sluice_door"),
                ("movedir", "-1"),
                ("lip", "8"),
                ("speed", "160"),
                ("wait", "-1"),
                ("no_touch", "1"),
            ],
            brushes=[
                AxialBrush.uniform(64, 928, 32, 192, 944, 160, MAT_WALL_BLU, "bay1_sluice_door")
            ],
            comment="Bay 1 vertical lift FluidAperture sluice gate",
        )
    )

    # Walk-on observation deck sluice control pad + shootable button seated flush on parapet
    add(
        MapEntity(
            classname="trigger_multiple",
            epairs=[
                ("name", "bay1_sluice_pad"),
                ("model", "bay1_sluice_pad"),
                ("wait", "4.5"),
                ("call", "sj4_toggle_sluice"),
            ],
            brushes=[AxialBrush.uniform(96, 560, 16, 160, 624, 80, MAT_TRIGGER, "bay1_sluice_pad")],
            comment="Bay 1 walk-on sluice gate toggle pad",
        )
    )
    add(
        make_point_entity(
            "trigger_relay",
            (128, 632, 96),
            name="bay1_sluice_relay",
            extra=[("call", "sj4_toggle_sluice")],
            comment="Relay fired by shootable sluice button",
        )
    )
    add(
        MapEntity(
            classname="func_damagable",
            epairs=[
                ("name", "bay1_sluice_shoot_btn"),
                ("model", "bay1_sluice_shoot_btn"),
                ("health", "1"),
                ("count", "-1"),
                ("wait", "1.5"),
                ("target", "bay1_sluice_relay"),
            ],
            brushes=[
                AxialBrush.uniform(112, 624, 32, 144, 640, 64, MAT_GRILL, "bay1_sluice_shoot_btn")
            ],
            comment="Shootable relay button seated flush on Bay 1 observation parapet",
        )
    )

    # Two-chamber upper reservoir fluids: deep toxic slime (left) & water (right)
    add(
        MapEntity(
            classname="func_fluid_slime",
            epairs=[
                ("name", "bay1_reservoir_slime"),
                ("element", "slime"),
            ],
            brushes=[
                AxialBrush.uniform(-352, 944, 32, -32, 1136, 128, MAT_FLUID_SLIME, "bay1_reservoir_slime")
            ],
            comment="Bay 1 left reservoir chamber (96u deep toxic slime)",
        )
    )
    add(
        MapEntity(
            classname="func_fluid_water",
            epairs=[
                ("name", "bay1_reservoir_water"),
                ("element", "water"),
            ],
            brushes=[
                AxialBrush.uniform(32, 944, 32, 256, 1136, 128, MAT_FLUID_WATER, "bay1_reservoir_water")
            ],
            comment="Bay 1 right reservoir chamber (96u deep water behind sluice gate)",
        )
    )

    # Buoyant wooden crates (density 0.002 -> ~65.5 lb crates / ~32.8 lb raft; float high while 1.8x masonry chunks sink and stay grabbable under the 100 lb Grabber cap; +1u DropToFloor clearance over Z = -48 trench floor)
    bay1_crates = [
        ("bay1_wood_crate_1", (-256, 784, -31), (16, 16, 16)),
        ("bay1_wood_crate_2", (-144, 832, -31), (16, 16, 16)),
        ("bay1_wood_crate_3", (96, 816, -31), (16, 16, 16)),
        ("bay1_wood_raft_1", (0, 720, -39), (16, 16, 8)),
    ]
    for cname, cpos, chext in bay1_crates:
        add(
            make_moveable_brick(
                name=cname,
                center=cpos,
                half_extents=chext,
                material=MAT_BUOYANT_WOOD,
                density=0.002,
                comment="Bay 1 buoyant wooden crate/raft (floats in rising flood)",
            )
        )

    # Monsters in lower flood trench (with adjacent +32u dry catwalk route via 16u stairs)
    add(
        make_point_entity(
            "monster_zsec_pistol",
            (-192, 720, -48),
            name="bay1_trench_zsec",
            extra=[("angle", "270"), ("ambush", "1")],
            comment="Bay 1 flood trench zombie security pistol target",
        )
    )
    add(
        make_point_entity(
            "monster_demon_imp",
            (64, 736, -48),
            name="bay1_trench_imp",
            extra=[("angle", "270"), ("ambush", "1")],
            comment="Bay 1 flood trench demon imp (tests slime damage & FL4-A2 AAS veto)",
        )
    )

    # -----------------------------------------------------------------------
    # Bay 2 (East): Stratified Oil-on-Water, PG1 Fuel Trail, Lava Boil & Douse
    # -----------------------------------------------------------------------
    add(
        MapEntity(
            classname="func_fluid_water",
            epairs=[
                ("name", "bay2_basin_water"),
                ("element", "water"),
            ],
            brushes=[
                AxialBrush.uniform(768, -256, -64, 1056, 128, -32, MAT_FLUID_WATER, "bay2_basin_water")
            ],
            comment="Bay 2 lower stratified water layer (z = -64..-32)",
        )
    )
    add(
        MapEntity(
            classname="func_fluid_oil",
            epairs=[
                ("name", "bay2_basin_oil"),
                ("element", "oil"),
            ],
            brushes=[
                AxialBrush.uniform(768, -256, -32, 1056, 128, -16, MAT_FLUID_OIL, "bay2_basin_oil")
            ],
            comment="Bay 2 upper stratified floating oil layer (z = -32..-16)",
        )
    )

    # Breakable containment glass holding back molten lava crucible
    add(
        MapEntity(
            classname="func_destruct_glass",
            epairs=[
                ("name", "bay2_lava_glass"),
                ("piece_count", "14"),
                ("fracture_seed", "202"),
                ("health", "15"),
                ("min_damage", "2"),
                ("fluid_seal", "1"),
            ],
            brushes=[
                AxialBrush.uniform(800, 128, 0, 1024, 144, 96, MAT_CONT_GLASS, "bay2_lava_glass")
            ],
            comment="Bay 2 breakable containment pane holding molten lava",
        )
    )
    add(
        MapEntity(
            classname="func_fluid_lava",
            epairs=[
                ("name", "bay2_crucible_lava"),
                ("element", "lava"),
                ("temperature", "1100"),
            ],
            brushes=[
                AxialBrush.uniform(768, 144, 0, 1056, 320, 64, MAT_FLUID_LAVA, "bay2_crucible_lava")
            ],
            comment="Bay 2 raised lava crucible (spills into water -> steam + boil)",
        )
    )

    # Overhead douse spout, floor sump drain & walk-in control pad
    add(
        make_point_entity(
            "func_fluid_source",
            (912, -64, 256),
            name="bay2_douse_spout",
            extra=[
                ("element", "water"),
                ("start_on", "0"),
                ("rate_u3_s", "16384"),
                ("velocity", "0 0 -160"),
            ],
            comment="Bay 2 overhead water douse emitter",
        )
    )
    add(
        make_point_entity(
            "func_fluid_drain",
            (912, -64, -48),
            name="bay2_sump_drain",
            extra=[
                ("element", "any"),
                ("rate_u3_s", "24576"),
                ("drain_radius", "208"),
                ("start_on", "0"),
            ],
            comment="Bay 2 basin floor sump drain",
        )
    )
    add(
        MapEntity(
            classname="trigger_multiple",
            epairs=[
                ("name", "bay2_douse_pad"),
                ("model", "bay2_douse_pad"),
                ("wait", "4.5"),
                ("call", "sj4_toggle_douse"),
            ],
            brushes=[AxialBrush.uniform(560, -288, 16, 640, -208, 80, MAT_TRIGGER, "bay2_douse_pad")],
            comment="Bay 2 walk-in control pad toggling overhead douse & floor sump",
        )
    )

    # -----------------------------------------------------------------------
    # Bay 3 (South): Handheld Containers, Dip/Spout Refill & Two-Stage Vault
    # -----------------------------------------------------------------------
    add(
        make_point_entity(
            "moveable_water_bucket",
            (-312, -640, 46),
            name="bay3_bucket_1",
            extra=[("initial_fill_pct", "0.25")],
            comment="4.0 gal open hollow bucket (25% initial fill -> refill at pool/spout)",
        )
    )
    add(
        make_point_entity(
            "moveable_water_bucket",
            (-264, -640, 46),
            name="bay3_bucket_2",
            extra=[("initial_fill_pct", "0.85")],
            comment="4.0 gal open hollow bucket (85% initial fill -> ready for slosh carry)",
        )
    )
    add(
        make_point_entity(
            "moveable_oil_can",
            (-216, -640, 46),
            name="bay3_oil_can_1",
            extra=[("initial_fill_pct", "0.80")],
            comment="2.0 gal open oil canister (tests element filtering & flammable spill)",
        )
    )

    # Sunken dipping pool (split cleanly around the Z = [-48..-16] step so 0 solid overlap)
    add(
        MapEntity(
            classname="func_fluid_water",
            epairs=[
                ("name", "bay3_dip_pool"),
                ("element", "water"),
            ],
            brushes=[
                AxialBrush.uniform(-352, -928, -48, -224, -768, 0, MAT_FLUID_WATER, "bay3_dip_pool_deep"),
                AxialBrush.uniform(-224, -928, -16, -192, -768, 0, MAT_FLUID_WATER, "bay3_dip_pool_step_water"),
            ],
            comment="Bay 3 sunken water dipping pool",
        )
    )

    # Continuous 60 GPM overhead refill spout (1.0 gal/s -> +2 gal inside 3s Grabber hold) + recessed sink overflow drain
    add(
        make_point_entity(
            "func_fluid_source",
            (-112, -880, 96),
            name="bay3_refill_spout",
            extra=[
                ("element", "water"),
                ("rate_gpm", "60"),
                ("start_on", "1"),
                ("velocity", "0 0 -80"),
            ],
            comment="Bay 3 continuous 60 GPM overhead water refill faucet",
        )
    )
    add(
        make_point_entity(
            "func_fluid_drain",
            (-112, -880, -8),
            name="bay3_spout_overflow_drain",
            extra=[
                ("element", "water"),
                ("rate_u3_s", "16384"),
                ("drain_radius", "40"),
                ("start_on", "1"),
            ],
            comment="Keeps recessed spout sink grate from overflowing Bay 3 floor",
        )
    )

    # Stage A: func_fluid_scale (>= 75% full water bucket opens bay3_inner_gate)
    add(
        MapEntity(
            classname="func_fluid_scale",
            epairs=[
                ("name", "bay3_scale_plate"),
                ("model", "bay3_scale_plate"),
                ("element", "water"),
                ("min_fill_pct", "0.75"),
                ("repeatable", "1"),
                ("fire_on_unsatisfy", "1"),
                ("target", "bay3_scale_relay"),
            ],
            brushes=[
                AxialBrush.uniform(
                    128,
                    -672,
                    0,
                    192,
                    -608,
                    16,
                    MAT_WALL_BLU,
                    "bay3_scale_plate",
                    face_overrides={"+z": MAT_GRILL},
                )
            ],
            comment="Stage A scale pedestal requiring >= 75% full water container",
        )
    )
    add(
        make_point_entity(
            "trigger_relay",
            (160, -640, 64),
            name="bay3_scale_relay",
            extra=[("call", "sj4_on_scale_change")],
            comment="Stage A scale transition relay -> sj4_on_scale_change()",
        )
    )
    add(
        MapEntity(
            classname="func_door",
            epairs=[
                ("name", "bay3_inner_gate"),
                ("model", "bay3_inner_gate"),
                ("movedir", "0"),
                ("lip", "8"),
                ("speed", "240"),
                ("wait", "-1"),
                ("no_touch", "1"),
            ],
            brushes=[
                AxialBrush.uniform(192, -800, 0, 288, -784, 128, MAT_WALL_BLU, "bay3_inner_gate")
            ],
            comment="Stage A sliding security gate into Stage B basin chamber",
        )
    )

    # Stage B: info_fluid_goal monitoring [64x64x32] recessed basin (>= 2.0 gal water)
    add(
        make_point_entity(
            "info_fluid_goal",
            (240, -912, -16),
            name="bay3_basin_goal",
            extra=[
                ("element", "water"),
                ("target_gal", "2.0"),
                ("goal_radius", "48"),
                ("size", "64 64 48"),
                ("accept_containers", "1"),
                ("accept_world_grid", "1"),
                ("repeatable", "0"),
                ("target", "bay3_goal_relay"),
            ],
            comment="Stage B receiving basin goal (>= 2.0 gal water unlocks BFG vault)",
        )
    )
    add(
        make_point_entity(
            "trigger_relay",
            (240, -912, 64),
            name="bay3_goal_relay",
            extra=[("call", "sj4_on_basin_goal")],
            comment="Stage B goal completion relay -> sj4_on_basin_goal()",
        )
    )
    add(
        MapEntity(
            classname="func_door",
            epairs=[
                ("name", "bay3_vault_door"),
                ("model", "bay3_vault_door"),
                ("movedir", "-1"),
                ("lip", "8"),
                ("speed", "180"),
                ("wait", "-1"),
                ("no_touch", "1"),
            ],
            brushes=[
                AxialBrush.uniform(192, -1040, 0, 288, -1024, 128, MAT_WALL_BLU, "bay3_vault_door")
            ],
            comment="Stage B reward vault blast door",
        )
    )
    add(
        make_point_entity(
            "weapon_bfg",
            (224, -1096, 16),
            name="bay3_reward_bfg",
            comment="Stage B vault reward BFG-9000",
        )
    )
    add(
        make_point_entity(
            "ammo_bfg_small",
            (256, -1096, 16),
            name="bay3_reward_bfg_ammo",
            comment="Stage B vault reward BFG cell pack",
        )
    )

    # -----------------------------------------------------------------------
    # Bay 4 (West): Acid Flasks, Pressurized Vessel, Crate Pyramid & Ragdolls
    # -----------------------------------------------------------------------
    flask_offsets = [
        ("bay4_flask_1", (-640, -84, 46)),
        ("bay4_flask_2", (-640, -28, 46)),
        ("bay4_flask_3", (-640, 28, 46)),
        ("bay4_flask_4", (-640, 84, 46)),
    ]
    for fname, fpos in flask_offsets:
        add(
            make_point_entity(
                "moveable_acid_flask",
                fpos,
                name=fname,
                comment="1.0 gal breakable closed slime glass flask",
            )
        )

    # 5-crate pyramid on Z = -32 target pit floor (3 base + 2 middle, +1u DropToFloor clearance per tier)
    pyramid_crates = [
        ("bay4_crate_b1", (-928, -48, -15), (16, 16, 16)),
        ("bay4_crate_b2", (-928, 0, -15), (16, 16, 16)),
        ("bay4_crate_b3", (-928, 48, -15), (16, 16, 16)),
        ("bay4_crate_m1", (-928, -24, 18), (16, 16, 16)),
        ("bay4_crate_m2", (-928, 24, 18), (16, 16, 16)),
    ]
    for cname, cpos, chext in pyramid_crates:
        add(
            make_moveable_brick(
                name=cname,
                center=cpos,
                half_extents=chext,
                material=MAT_BUOYANT_WOOD,
                density=0.002,
                comment="Bay 4 target pyramid Jolt crate (~65.5 lb)",
            )
        )

    # Top of pyramid: pressurized breakable acid vessel (55440 Q = 15.0 gal slime; 45 lb dry shell + ~138 lb slime = ~183 lb loaded)
    add(
        MapEntity(
            classname="func_destruct_vessel",
            epairs=[
                ("name", "bay4_acid_vessel"),
                ("origin", "-928 0 51"),
                ("dynamic_vessel", "1"),
                ("mass", "45"),
                ("fluid_element", "1"),
                ("sealed_volume_q", "55440"),
                ("piece_count", "12"),
                ("fracture_seed", "404"),
                ("health", "25"),
                ("min_damage", "5"),
                ("fluid_seal", "1"),
            ],
            brushes=[
                AxialBrush.uniform(-16, -16, -16, 16, 16, 16, MAT_CONT_GLASS, "bay4_acid_vessel")
            ],
            comment="Pressurized dynamic breakable vessel (15.0 gal slime = 55440 Q)",
        )
    )

    # Two zombie security pistol targets flanking the pyramid (idPhysics_SJRagdoll on death)
    add(
        make_point_entity(
            "monster_zsec_pistol",
            (-928, -144, -32),
            name="bay4_target_zsec_1",
            extra=[("angle", "0"), ("ambush", "1")],
            comment="Bay 4 target zombie 1 (SJ5 idPhysics_SJRagdoll on kill)",
        )
    )
    add(
        make_point_entity(
            "monster_zsec_pistol",
            (-928, 144, -32),
            name="bay4_target_zsec_2",
            extra=[("angle", "0"), ("ambush", "1")],
            comment="Bay 4 target zombie 2 (SJ5 idPhysics_SJRagdoll on kill)",
        )
    )

    # -----------------------------------------------------------------------
    # Facility Lighting & Dynamic Puzzle Status Indicator Lights
    # -----------------------------------------------------------------------
    static_lights = [
        # Central Hub lights + 4 color-coded bay archway beacons
        ("light_hub_main", (0, 0, 272), "640 640 360", "0.86 0.91 1.0"),
        ("light_hub_armory", (0, -24, 144), "260 260 180", "1.0 0.86 0.65"),
        ("light_arch_north", (0, 432, 208), "260 260 200", "0.35 0.95 0.62"),
        ("light_arch_east", (432, 0, 208), "260 260 200", "1.0 0.58 0.24"),
        ("light_arch_south", (0, -432, 208), "260 260 200", "0.40 0.82 1.0"),
        ("light_arch_west", (-432, 0, 208), "260 260 200", "0.74 0.96 0.34"),
        # Bay 1 (North) lighting
        ("light_bay1_deck", (0, 592, 256), "480 320 300", "0.72 0.92 0.88"),
        ("light_bay1_trench", (-64, 784, 256), "520 360 360", "0.48 0.95 0.68"),
        ("light_bay1_reservoir", (-48, 1040, 272), "480 280 280", "0.55 0.90 0.95"),
        # Bay 2 (East) lighting
        ("light_bay2_deck", (608, 0, 256), "320 480 300", "0.95 0.78 0.58"),
        ("light_bay2_basin", (912, -64, 288), "420 420 380", "1.0 0.68 0.36"),
        ("light_bay2_crucible", (912, 224, 176), "320 260 240", "1.0 0.38 0.12"),
        # Bay 3 (South) lighting
        ("light_bay3_refill", (-208, -800, 256), "420 440 320", "0.62 0.86 1.0"),
        ("light_bay3_stage_a", (240, -640, 256), "320 320 300", "0.75 0.88 1.0"),
        ("light_bay3_stage_b", (240, -912, 256), "320 300 320", "0.70 0.85 1.0"),
        ("light_bay3_vault", (240, -1096, 176), "220 192 220", "1.0 0.90 0.55"),
        # Bay 4 (West) lighting
        ("light_bay4_deck", (-608, 0, 256), "320 480 300", "0.84 0.90 0.96"),
        ("light_bay4_pit", (-912, 0, 272), "440 440 360", "0.76 0.96 0.48"),
    ]
    for lname, lpos, lrad, lcol in static_lights:
        add(
            make_point_entity(
                "light",
                lpos,
                name=lname,
                extra=[
                    ("light_radius", lrad),
                    ("_color", lcol),
                ],
                comment="Facility illumination",
            )
        )

    # Dynamic script-driven indicator lights (noPrelight + noshadows for zero-cost color flips)
    indicator_lights = [
        ("bay1_sluice_light", (128, 592, 96), "160 160 160", "1.0 0.35 0.10", "Sluice status light"),
        ("bay2_douse_light", (600, -248, 96), "176 176 176", "0.95 0.45 0.10", "Douse/sump status light"),
        ("bay3_scale_light", (160, -640, 112), "192 192 192", "1.0 0.20 0.10", "Stage A scale light"),
        ("bay3_goal_light", (240, -912, 128), "224 224 224", "0.20 0.50 1.0", "Stage B goal/vault light"),
    ]
    for lname, lpos, lrad, lcol, lcomment in indicator_lights:
        add(
            make_point_entity(
                "light",
                lpos,
                name=lname,
                extra=[
                    ("light_radius", lrad),
                    ("_color", lcol),
                    ("noshadows", "1"),
                    ("noPrelight", "1"),
                ],
                comment=lcomment,
            )
        )

    # -----------------------------------------------------------------------
    # Room IBL Environment Probes (1 in Central Hub + 1 overlooking each Bay)
    # -----------------------------------------------------------------------
    env_probes = [
        ("hub_env_probe", (0, 0, 144), "Central Hub environment probe"),
        ("bay1_env_probe", (-48, 784, 160), "Bay 1 dam/trench fluid environment probe"),
        ("bay2_env_probe", (880, -48, 160), "Bay 2 stratified basin/crucible environment probe"),
        ("bay3_env_probe", (-48, -784, 160), "Bay 3 refill/slosh hall environment probe"),
        ("bay4_env_probe", (-848, 0, 160), "Bay 4 target pit/acid vessel environment probe"),
    ]
    for pname, ppos, pcomment in env_probes:
        add(make_point_entity("env_probe", ppos, name=pname, comment=pcomment))

    return entities


def render_map_file(entities: Sequence[MapEntity]) -> str:
    blocks = ["Version 2"]
    for idx, ent in enumerate(entities):
        blocks.append(ent.to_map_text(idx))
    return "\n".join(blocks) + "\n"


# ---------------------------------------------------------------------------
# Independent 3D Half-Space Winding & Map Invariant Verifier
# ---------------------------------------------------------------------------


def _dot(a: Vec3, b: Vec3) -> float:
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def _sub(a: Vec3, b: Vec3) -> Vec3:
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def _add(a: Vec3, b: Vec3) -> Vec3:
    return (a[0] + b[0], a[1] + b[1], a[2] + b[2])


def _scale(a: Vec3, s: float) -> Vec3:
    return (a[0] * s, a[1] * s, a[2] * s)


def _cross(a: Vec3, b: Vec3) -> Vec3:
    return (
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    )


def _length(a: Vec3) -> float:
    return math.sqrt(_dot(a, a))


def _base_winding_for_plane(nx: float, ny: float, nz: float, d: float) -> List[Vec3]:
    """Build a huge CCW quad (viewed from +normal) on nx*x + ny*y + nz*z + d = 0."""
    n = (nx, ny, nz)
    n_len = _length(n)
    assert abs(n_len - 1.0) < 1e-5, f"Non-unit plane normal {n}"
    org = _scale(n, -d)
    if abs(nx) < 0.9:
        up_ref: Vec3 = (1.0, 0.0, 0.0)
    else:
        up_ref = (0.0, 1.0, 0.0)
    proj = _dot(up_ref, n)
    vup = _sub(up_ref, _scale(n, proj))
    vup = _scale(vup, 1.0 / _length(vup))
    vright = _cross(vup, n)
    extent = 65536.0
    u = _scale(vup, extent)
    r = _scale(vright, extent)
    # CCW when viewed from +n: right x up = -n, so (org - r + u) -> (org - r - u) -> (org + r - u) -> (org + r + u)
    return [
        _add(_sub(org, r), u),
        _sub(_sub(org, r), u),
        _sub(_add(org, r), u),
        _add(_add(org, r), u),
    ]


def _clip_polygon_halfspace(
    poly: Sequence[Vec3],
    plane: Tuple[float, float, float, float],
    eps: float = 1e-4,
) -> List[Vec3]:
    """Keep points satisfying nx*x + ny*y + nz*z + d <= 0 (interior of outward plane)."""
    if not poly:
        return []
    nx, ny, nz, d = plane
    dists = [nx * p[0] + ny * p[1] + nz * p[2] + d for p in poly]
    out: List[Vec3] = []
    count = len(poly)
    for i in range(count):
        j = (i + 1) % count
        pi, pj = poly[i], poly[j]
        di, dj = dists[i], dists[j]
        if di <= eps:
            out.append(pi)
        if (di > eps and dj < -eps) or (di < -eps and dj > eps):
            t = di / (di - dj)
            interp = (
                pi[0] + t * (pj[0] - pi[0]),
                pi[1] + t * (pj[1] - pi[1]),
                pi[2] + t * (pj[2] - pi[2]),
            )
            out.append(interp)
    # Deduplicate adjacent vertices
    cleaned: List[Vec3] = []
    for pt in out:
        if not cleaned or _length(_sub(pt, cleaned[-1])) > 1e-3:
            cleaned.append(pt)
    if len(cleaned) > 1 and _length(_sub(cleaned[0], cleaned[-1])) <= 1e-3:
        cleaned.pop()
    return cleaned


def reconstruct_brush_from_planes(
    planes: Sequence[Tuple[float, float, float, float]],
) -> Tuple[float, Bounds, int]:
    """Reconstruct convex polyhedron from brushDef3 planes; return (volume, bounds, valid_faces)."""
    assert len(planes) >= 4, f"Brush has < 4 planes ({len(planes)})"
    faces: List[Tuple[Vec3, List[Vec3]]] = []
    all_pts: List[Vec3] = []
    for idx, (nx, ny, nz, d) in enumerate(planes):
        w = _base_winding_for_plane(nx, ny, nz, d)
        for jdx, other in enumerate(planes):
            if idx != jdx:
                w = _clip_polygon_halfspace(w, other)
                if len(w) < 3:
                    break
        assert len(w) >= 3, f"Degenerate/clipped-out face {idx} on plane {(nx, ny, nz, d)}"
        # Compute polygon area & verify outward normal orientation
        v0 = w[0]
        area_vec: Vec3 = (0.0, 0.0, 0.0)
        for k in range(1, len(w) - 1):
            area_vec = _add(area_vec, _cross(_sub(w[k], v0), _sub(w[k + 1], v0)))
        area = 0.5 * _length(area_vec)
        assert area > 1e-2, f"Zero-area face {idx} (area={area})"
        assert _dot(area_vec, (nx, ny, nz)) > 0.0, f"Inverted winding normal on face {idx}"
        faces.append(((nx, ny, nz), w))
        all_pts.extend(w)

    # Verify strict convexity: every vertex must satisfy n.v + d <= 1e-3 for every plane
    for pt in all_pts:
        for nx, ny, nz, d in planes:
            signed_dist = nx * pt[0] + ny * pt[1] + nz * pt[2] + d
            assert signed_dist <= 1e-2, f"Non-convex vertex {pt} violates plane {(nx, ny, nz, d)} by {signed_dist}"

    # Compute signed volume around centroid
    cx = sum(p[0] for p in all_pts) / len(all_pts)
    cy = sum(p[1] for p in all_pts) / len(all_pts)
    cz = sum(p[2] for p in all_pts) / len(all_pts)
    center: Vec3 = (cx, cy, cz)
    volume = 0.0
    for _normal, w in faces:
        v0 = w[0]
        for k in range(1, len(w) - 1):
            e0 = _sub(v0, center)
            e1 = _sub(w[k], center)
            e2 = _sub(w[k + 1], center)
            tet = _dot(e0, _cross(e1, e2)) / 6.0
            assert tet > -1e-4, f"Negative tetrahedron volume {tet} (non-convex or inverted plane)"
            volume += tet

    min_pt: Vec3 = (
        min(p[0] for p in all_pts),
        min(p[1] for p in all_pts),
        min(p[2] for p in all_pts),
    )
    max_pt: Vec3 = (
        max(p[0] for p in all_pts),
        max(p[1] for p in all_pts),
        max(p[2] for p in all_pts),
    )
    return volume, (min_pt, max_pt), len(faces)


def _boxes_overlap_interior(a: Bounds, b: Bounds, eps: float = 1e-3) -> bool:
    return (
        max(a[0][0], b[0][0]) < min(a[1][0], b[1][0]) - eps
        and max(a[0][1], b[0][1]) < min(a[1][1], b[1][1]) - eps
        and max(a[0][2], b[0][2]) < min(a[1][2], b[1][2]) - eps
    )


def _point_strictly_inside_box(pt: Vec3, box: Bounds, eps: float = 1e-3) -> bool:
    return (
        box[0][0] + eps < pt[0] < box[1][0] - eps
        and box[0][1] + eps < pt[1] < box[1][1] - eps
        and box[0][2] + eps < pt[2] < box[1][2] - eps
    )


PLANE_LINE_RE = re.compile(
    r'^\s*\(\s*([+-]?\d+(?:\.\d+)?)\s+([+-]?\d+(?:\.\d+)?)\s+'
    r'([+-]?\d+(?:\.\d+)?)\s+([+-]?\d+(?:\.\d+)?)\s*\)\s+'
    r'\(\s*\(\s*[+-]?\d+(?:\.\d+)?\s+[+-]?\d+(?:\.\d+)?\s+[+-]?\d+(?:\.\d+)?\s*\)\s*'
    r'\(\s*[+-]?\d+(?:\.\d+)?\s+[+-]?\d+(?:\.\d+)?\s+[+-]?\d+(?:\.\d+)?\s*\)\s*\)\s+'
    r'"([^"]+)"\s+\d+\s+\d+\s+\d+\s*$'
)
EPAIR_LINE_RE = re.compile(r'^\s*"([^"]+)"\s+"([^"]*)"\s*$')


def verify_serialized_map(map_text: str, entities: Sequence[MapEntity]) -> Dict[str, int]:
    """Parse back the serialized Version 2 brushDef3 text and assert all geometry & entity invariants."""
    lines = map_text.splitlines()
    assert lines and lines[0].strip() == "Version 2", "First line must be 'Version 2'"

    # 1. Re-parse serialized brushDef3 blocks directly from text to catch any formatting bugs.
    parsed_brush_count = 0
    in_brush_planes = False
    cur_planes: List[Tuple[float, float, float, float]] = []
    for raw in lines[1:]:
        s = raw.strip()
        if not s or s.startswith("//"):
            continue
        if s == "brushDef3":
            in_brush_planes = True
            cur_planes = []
            continue
        if in_brush_planes:
            if s == "{":
                continue
            if s == "}":
                vol, _b, nfaces = reconstruct_brush_from_planes(cur_planes)
                assert vol > 1.0 and nfaces == len(cur_planes), f"Invalid serialized brush volume={vol}"
                parsed_brush_count += 1
                in_brush_planes = False
                continue
            m = PLANE_LINE_RE.match(raw)
            assert m is not None, f"Malformed brushDef3 side line: {raw!r}"
            nx, ny, nz, d = (float(m.group(1)), float(m.group(2)), float(m.group(3)), float(m.group(4)))
            mat = m.group(5)
            assert mat in ALLOWED_MATERIALS, f"Material '{mat}' violates agreed allowlist"
            cur_planes.append((nx, ny, nz, d))
        else:
            if s not in ("{", "}"):
                assert EPAIR_LINE_RE.match(raw) is not None, f"Malformed epair line: {raw!r}"

    expected_brushes = sum(len(e.brushes) for e in entities)
    assert parsed_brush_count == expected_brushes, (
        f"Parsed brush count {parsed_brush_count} != expected {expected_brushes}"
    )

    # 2. Verify structured entity contracts, 16u worldspawn alignment, and non-overlap.
    solid_boxes: List[Tuple[str, Bounds]] = []
    fluid_boxes: List[Tuple[str, Bounds]] = []
    names_seen: set[str] = set()
    targets_used: List[Tuple[str, str]] = []
    class_counts: Dict[str, int] = {}

    for ent_idx, ent in enumerate(entities):
        cls = ent.classname
        class_counts[cls] = class_counts.get(cls, 0) + 1
        name = ent.get_key("name")
        if ent_idx > 0:
            assert name and name.strip(), f"Entity {ent_idx} ({cls}) missing unique 'name'"
            assert name not in names_seen, f"Duplicate entity name '{name}'"
            names_seen.add(name)

            # Inline .proc/.cm brush entities require model == name in Version 2 maps
            if cls in ("func_damagable", "func_door", "func_static", "func_fluid_scale", "moveable_base_brick", "trigger_multiple", "trigger_once"):
                assert ent.get_key("model") == name, f"{cls} '{name}' must set model == name"
            if cls.startswith("func_destruct") or cls.startswith("func_fluid") and cls != "func_fluid_scale":
                assert ent.get_key("model") is None, f"{cls} '{name}' must not set inline model key"

            # Verify 'origin' precedes brushes whenever present (guaranteed by MapEntity.to_map_text)
            if cls in ("moveable_base_brick",) or ent.get_key("dynamic_vessel") == "1":
                assert ent.get_key("origin") is not None, f"Dynamic brush entity '{name}' requires origin"

        tgt = ent.get_key("target")
        if tgt:
            targets_used.append((name or cls, tgt))

        ent_origin = ent.origin()
        for b_idx, brush in enumerate(ent.brushes):
            raw_planes = [(nx, ny, nz, d) for nx, ny, nz, d, _m in brush.planes()]
            vol, local_b, _nf = reconstruct_brush_from_planes(raw_planes)
            dx = brush.maxs[0] - brush.mins[0]
            dy = brush.maxs[1] - brush.mins[1]
            dz = brush.maxs[2] - brush.mins[2]
            expected_vol = dx * dy * dz
            assert expected_vol > 0.0 and abs(vol - expected_vol) < 1e-1, (
                f"Brush {brush.label} volume mismatch: {vol} vs {expected_vol}"
            )
            for axis in range(3):
                assert abs(local_b[0][axis] - brush.mins[axis]) < 1e-3
                assert abs(local_b[1][axis] - brush.maxs[axis]) < 1e-3

            wb = brush.world_bounds(ent_origin)
            tag = f"{cls}:{name or 'world'}[{b_idx}:{brush.label}]"

            if cls == "worldspawn":
                for corner in wb:
                    for coord in corner:
                        assert abs(coord) % GRID_STEP == 0, (
                            f"worldspawn brush '{brush.label}' coordinate {coord} not aligned to {GRID_STEP}u"
                        )

            is_trigger = cls.startswith("trigger_")
            is_fluid_seed = cls.startswith("func_fluid") and cls != "func_fluid_scale"
            if is_fluid_seed:
                fluid_boxes.append((tag, wb))
                for corner in wb:
                    for coord in corner:
                        assert abs(coord) % GRID_STEP == 0, (
                            f"Fluid seed '{tag}' coordinate {coord} not aligned to {GRID_STEP}u"
                        )
            elif not is_trigger:
                solid_boxes.append((tag, wb))

    # 3. Verify target referential integrity.
    for src_name, dst_name in targets_used:
        assert dst_name in names_seen, f"Entity '{src_name}' targets missing entity '{dst_name}'"

    # 3b. Cross-check companion DoomScript entry points & entity lookups when present.
    script_path = Path(__file__).resolve().parents[3] / "base" / "maps" / "test" / "sj4_showcase.script"
    if script_path.is_file():
        script_text = script_path.read_text(encoding="utf-8")
        defined_funcs = set(re.findall(r"\bvoid\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(", script_text))
        assert "main" in defined_funcs, "sj4_showcase.script missing void main()"
        for ent in entities[1:]:
            call_fn = ent.get_key("call")
            if call_fn:
                assert call_fn in defined_funcs, (
                    f"Entity '{ent.get_key('name')}' calls undefined script function '{call_fn}'"
                )
        for ref_name in re.findall(r'sys\.getEntity\(\s*"([^"]+)"\s*\)', script_text):
            assert ref_name in names_seen, (
                f"sj4_showcase.script references missing entity '{ref_name}'"
            )
        for fluid_ref in re.findall(r'getFluidVolumeFor\(\s*"([^"]+)"\s*\)', script_text):
            assert fluid_ref in names_seen, (
                f"sj4_showcase.script getFluidVolumeFor references missing fluid entity '{fluid_ref}'"
            )

    # 4. Pairwise non-overlap across all solid brushes, and fluid-vs-solid non-overlap.
    for i in range(len(solid_boxes)):
        tag_a, box_a = solid_boxes[i]
        for j in range(i + 1, len(solid_boxes)):
            tag_b, box_b = solid_boxes[j]
            assert not _boxes_overlap_interior(box_a, box_b), (
                f"Solid brush overlap between {tag_a} {box_a} and {tag_b} {box_b}"
            )

    for f_tag, f_box in fluid_boxes:
        for s_tag, s_box in solid_boxes:
            assert not _boxes_overlap_interior(f_box, s_box), (
                f"Fluid seed {f_tag} {f_box} overlaps solid brush {s_tag} {s_box}"
            )

    for i in range(len(fluid_boxes)):
        tag_a, box_a = fluid_boxes[i]
        for j in range(i + 1, len(fluid_boxes)):
            tag_b, box_b = fluid_boxes[j]
            assert not _boxes_overlap_interior(box_a, box_b), (
                f"Fluid seed overlap between {tag_a} {box_a} and {tag_b} {box_b}"
            )

    # 5. Verify outer airtight shell thickness >= 32u and all point entities inside open air.
    assert SHELL_THICKNESS >= 32.0
    interior_envelope: Bounds = (INTERIOR_MIN, INTERIOR_MAX)
    for ent in entities[1:]:
        if ent.brushes:
            for brush in ent.brushes:
                wb = brush.world_bounds(ent.origin())
                for axis in range(3):
                    assert wb[0][axis] >= INTERIOR_MIN[axis] - 1e-3, f"{ent.get_key('name')} protrudes outside min"
                    assert wb[1][axis] <= INTERIOR_MAX[axis] + 1e-3, f"{ent.get_key('name')} protrudes outside max"
        else:
            pt = ent.origin()
            # Point entity origins must lie inside the void-sealed interior (on or above floor)
            assert (
                INTERIOR_MIN[0] < pt[0] < INTERIOR_MAX[0]
                and INTERIOR_MIN[1] < pt[1] < INTERIOR_MAX[1]
                and INTERIOR_MIN[2] <= pt[2] < INTERIOR_MAX[2]
            ), f"Point entity '{ent.get_key('name')}' at {pt} is outside sealed interior {interior_envelope}"
            for s_tag, s_box in solid_boxes:
                assert not _point_strictly_inside_box(pt, s_box), (
                    f"Point entity '{ent.get_key('name')}' origin {pt} embedded inside solid {s_tag} {s_box}"
                )

    # 6. Regression assertions: D3XP player entityDef, room env_probes & reachable Grabber on Armory Plinth.
    assert class_counts.get("env_probe", 0) >= 5, (
        f"Expected >= 5 room env_probe entities, found {class_counts.get('env_probe', 0)}"
    )

    worldspawn = entities[0]
    assert worldspawn.classname == "worldspawn", "Entity 0 must be worldspawn"
    assert worldspawn.get_key("def_player") == "sj4_player_doommarine", (
        "worldspawn must set def_player to 'sj4_player_doommarine' so weapon_grabber is registered "
        "and the player spawns holding weapon_pistol"
    )

    armory_plinth = next((b for b in worldspawn.brushes if b.label == "hub_armory_table"), None)
    assert armory_plinth is not None, "worldspawn missing 'hub_armory_table' brush"
    plinth_mins, plinth_maxs = armory_plinth.world_bounds()
    assert plinth_maxs[2] <= 16.0 + 1e-3, (
        f"hub_armory_table top Z={plinth_maxs[2]} exceeds player pm_stepsize (16.0); "
        "player cannot step onto plinth without jumping"
    )

    ent_by_name = {e.get_key("name"): e for e in entities[1:] if e.get_key("name")}
    grabber = ent_by_name.get("hub_weapon_grabber")
    assert grabber is not None and grabber.classname == "weapon_grabber", (
        "Missing 'hub_weapon_grabber' (weapon_grabber) entity"
    )
    gx, gy, gz = grabber.origin()
    item_half_w = 16.0  # idItem "size" "32 32 32" -> [-16..16] x [-16..16] x [0..32]
    assert plinth_mins[0] + item_half_w <= gx <= plinth_maxs[0] - item_half_w, (
        f"hub_weapon_grabber X={gx} not within hub_armory_table X=[{plinth_mins[0]}..{plinth_maxs[0]}]"
    )
    assert plinth_mins[1] <= gy <= plinth_maxs[1], (
        f"hub_weapon_grabber Y={gy} outside hub_armory_table Y=[{plinth_mins[1]}..{plinth_maxs[1]}]"
    )
    assert plinth_maxs[2] <= gz <= plinth_maxs[2] + 8.0, (
        f"hub_weapon_grabber Z={gz} not placed cleanly above hub_armory_table top Z={plinth_maxs[2]}"
    )
    assert gy - item_half_w <= plinth_mins[1] + 1e-3, (
        f"hub_weapon_grabber front trigger face Y={gy - item_half_w} leaves dead gap behind "
        f"hub_armory_table front face Y={plinth_mins[1]}"
    )

    armory_item_boxes: List[Tuple[str, Bounds]] = []
    for ent in entities[1:]:
        ename = ent.get_key("name") or ""
        if ename.startswith(("hub_weapon_", "hub_ammo_", "hub_medkit_")):
            ix, iy, iz = ent.origin()
            assert plinth_mins[0] <= ix <= plinth_maxs[0] and plinth_mins[1] <= iy <= plinth_maxs[1], (
                f"Armory item '{ename}' at {(ix, iy, iz)} is outside hub_armory_table footprint"
            )
            assert plinth_maxs[2] <= iz <= plinth_maxs[2] + 8.0, (
                f"Armory item '{ename}' Z={iz} not cleanly above hub_armory_table top Z={plinth_maxs[2]}"
            )
            armory_item_boxes.append(
                (
                    ename,
                    (
                        (ix - item_half_w, iy - item_half_w, iz),
                        (ix + item_half_w, iy + item_half_w, iz + 32.0),
                    ),
                )
            )
    assert len(armory_item_boxes) >= 5, f"Expected >= 5 hub armory pickups, found {len(armory_item_boxes)}"
    for i in range(len(armory_item_boxes)):
        name_a, box_a = armory_item_boxes[i]
        for j in range(i + 1, len(armory_item_boxes)):
            name_b, box_b = armory_item_boxes[j]
            assert not _boxes_overlap_interior(box_a, box_b), (
                f"Armory pickup trigger boxes overlap: '{name_a}' {box_a} vs '{name_b}' {box_b}"
            )

    return {
        "entities": len(entities),
        "world_brushes": len(entities[0].brushes),
        "total_brushes": expected_brushes,
        "solid_brushes": len(solid_boxes),
        "fluid_seed_brushes": len(fluid_boxes),
    }


def main(argv: Optional[Sequence[str]] = None) -> int:
    repo_root = Path(__file__).resolve().parents[3]
    default_out = repo_root / "base" / "maps" / "test" / "sj4_showcase.map"

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "-o",
        "--output",
        type=Path,
        default=default_out,
        help=f"Output .map path (default: {default_out})",
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="Verify invariants and check that existing output matches byte-for-byte without writing.",
    )
    args = parser.parse_args(argv)

    entities = build_showcase_entities()
    map_text = render_map_file(entities)
    stats = verify_serialized_map(map_text, entities)
    expected_bytes = map_text.replace("\r\n", "\n").replace("\n", "\r\n").encode("utf-8")

    if args.check:
        if not args.output.is_file():
            print(f"FAIL: {args.output} does not exist", file=sys.stderr)
            return 1
        existing_bytes = args.output.read_bytes()
        if existing_bytes != expected_bytes:
            if existing_bytes.replace(b"\r\n", b"\n") == map_text.encode("utf-8"):
                print(
                    f"FAIL: {args.output} does not use Windows CRLF (\\r\\n) line endings",
                    file=sys.stderr,
                )
            else:
                print(
                    f"FAIL: {args.output} is out of date with deterministic generator",
                    file=sys.stderr,
                )
            return 1
        print(
            f"OK (check): {args.output} verified deterministic, CRLF & valid "
            f"(entities={stats['entities']}, world_brushes={stats['world_brushes']}, "
            f"total_brushes={stats['total_brushes']}, fluid_seeds={stats['fluid_seed_brushes']})"
        )
        return 0

    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("w", encoding="utf-8", newline="\r\n") as fh:
        fh.write(map_text)

    print(
        f"Generated {args.output} "
        f"(entities={stats['entities']}, world_brushes={stats['world_brushes']}, "
        f"total_brushes={stats['total_brushes']}, solid_brushes={stats['solid_brushes']}, "
        f"fluid_seeds={stats['fluid_seed_brushes']})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
