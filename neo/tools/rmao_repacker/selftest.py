from __future__ import annotations

import argparse
import io
import json
import math
import os
import struct
import sys
import tempfile
import zipfile
from typing import Sequence

import numpy as np
from PIL import Image

from .constants import *
from .constants import is_verbose
from .image_ops import *
from .vfs import *
from .mtr_parser import *
from .pipeline import *
from .pipeline import _active_repack_modes, _collect_doc_edits, _effective_metallic_mode

# ========================================================================================
# 9. --self-test
# ========================================================================================
def _enc565(r: int, g: int, b: int) -> int:
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def _dxt1_block(c0: int, c1: int, idx: Sequence[int]) -> bytes:
    bits = 0
    for i, v in enumerate(idx):
        bits |= (v & 3) << (2 * i)
    return struct.pack("<HHI", c0, c1, bits)


def _alpha_block(a0: int, a1: int, idx: Sequence[int]) -> bytes:
    bits = 0
    for i, v in enumerate(idx):
        bits |= (v & 7) << (3 * i)
    return bytes([a0, a1]) + bits.to_bytes(6, "little")


SELFTEST_MTR = (
    "// header comment: specularmap textures/commented/never_s.tga\r\n"
    "/* block comment\r\n"
    "   specularmap textures/blockcomment/never_s.tga\r\n"
    "   { blend specularmap map textures/blockcomment/never2_s.tga } */\r\n"
    "textures/test/mat1\r\n"
    "{\r\n"
    "\tqer_editorimage textures/test/mat1_d.tga\r\n"
    "\tdiffusemap\ttextures/test/mat1_d.tga\r\n"
    "\tspecularMap\t\tTextures\\Test\\Mat1_S.TGA   // trailing comment specularmap x_s\r\n"
    "\t//specularmap textures/test/old_s.tga\r\n"
    "\t{\r\n"
    "\t\tname\t\"Stage 3 { specularmap fake_s }\"\r\n"
    "\t\tif ( parm7 > 0 )\r\n"
    "\t\tblend\tSpecularMap\r\n"
    "\t\tvertexColor\r\n"
    "\t\t/* map textures/test/notthis_s.tga */\r\n"
    "\t\tmap\ttextures/test/stage_spec.tga\r\n"
    "\t\tscroll time * 0.1 , 0\r\n"
    "\t\trgb\t0.5\r\n"
    "\t}\r\n"
    "\t{if ( global2 != 1 )\r\n"
    "\t\tmap\ttextures/test/mat1_add.tga\r\n"
    "\t\tblend\tadd\r\n"
    "\t}\r\n"
    "}\r\n"
    "models/test/dm_laser2\r\n"
    "{\r\n"
    "\tdiffusemap\tmodels/test/dm_laser\r\n"
    "\tspecularmap\tmodels/test/dm_laser\r\n"
    "}\r\n"
    "models/test/dm_laser\r\n"
    "{\r\n"
    "\tspecularmap\tmodels/test/dm_laser_s\r\n"
    "\tspecularmap2\tmodels/test/layer_b_s.tga\r\n"
    "}\r\n"
    "textures/test/intrinsics\r\n"
    "{\r\n"
    "\tspecularmap _black\r\n"
    "}\r\n"
    "textures/test/intrinsics2\r\n"
    "{\r\n"
    "\t{\r\n"
    "\t\tblend specularmap\r\n"
    "\t\tmap _white\r\n"
    "\t}\r\n"
    "\tspecularmap\t_chromeSpec\r\n"
    "\tspecularmap\ttextures/test/wave4_rmaod.tga\r\n"
    "\trmaomap\ttextures/test/done_rmao.png\r\n"
    "\tspecularmap\tmakeintensity( textures/test/prog_s.tga )\r\n"
    "\tspecularmap\t\"textures/test/quoted_s.tga\"\r\n"
    "\tspecularmap\ttextures/test/unshipped_s.tga\r\n"
    "}\r\n"
)

SELFTEST_MTR_EXPECTED = (
    "// header comment: specularmap textures/commented/never_s.tga\r\n"
    "/* block comment\r\n"
    "   specularmap textures/blockcomment/never_s.tga\r\n"
    "   { blend specularmap map textures/blockcomment/never2_s.tga } */\r\n"
    "textures/test/mat1\r\n"
    "{\r\n"
    "\t// convert_legacy_spec_to_rmao: spec-v2\r\n"
    "\tqer_editorimage textures/test/mat1_d.tga\r\n"
    "\tdiffusemap\ttextures/test/mat1_d.tga\r\n"
    "\trmaomap\t\ttextures/test/mat1_rmao.png   // trailing comment specularmap x_s\r\n"
    "\t//specularmap textures/test/old_s.tga\r\n"
    "\t{\r\n"
    "\t\tname\t\"Stage 3 { specularmap fake_s }\"\r\n"
    "\t\tif ( parm7 > 0 )\r\n"
    "\t\tblend\trmaomap\r\n"
    "\t\tvertexColor\r\n"
    "\t\t/* map textures/test/notthis_s.tga */\r\n"
    "\t\tmap\ttextures/test/stage_spec_rmao.png\r\n"
    "\t\tscroll time * 0.1 , 0\r\n"
    "\t\trgb\t0.5\r\n"
    "\t}\r\n"
    "\t{if ( global2 != 1 )\r\n"
    "\t\tmap\ttextures/test/mat1_add.tga\r\n"
    "\t\tblend\tadd\r\n"
    "\t}\r\n"
    "}\r\n"
    "models/test/dm_laser2\r\n"
    "{\r\n"
    "\t// convert_legacy_spec_to_rmao: spec-v2\r\n"
    "\tdiffusemap\tmodels/test/dm_laser\r\n"
    "\trmaomap\tmodels/test/dm_laser_spec_rmao.png\r\n"
    "}\r\n"
    "models/test/dm_laser\r\n"
    "{\r\n"
    "\t// convert_legacy_spec_to_rmao: spec-v2\r\n"
    "\trmaomap\tmodels/test/dm_laser_rmao.png\r\n"
    "\trmaomap2\tmodels/test/layer_b_rmao.png\r\n"
    "}\r\n"
    "textures/test/intrinsics\r\n"
    "{\r\n"
    "\t// convert_legacy_spec_to_rmao: spec-v2\r\n"
    "\trmaomap _defaultRmao\r\n"
    "}\r\n"
    "textures/test/intrinsics2\r\n"
    "{\r\n"
    "\t// convert_legacy_spec_to_rmao: spec-v2\r\n"
    "\t{\r\n"
    "\t\tblend rmaomap\r\n"
    "\t\tmap textures/converted/white_spec_rmao.png\r\n"
    "\t}\r\n"
    "\trmaomap\t_chromeSpec\r\n"
    "\trmaomap\ttextures/test/wave4_rmaod.tga\r\n"
    "\trmaomap\ttextures/test/done_rmao.png\r\n"
    "\tspecularmap\tmakeintensity( textures/test/prog_s.tga )\r\n"
    "\trmaomap\t\"textures/test/quoted_rmao.png\"\r\n"
    "\tspecularmap\ttextures/test/unshipped_s.tga\r\n"
    "}\r\n"
)


def _mk_ns(**overrides) -> argparse.Namespace:
    base = dict(
        game_dir=None, base_dir=[], out_dir=None, in_place=False, force=False, materialize_overlay=False,
        emit_mtr=False, all=False, repack_spec=False, repack_glass=False, repack_diffuse_normals=False,
        metallic_mode="auto", no_metallic=None, metal_ramp=0.3, roughness_curve=DEFAULT_ROUGHNESS_CURVE,
        diffuse_usm_amount=0.15, normal_usm_amount=0.15, normal_depth_scale=1.15, usm_sigma=1.0,
        png_compress_level=3, manifest=None, verify=False, allow_missing=False,
        dry_run=False, jobs=1, loose_mtr_only=False, probe_decode=False,
    )
    base.update(overrides)
    return argparse.Namespace(**base)


def run_self_test() -> int:
    results = []

    def check(name, fn):
        try:
            fn()
            results.append((name, True, ""))
            log("  PASS  %s" % name)
        except Exception as e:  # noqa: BLE001
            import traceback
            results.append((name, False, "%s: %s" % (type(e).__name__, e)))
            log("  FAIL  %s -- %s: %s" % (name, type(e).__name__, e))
            if is_verbose():
                traceback.print_exc()

    log("self-test:")

    # -- 1. Direct Spec -> RMAO roughness curves (linear_2x, sq_2x, linear_35x, sq_25x, sq_3x, cal_pbr) ----
    def t_math_direct2x_and_contrast():
        # Black -> R=round(0.98*255)=250 on legacy curves, round(0.92*255)=235 on cal_pbr
        for curve in SPEC_ROUGHNESS_CURVES:
            exp_black_r = 235 if curve == "cal_pbr" else 250
            assert spec_to_rmao_scalar(0, 0, 0, False, curve) == (exp_black_r, 0, 255, 255), (curve, spec_to_rmao_scalar(0, 0, 0, False, curve))
            assert spec_to_rmao_scalar(0, 0, 0, True, curve) == (exp_black_r, 0, 255, 255)
        # 50% gray (~128) -> s=1.0 -> R floor (20 for 0.08, 15 for sq_25x 0.06, 13 for sq_3x 0.05), metal G=217
        assert spec_to_rmao_scalar(128, 128, 128, False, "linear_2x") == (20, 0, 255, 255)
        assert spec_to_rmao_scalar(128, 128, 128, True, "linear_2x") == (20, 217, 255, 255)
        assert spec_to_rmao_scalar(255, 255, 255, False, "sq_2x") == (20, 0, 255, 255)
        assert spec_to_rmao_scalar(255, 255, 255, True, "sq_2x") == (20, 217, 255, 255)
        assert spec_to_rmao_scalar(255, 255, 255, False, "sq_25x") == (15, 0, 255, 255)
        assert spec_to_rmao_scalar(255, 255, 255, False, "sq_3x") == (13, 0, 255, 255)
        # cal_pbr calibrated pure-PBR checkpoints: floor R=0.28 (71), ceiling at lum=0 R=0.92 (235)
        assert spec_to_rmao_scalar(0, 0, 0, False, "cal_pbr") == (235, 0, 255, 255)
        assert spec_to_rmao_scalar(255, 255, 255, False, "cal_pbr") == (71, 0, 255, 255)
        assert spec_to_rmao_scalar(160, 160, 160, False, "cal_pbr") == (71, 0, 255, 255)
        assert spec_to_rmao_scalar(51, 51, 51, False, "cal_pbr") == (173, 0, 255, 255)
        assert spec_to_rmao_scalar(51, 51, 51, True, "cal_pbr") == (173, 87, 255, 255)
        assert spec_to_rmao_scalar(128, 128, 128, False, "cal_pbr") == (99, 0, 255, 255)
        # Mid UAC spec (51 -> lum=0.20, 2x s=0.40):
        # - linear_2x : R=0.60 (153), metal G=round(0.40*0.85*255)=87
        # - sq_2x     : R=0.36 (92),  metal G=87 (unchanged!)
        # - linear_35x: R=0.30 (76/77),  metal G=87
        # - sq_25x    : s=0.50 -> R=0.25 (64), metal G=87
        # - sq_3x     : s=0.60 -> R=0.16 (41), metal G=87
        assert spec_to_rmao_scalar(51, 51, 51, False, "linear_2x") == (153, 0, 255, 255)
        assert spec_to_rmao_scalar(51, 51, 51, True, "linear_2x") == (153, 87, 255, 255)
        assert spec_to_rmao_scalar(51, 51, 51, False, "sq_2x") == (92, 0, 255, 255)
        assert spec_to_rmao_scalar(51, 51, 51, True, "sq_2x") == (92, 87, 255, 255)
        assert spec_to_rmao_scalar(51, 51, 51, True, "linear_35x") == (76, 87, 255, 255)
        assert spec_to_rmao_scalar(51, 51, 51, True, "sq_25x") == (64, 87, 255, 255)
        assert spec_to_rmao_scalar(51, 51, 51, False, "sq_3x") == (41, 0, 255, 255)
        assert spec_to_rmao_scalar(51, 51, 51, True, "sq_3x") == (41, 87, 255, 255)
        # Verify Rec.601 weights 0.299 / 0.587 / 0.114
        r_pure = spec_to_rmao_scalar(100, 0, 0, False)
        g_pure = spec_to_rmao_scalar(0, 100, 0, False)
        b_pure = spec_to_rmao_scalar(0, 0, 100, False)
        assert g_pure[0] < r_pure[0] < b_pure[0], (r_pure, g_pure, b_pure)
        # Vector matches scalar across random+gray colors x both metallic modes x all curves
        rng = np.random.default_rng(1234)
        grays = np.repeat(np.arange(256, dtype=np.uint8)[:, None], 3, axis=1)
        rnd = rng.integers(0, 256, size=(500, 3), dtype=np.uint8)
        px = np.concatenate([grays, rnd], axis=0)
        for curve in SPEC_ROUGHNESS_CURVES:
            for is_m in (False, True):
                v = spec_to_rmao(px[None], is_metal=is_m, roughness_curve=curve)[0]
                for k in range(px.shape[0]):
                    s = spec_to_rmao_scalar(int(px[k, 0]), int(px[k, 1]), int(px[k, 2]), is_m, curve)
                    assert tuple(int(x) for x in v[k]) == s, (curve, px[k], is_m, v[k], s)
        # Within-texture contrast on typical UAC panel range (spec 0.03..0.32)
        uac_ramp = np.repeat(np.linspace(8, 82, 100).round().astype(np.uint8)[:, None], 3, axis=1)[None]
        uac_r_sq = spec_to_rmao(uac_ramp, is_metal=True, roughness_curve="sq_2x")[0, :, 0] / 255.0
        assert (uac_r_sq.max() - uac_r_sq.min()) > 0.70 and uac_r_sq.min() < 0.20, (uac_r_sq.min(), uac_r_sq.max())
        uac_r_cal = spec_to_rmao(uac_ramp, is_metal=False, roughness_curve="cal_pbr")[0, :, 0] / 255.0
        assert 0.28 <= uac_r_cal.min() <= 0.60 and 0.80 <= uac_r_cal.max() <= 0.92, (uac_r_cal.min(), uac_r_cal.max())

    # -- 2. Def D metallic + strict Character/Monster/Fist/Organic dielectric + split ----
    def t_def_d_metallic_and_stem_split():
        mtr = """
        models/characters/male_npc/marine/mp1 { metal specularmap models/characters/male_npc/marine/mp1_s.tga }
        models/monsters/mancubus/mancubus_metal { metal specularmap models/monsters/mancubus/mancubus_s.tga }
        models/weapons/hands/hand { specularmap models/weapons/hands/hand_sp.tga }
        models/weapons/berserk/fist { specularmap models/weapons/berserk/fist_s.tga }
        models/weapons/berserk/fist_invis { translucent specularmap models/invis_s.tga }
        models/mapobjects/corpses/corpse1 { specularmap models/mapobjects/corpses/corpse1_s.tga }
        models/characters/player/arm2_invis { translucent specularmap models/invis_s.tga }
        models/mapobjects/delta2/demonpork/monkeyskull { specularmap models/mapobjects/delta2/demonpork/monkeyskull_s.tga }
        models/mapobjects/commoutside/commo_hellhead { specularmap models/mapobjects/commoutside/commo_hellhead_s.tga }
        models/mapobjects/hellbody/hellbody { specularmap models/mapobjects/hellbody/hellbody_s.tga }
        models/mapobjects/helldoll/crucified { specularmap models/mapobjects/helldoll/crucified_s.tga }
        models/mapobjects/meathead/meathead { specularmap models/mapobjects/meathead/meathead_s.tga }
        models/mapobjects/demonrib/demonrib_d { specularmap models/mapobjects/demonrib/demonrib_s.tga }
        particles/flowingblood { specularmap models/mapobjects/teleporter/telecolon1_s.tga }
        models/weapons/artifact/artifact { specularmap models/weapons/artifact/artifact_s.tga }
        models/weapons/artifact/artifact_tech { specularmap models/weapons/artifact/artifact_tech_s.tga }
        models/weapons/chainsaw/w_chainsaw_invis { ricochet translucent specularmap models/invis_s.tga }
        textures/base_wall/metalpanel1 { specularmap textures/base_wall/metalpanel1_s.tga }
        textures/base_floor/sfloor { ricochet specularmap textures/base_floor/sfloor_s.tga }
        textures/base_floor/stetile1 { specularmap textures/base_floor/stetile1_s.tga }
        models/mapobjects/steve_temp/stetile1grnstone1 { stone specularmap textures/base_floor/stetile1_s.tga }
        textures/hell/rockwall { specularmap textures/hell/rockwall_s.tga }
        textures/caves/cave1 { specularmap textures/caves/cave1_s.tga }
        textures/decals/scorch1 { specularmap textures/decals/scorch1_s.tga }
        textures/object/burgerbox { cardboard specularmap textures/object/sopbox2_s.tga }
        textures/object/sopbox2 { specularmap textures/object/sopbox2_s.tga }
        """
        decls, refs, warns = parse_mtr_full(mtr)
        assert not warns, warns
        by_name = {d.name: d for d in decls}
        # Strict char/monster/corpse/fist overrides -> ALWAYS False even with `metal`
        assert not is_metallic_decl(by_name["models/characters/male_npc/marine/mp1"], "models/characters/male_npc/marine/mp1_s")
        assert not is_metallic_decl(by_name["models/monsters/mancubus/mancubus_metal"], "models/monsters/mancubus/mancubus_s")
        assert not is_metallic_decl(by_name["models/weapons/hands/hand"], "models/weapons/hands/hand_sp")
        assert is_character_or_monster_decl("models/weapons/berserk/fist", "models/weapons/berserk/fist_s")
        assert is_character_or_monster_decl("models/weapons/berserk/fist_invis", "models/invis_s")
        assert not is_metallic_decl(by_name["models/weapons/berserk/fist"], "models/weapons/berserk/fist_s")
        assert not is_metallic_decl(by_name["models/weapons/berserk/fist_invis"], "models/invis_s")
        assert not is_metallic_decl(by_name["models/mapobjects/corpses/corpse1"], "models/mapobjects/corpses/corpse1_s")
        assert not is_metallic_decl(by_name["models/characters/player/arm2_invis"], "models/invis_s")
        # Organic mapobjects / particles / artifact heart -> False (P2-15 item 1)
        for org_dn, org_st in (
            ("models/mapobjects/delta2/demonpork/monkeyskull", "models/mapobjects/delta2/demonpork/monkeyskull_s"),
            ("models/mapobjects/commoutside/commo_hellhead", "models/mapobjects/commoutside/commo_hellhead_s"),
            ("models/mapobjects/hellbody/hellbody", "models/mapobjects/hellbody/hellbody_s"),
            ("models/mapobjects/helldoll/crucified", "models/mapobjects/helldoll/crucified_s"),
            ("models/mapobjects/meathead/meathead", "models/mapobjects/meathead/meathead_s"),
            ("models/mapobjects/demonrib/demonrib_d", "models/mapobjects/demonrib/demonrib_s"),
            ("particles/flowingblood", "models/mapobjects/teleporter/telecolon1_s"),
            ("models/weapons/artifact/artifact", "models/weapons/artifact/artifact_s"),
        ):
            assert not is_metallic_decl(by_name[org_dn], org_st), (org_dn, org_st)
        # Metallic UAC artifact casing stays metallic
        assert is_metallic_decl(by_name["models/weapons/artifact/artifact_tech"], "models/weapons/artifact/artifact_tech_s")
        # Explicit non-metal surftypes & hell/cave/decal paths -> False
        assert not is_metallic_decl(by_name["models/mapobjects/steve_temp/stetile1grnstone1"], "textures/base_floor/stetile1_s")
        assert not is_metallic_decl(by_name["textures/hell/rockwall"], "textures/hell/rockwall_s")
        assert not is_metallic_decl(by_name["textures/caves/cave1"], "textures/caves/cave1_s")
        assert not is_metallic_decl(by_name["textures/decals/scorch1"], "textures/decals/scorch1_s")
        assert not is_metallic_decl(by_name["textures/object/burgerbox"], "textures/object/sopbox2_s")
        # UAC industrial SURFTYPE_NONE + ricochet -> True
        assert is_metallic_decl(by_name["models/weapons/chainsaw/w_chainsaw_invis"], "models/invis_s")
        assert is_metallic_decl(by_name["textures/base_wall/metalpanel1"], "textures/base_wall/metalpanel1_s")
        assert is_metallic_decl(by_name["textures/base_floor/sfloor"], "textures/base_floor/sfloor_s")
        assert is_metallic_decl(by_name["textures/base_floor/stetile1"], "textures/base_floor/stetile1_s")
        assert is_metallic_decl(by_name["textures/object/sopbox2"], "textures/object/sopbox2_s")
        # Stem split check
        keys = []
        for r in refs:
            d = decls[r.decl_index]
            st, _ = normalize_image(r.img)
            keys.append((st, is_metallic_decl(d, st)))
        m, _, splits = assign_targets_with_metal_split(keys)
        assert m[("models/invis_s", False)] == "models/invis_rmao"
        assert m[("models/invis_s", True)] == "models/invis_metal_rmao"
        assert m[("textures/base_floor/stetile1_s", False)] == "textures/base_floor/stetile1_rmao"
        assert m[("textures/base_floor/stetile1_s", True)] == "textures/base_floor/stetile1_metal_rmao"
        assert m[("textures/object/sopbox2_s", False)] == "textures/object/sopbox2_rmao"
        assert m[("textures/object/sopbox2_s", True)] == "textures/object/sopbox2_metal_rmao"
        assert len(splits) == 3, splits

    # -- 3. Rune decals (_defaultRmao + black-floor clamp + 2px border taper) -----------
    def t_rune_decals_and_black_border():
        # Unit check on fix_rune_decal_rgba
        img = np.full((16, 16, 4), 255, dtype=np.uint8)
        img[..., :3] = 3  # YCoCg near-black background lift
        img[0, :, :3] = (40, 10, 0)   # outer edge glow bleed
        img[1, :, :3] = (40, 10, 0)   # 1px inward glow
        img[6:10, 6:10, :3] = (200, 60, 10)  # bright rune interior
        fixed = fix_rune_decal_rgba(img, black_floor=6, border_px=2)
        # Outer 1px border must be strictly (0, 0, 0)
        assert int(fixed[0, :, :3].max()) == 0 and int(fixed[-1, :, :3].max()) == 0
        assert int(fixed[:, 0, :3].max()) == 0 and int(fixed[:, -1, :3].max()) == 0
        # 1px inward tapered by 0.5 -> (20, 5, 0)
        assert tuple(int(v) for v in fixed[1, 8, :3]) == (20, 5, 0), fixed[1, 8, :3]
        # Near-black interior (3, 3, 3) clamped to (0, 0, 0)
        assert tuple(int(v) for v in fixed[4, 4, :3]) == (0, 0, 0), fixed[4, 4, :3]
        # Bright rune interior untouched
        assert tuple(int(v) for v in fixed[8, 8, :3]) == (200, 60, 10), fixed[8, 8, :3]

        # End-to-end synthetic rune decal + non-YCoCg preference
        with tempfile.TemporaryDirectory(prefix="rmao_rune_") as td:
            base = os.path.join(td, "base")
            out = os.path.join(td, "out")
            os.makedirs(os.path.join(base, "materials"))
            os.makedirs(os.path.join(base, "maps"))
            mtr = (
                "textures/hell/spectrum_symbol_letters_02\n{\n"
                "\tDECAL_MACRO\n\ttranslucent\n\tspectrum 1\n"
                "\t{ blend diffusemap\n\t  map textures/decals/symbol_letters_32d.tga }\n"
                "\t{ blend specularmap\n\t  map textures/decals/symbol_letters_32d.tga }\n"
                "}\n"
                "textures/decals/yesno\n{\n"
                "\tDECAL_MACRO\n\ttranslucent\n"
                "\t{ blend add\n\t  map textures/decals/yesno.tga }\n"
                "}\n"
            )
            with open(os.path.join(base, "materials", "hell.mtr"), "w") as fh:
                fh.write(mtr)
            # Pack BOTH #__0100 (YCoCg lifted to gray) AND #__0200 (clean CFM_DEFAULT) in .resources
            clean_px = np.zeros((8, 8, 4), np.uint8)
            clean_px[..., 3] = 255
            clean_px[0, :, 0] = 20  # edge bleed to be tapered to 0
            clean_px[3:5, 3:5, :3] = (220, 40, 0)
            clean_px[2, 2, :3] = (5, 2, 0)  # <= 6 near-black to be clamped to 0
            b_def = build_bimage(FMT_RGBA8, 8, 8, [(0, 8, 8, clean_px.tobytes())], color_fmt=CFM_DEFAULT, version=10)
            # YCoCg #__0100 that would decode brightly if mistakenly chosen over #__0200
            c_yc = _enc565(128, 128, 0)
            blk_yc = (_alpha_block(180, 180, [0] * 16) + _dxt1_block(c_yc, c_yc, [0] * 16)) * 4
            b_yc = build_bimage(FMT_DXT5, 8, 8, [(0, 8, 8, blk_yc)], color_fmt=CFM_YCOCG_DXT5, version=10)
            with open(os.path.join(base, "maps", "hell1.resources"), "wb") as fh:
                fh.write(build_resources([
                    ("generated/images/textures/decals/symbol_letters_32d#__0100.bimage", b_yc),
                    ("generated/images/textures/decals/symbol_letters_32d#__0200.bimage", b_def),
                    ("generated/images/textures/decals/yesno#__0200.bimage", b_def),
                ]))
            ns = _mk_ns(game_dir=base, out_dir=out, emit_mtr=True, repack_spec=True)
            old, sys.stdout = sys.stdout, io.StringIO()
            try:
                rc = run_convert(ns)
            finally:
                sys.stdout = old
            assert rc == 0
            # No dielectric *_rmao.png created for symbol_letters_32d!
            assert not os.path.exists(os.path.join(out, "textures", "decals", "symbol_letters_32d_rmao.png"))
            with open(os.path.join(out, "materials", "hell.mtr")) as fh:
                rew = fh.read()
            assert "blend rmaomap" in rew and "map _defaultRmao" in rew, rew
            # Fixed rune PNGs exist, chose non-YCoCg #__0200, and have 0 outer border & clamped interior
            for fn in ("symbol_letters_32d.png", "yesno.png"):
                arr = np.asarray(Image.open(os.path.join(out, "textures", "decals", fn)))
                assert int(arr[0, :, :3].max()) == 0, (fn, arr[0, :, :3])
                assert tuple(int(v) for v in arr[2, 2, :3]) == (0, 0, 0), (fn, arr[2, 2])
                assert tuple(int(v) for v in arr[4, 4, :3]) == (220, 40, 0), (fn, arr[4, 4])

    # -- 4. Glass SSR + Grime-Alpha Subtraction + Premult Reflect2 + Precision Checks ---
    def t_glass_repack_and_grime_math():
        # Unit check on build_glass_rmao: outdoor_glass1fx + makealpha(glass1) without double-counting
        ma = np.full((8, 8, 4), 255, dtype=np.uint8)
        ma[:, :4, 3] = 255   # clean half -> grime = 0.0
        ma[:, 4:, 3] = 2     # dirty half -> grime = 1 - 2/255 = 0.992
        fx = np.full((8, 8, 4), 255, dtype=np.uint8)
        fx[:, :4, 3] = 0     # clean half -> grime = 0.0
        fx[:, 4:, 3] = 253   # dirty half -> grime = 253/255 = 0.992
        rmao = build_glass_rmao(None, makealpha_rgba=ma, filter_rgba=fx, filter_is_alpha_grime=True)
        # Clean glass half: eff_spec = 0.94 -> R = 0.06 -> round(0.06*255) = 15, G = 0, B = 255
        assert tuple(int(v) for v in rmao[0, 0]) == (15, 0, 255, 255), rmao[0, 0]
        # Dirty half: eff_spec = 0 -> R = 0.98 -> round(0.98*255) = 250, G = 0, B = 255
        assert tuple(int(v) for v in rmao[0, 7]) == (250, 0, 255, 255), rmao[0, 7]
        # Mid grime (0.35 on both ma and fx -> max=0.35, NOT sum=0.70!)
        ma_mid = np.full((4, 4, 4), 255, dtype=np.uint8)
        ma_mid[..., 3] = int(round((1.0 - 0.35) * 255))
        fx_mid = np.full((4, 4, 4), 255, dtype=np.uint8)
        fx_mid[..., 3] = int(round(0.35 * 255))
        r_mid = build_glass_rmao(None, makealpha_rgba=ma_mid, filter_rgba=fx_mid, filter_is_alpha_grime=True)[0, 0, 0] / 255.0
        assert abs(r_mid - (1.0 - (0.94 - 0.35))) < 0.015, r_mid  # ~0.41, not 0.76!
        # Blend filter RGB stain map (opaque alpha=255): grime = 1 - lum(rgb)
        flt = np.full((4, 4, 4), 255, dtype=np.uint8)
        flt[..., :3] = 128  # lum = 0.502 -> grime = 0.498 -> eff_spec = 0.94 - 0.498 = 0.442 -> R = 0.558
        r_flt = build_glass_rmao(None, None, filter_rgba=flt)[0, 0, 0] / 255.0
        assert abs(r_flt - 0.558) < 0.015, r_flt

        # End-to-end synthetic glass repack testing P1-2, P1-3, P2-5, P2-13, P2-14
        with tempfile.TemporaryDirectory(prefix="rmao_glass_") as td:
            base = os.path.join(td, "base")
            out = os.path.join(td, "out")
            os.makedirs(os.path.join(base, "materials"))
            os.makedirs(os.path.join(base, "maps"))
            glass_mtr = (
                "textures/glass/outdoor_glass1\n{\n\ttranslucent\n\tglass\n\ttwosided\n\tsort decal\n"
                "\t{\n\t\tProgram heatHaze.vfp\n\t\tfragmentMap 0 _currentRender\n\t\tfragmentMap 1 textures/sfx/vp1\n\t}\n"
                "\t{\n\t\tmaskcolor\n\t\tmap makealpha(textures/glass/glass1)\n\t}\n"
                "\t{\n\t\tblend gl_dst_alpha, gl_one\n\t\tmaskalpha\n\t\tcubeMap env/gen2\n\t\tred Parm0\n\t\ttexgen reflect\n\t}\n"
                "\t{\n\t\tblend filter\n\t\tmap textures/glass/outdoor_glass1fx\n\t}\n"
                "}\n"
                "textures/glass/breakyglass1\n{\n\ttranslucent\n\tglass\n"
                "\t{\n\t\tmaskcolor\n\t\tmap makealpha(textures/glass/glass1)\n\t}\n"
                "\t{\n\t\tblend gl_dst_alpha, gl_one\n\t\tmaskalpha\n\t\tcubeMap env/gen2\n\t\tvertexColor\n\t\tcolored\n\t\ttexgen reflect\n\t}\n"
                "}\n"
                "textures/glass/glass1_nvp\n{\n\ttranslucent\n\tglass\n"
                "\t{\n\t\tmaskcolor\n\t\tmap makealpha(textures/glass/glass1)\n\t}\n"
                "\t{\n\t\tblend gl_dst_alpha, gl_one\n\t\tmaskalpha\n\t\tcubeMap env/gen2\n\t\ttexgen reflect\n\t}\n"
                "}\n"
                "textures/sfx/redskyglass\n{\n\ttranslucent\n\tglass\n"
                "\t{\n\t\tblend add\n\t\tcubeMap env/desert2\n\t\ttexgen reflect\n\t}\n"
                "}\n"
                "textures/sfx/techglassadd\n{\n\ttranslucent\n\tglass\n"
                "\t{\n\t\tblend add\n\t\tcubeMap env/sk7\n\t\ttexgen reflect\n\t}\n"
                "}\n"
                "textures/hell/crystal1\n{\n\ttranslucent\n\tglass\n"
                "\tspecularmap textures/hell/crystal1_s\n"
                "\t{\n\t\tblend add\n\t\tcubeMap env/reactor\n\t\ttexgen reflect\n\t}\n"
                "}\n"
                "textures/ice/shatterglass01_ice\n{\n\ttranslucent\n\tglass\n"
                "\tspecularmap textures/ice/sopanel2b_ice\n"
                "\t{\n\t\tblend add\n\t\tcubeMap env/bland\n\t\ttexgen reflect\n\t}\n"
                "}\n"
                "textures/guisurfaces/monglass1\n{\n\ttranslucent\n\tglass\n"
                "\tbumpmap textures/guisurfaces/monglass1_local.tga\n"
                "\tspecularmap textures/guisurfaces/monglass1.tga\n"
                "}\n"
                "textures/sfx/monitor_glass\n{\n\ttranslucent\n\tglass\n"
                "\t{\n\t\tblend filter\n\t\tmap textures/sfx/monitor_glass.tga\n\t\tscale 2, 2\n\t\ttranslate time * 5, time * 3\n\t}\n"
                "\tbumpmap textures/sfx/monitor_glass_local.tga\n"
                "\tspecularmap textures/sfx/monitor_glass_s.tga\n"
                "}\n"
                "textures/glass/ppr_pane\n{\n\ttranslucent\n\tglass\n\tppr\n"
                "\t{\n\t\tblend add\n\t\tcubeMap env/gen2\n\t\ttexgen reflect\n\t}\n"
                "}\n"
                "textures/glass/refract_pane\n{\n\ttranslucent\n\tglass\n"
                "\t{\n\t\tprogram refract\n\t}\n"
                "}\n"
                "textures/sfx/vpwarp_glass\n{\n\ttranslucent\n"
                "\t{\n\t\tprogram heatHaze.vfp\n\t\tfragmentMap 0 _currentRender\n\t}\n"
                "}\n"
            )
            with open(os.path.join(base, "materials", "glass.mtr"), "w") as fh:
                fh.write(glass_mtr)
            b_ma = build_bimage(FMT_RGBA8, 8, 8, [(0, 8, 8, ma.tobytes())], color_fmt=CFM_DEFAULT, version=10)
            fx2 = fx.copy()
            fx2[:, 4:, :3] = (90, 60, 40)
            b_fx = build_bimage(FMT_RGBA8, 8, 8, [(0, 8, 8, fx2.tobytes())], color_fmt=CFM_DEFAULT, version=10)
            mon_s = np.full((4, 4, 4), 255, np.uint8)
            mon_s[..., :3] = 100  # lum=0.392 -> s=0.784 -> R=0.216 -> round=55
            mon_flt = np.full((4, 4, 4), 255, np.uint8)
            mon_flt[..., :3] = 20  # very dark scrolling stain -- MUST be ignored by P2-5!
            b_mons = build_bimage(FMT_RGBA8, 4, 4, [(0, 4, 4, mon_s.tobytes())], color_fmt=CFM_DEFAULT, version=10)
            b_monf = build_bimage(FMT_RGBA8, 4, 4, [(0, 4, 4, mon_flt.tobytes())], color_fmt=CFM_DEFAULT, version=10)
            with open(os.path.join(base, "maps", "m.resources"), "wb") as fh:
                fh.write(build_resources([
                    ("generated/images/makealpha/textures/glass/glass1#__0200.bimage", b_ma),
                    ("generated/images/textures/glass/outdoor_glass1fx#__0200.bimage", b_fx),
                    ("generated/images/textures/sfx/monitor_glass_s#__0000.bimage", b_mons),
                    ("generated/images/textures/sfx/monitor_glass#__0200.bimage", b_monf),
                ]))
            ns = _mk_ns(game_dir=base, out_dir=out, emit_mtr=True, repack_glass=True)
            old, sys.stdout = sys.stdout, io.StringIO()
            try:
                rc = run_convert(ns)
            finally:
                sys.stdout = old
            assert rc == 0
            with open(os.path.join(out, "materials", "glass.mtr")) as fh:
                rew = fh.read()
            decls_out, _, _ = parse_mtr_full(rew)
            dm = {d.name: d for d in decls_out}
            # outdoor_glass1, glass1_nvp & breakyglass1 receive `glass` + `ssr` while keeping ALL retail alpha/reflect/filter stages intact!
            for gname in (
                "textures/glass/outdoor_glass1",
                "textures/glass/glass1_nvp",
                "textures/glass/breakyglass1",
            ):
                gd = dm[gname]
                assert gd.has_glass_marker, gname
                assert gd.has_glass_kw and gd.has_ssr and gd.has_translucent, (gname, gd.top_keywords)
                assert any(st.has_maskcolor for st in gd.stages), gname
                assert any(
                    st.texgen == "reflect"
                    and st.blend_custom == ("gl_dst_alpha", "gl_one")
                    and st.cubemap == "env/gen2"
                    for st in gd.stages
                ), (gname, gd.stages)
                assert not any(st.texgen == "reflect2" for st in gd.stages), gname
                assert not gd.spec_refs, (gname, gd.spec_refs)
            # breakyglass1 still preserves vertexColor + colored on texgen reflect verbatim
            bg = dm["textures/glass/breakyglass1"]
            assert any(st.texgen == "reflect" and st.vertex_color_kw == "vertexColor" and st.has_colored for st in bg.stages), bg.stages
            # P2-13: custom cubemaps preserved untouched
            for cname, exp_cm in (
                ("textures/sfx/redskyglass", "env/desert2"),
                ("textures/sfx/techglassadd", "env/sk7"),
                ("textures/hell/crystal1", "env/reactor"),
            ):
                cd = dm[cname]
                assert not cd.has_ssr and not cd.has_glass_marker, cname
                assert any(st.texgen == "reflect" and st.cubemap == exp_cm for st in cd.stages), (cname, cd.stages)
            # P2-13: unresolved authored speculars & monitor_glass (no reflect stage) untouched
            assert not dm["textures/ice/shatterglass01_ice"].has_ssr
            assert dm["textures/ice/shatterglass01_ice"].spec_refs[0].img == "textures/ice/sopanel2b_ice"
            assert dm["textures/guisurfaces/monglass1"].spec_refs[0].img == "textures/guisurfaces/monglass1.tga"
            assert dm["textures/hell/crystal1"].spec_refs[0].img == "textures/hell/crystal1_s"
            mg = dm["textures/sfx/monitor_glass"]
            assert not mg.has_ssr, mg.top_keywords
            assert not any(st.texgen in ("reflect", "reflect2") for st in mg.stages), mg.stages
            # ppr, refract, and warp-only skipped cleanly
            assert not dm["textures/glass/ppr_pane"].has_ssr
            assert not dm["textures/glass/refract_pane"].has_ssr
            assert not dm["textures/sfx/vpwarp_glass"].has_ssr
            # Zero glass_rmao or outdoor_glass1fx.png emitted in non-destructive glass mode!
            assert not os.path.exists(os.path.join(out, "textures", "glass", "outdoor_glass1_rmao.png"))
            assert not os.path.exists(os.path.join(out, "textures", "sfx", "monitor_glass_rmao.png"))
            assert not os.path.exists(os.path.join(out, "textures", "glass", "outdoor_glass1fx.png"))

    # -- 5. CFM_NORMAL_DXT5 + Diffuse Alpha Recovery + Alpha-Safe USM + Normal Boost ----
    def t_normal_dxt5_diffuse_usm_and_normal_boost():
        # Verify CFM_NORMAL_DXT5 decode (X=A, Y=G, plain 4-color DXT5, no UnRotateNormals, +Y down)
        # Encode X=200 in alpha, Y=80 (-> 6-bit RGB565 expands to 81) in green (with c0 <= c1 for forced 4-color)
        c_low = _enc565(0, 80, 0)
        c_hi = _enc565(0, 80, 123)
        exp_g = ((80 >> 2) << 2) | ((80 >> 2) >> 4)
        blk = _alpha_block(200, 200, [0] * 16) + _dxt1_block(c_low, c_hi, [0] * 16)
        bim = build_bimage(FMT_DXT5, 4, 4, [(0, 4, 4, blk)], color_fmt=CFM_NORMAL_DXT5, version=10)
        px, info = decode_bimage(bim, unpack_normal=True)
        assert info.color_fmt == CFM_NORMAL_DXT5
        assert int(px[0, 0, 0]) == 200 and int(px[0, 0, 1]) == exp_g, px[0, 0]  # X=A=200, Y=G (+Y down intact!)
        nx = (200 / 255.0) * 2.0 - 1.0
        ny = (exp_g / 255.0) * 2.0 - 1.0
        exp_z = int(math.floor((math.sqrt(1.0 - nx * nx - ny * ny) * 0.5 + 0.5) * 255.0 + 0.5))
        assert abs(int(px[0, 0, 2]) - exp_z) <= 1, (px[0, 0, 2], exp_z)

        # Verify CFM_GREEN_ALPHA (#__1000 TD_COVERAGE) decode extracts Green into Alpha
        g_cov = _enc565(0, 192, 0)
        bim_cov = build_bimage(FMT_DXT1, 4, 4, [(0, 4, 4, _dxt1_block(g_cov, g_cov, [0] * 16))],
                               color_fmt=CFM_GREEN_ALPHA, version=10)
        cpx, _ = decode_bimage(bim_cov)
        assert int(cpx[0, 0, 3]) == ((192 >> 2) << 2 | (192 >> 6)), cpx[0, 0]

        # Alpha-safe diffuse +15% USM: uniform bright fg next to black transparent bg -> ZERO halo!
        img = np.zeros((16, 16, 4), dtype=np.uint8)
        img[:, 8:, :3] = 180
        img[:, 8:, 3] = 255
        img[:, :8, :3] = 0
        img[:, :8, 3] = 0
        sharp, has_a = unsharp_mask_diffuse(img, amount=0.15, sigma=1.0)
        assert has_a is True
        # Foreground uniform 180 must stay EXACTLY 180 right up to the alpha=0 border (zero black-bg halo!)
        assert int(sharp[:, 8:, 0].min()) == 180 and int(sharp[:, 8:, 0].max()) == 180, sharp[8, 6:10, 0]
        # Background A==0 gutters untouched and Alpha bit-for-bit identical
        assert np.array_equal(sharp[..., 3], img[..., 3])
        assert int(sharp[:, :8, 0].max()) == 0
        # Opaque edge gets sharpened cleanly (edge contrast increases)
        op = np.full((16, 16, 4), 255, dtype=np.uint8)
        op[:, :8, :3] = 80
        op[:, 8:, :3] = 160
        op_s, op_a = unsharp_mask_diffuse(op, amount=0.15, sigma=1.0)
        assert op_a is False and op_s.shape == (16, 16, 3)
        assert int(op_s[8, 8, 0]) > 160 and int(op_s[8, 7, 0]) < 80, (op_s[8, 7, 0], op_s[8, 8, 0])

        # Normal enhancement: flat (128, 128, 255) has ZERO drift
        flat = np.zeros((8, 8, 4), dtype=np.uint8)
        flat[..., 0] = 128
        flat[..., 1] = 128
        flat[..., 2] = 255
        flat[..., 3] = 255
        f_out = enhance_normal_map(flat, usm_amount=0.15, depth_scale=1.15)
        assert tuple(int(v) for v in f_out[4, 4]) == (128, 128, 255), f_out[4, 4]
        # Moderate tilt boosts XY slope by ~1.15x and preserves +Y sign
        tilt = flat.copy()
        tilt[..., 0] = 160  # +X
        tilt[..., 1] = 96   # -Y (sign must stay < 128!)
        t_out = enhance_normal_map(tilt, usm_amount=0.15, depth_scale=1.15)
        assert int(t_out[4, 4, 0]) > 160 and int(t_out[4, 4, 1]) < 96, t_out[4, 4]
        # Extreme grazing normal enforces strict nz >= 0.05 and unit length
        steep = flat.copy()
        steep[..., 0] = 255
        steep[..., 1] = 255
        s_out = enhance_normal_map(steep, usm_amount=0.15, depth_scale=1.15, min_nz=0.05)
        snx = (s_out[4, 4, 0] / 255.0) * 2.0 - 1.0
        sny = (s_out[4, 4, 1] / 255.0) * 2.0 - 1.0
        snz = (s_out[4, 4, 2] / 255.0) * 2.0 - 1.0
        assert snz >= 0.045, (snx, sny, snz)
        assert abs(math.sqrt(snx * snx + sny * sny + snz * snz) - 1.0) < 0.02, (snx, sny, snz)

    # -- 6. Prebaked addnormals/heightmap rewrite + .tga shadowing + exclusions + MP ----
    def t_diffuse_normals_prebake_tga_and_mp():
        with tempfile.TemporaryDirectory(prefix="rmao_dn_") as td:
            base = os.path.join(td, "base")
            out = os.path.join(td, "out")
            os.makedirs(os.path.join(base, "materials"))
            os.makedirs(os.path.join(base, "maps"))
            os.makedirs(os.path.join(base, "textures", "base_wall"))
            os.makedirs(os.path.join(base, "textures", "wave4a"))
            # Loose .tga in base/ (must trigger uncompressed .tga emission in overlay!)
            tga_diff = np.full((8, 8, 3), 100, dtype=np.uint8)
            tga_diff[:, 4:, :] = 180
            Image.fromarray(tga_diff, "RGB").save(
                os.path.join(base, "textures", "base_wall", "snpanel2rust_d.tga"), format="TGA", compression=None
            )
            # Modern wave4a texture (must be excluded!)
            Image.fromarray(tga_diff, "RGB").save(os.path.join(base, "textures", "wave4a", "mod_d.png"))
            mtr = (
                "textures/base_wall/wall_a\n{\n"
                "\tdiffusemap textures/base_wall/snpanel2rust_d.tga\n"
                "\tbumpmap addnormals(textures/base_wall/wall_local.tga, heightmap(textures/base_wall/wall_h.tga, 5))\n"
                "}\n"
                "textures/base_wall/wall_b\n{\n"
                "\t{ blend diffusemap\n\t  alphaTest 0.5\n\t  map textures/base_wall/grate_d.tga }\n"
                "\tbumpmap textures/base_wall/wall_local.tga\n"
                "}\n"
                "textures/base_wall/web_trans\n{\n"
                "\tdiffusemap textures/base_wall/dual_d.tga\n"
                "}\n"
                "textures/wave4a/modern_test\n{\n"
                "\tdiffusemap textures/wave4a/mod_d.png\n"
                "}\n"
            )
            with open(os.path.join(base, "materials", "walls.mtr"), "w") as fh:
                fh.write(mtr)
            # Pack YCoCg diffuse + #__1000 coverage alpha, YCoCg diffuse + #__0200 alpha,
            # direct normal #__0300, and prebaked addnormals #__0300 in .resources
            c_yc = _enc565(128, 128, 0)
            blk_yc = (_alpha_block(160, 160, [0] * 16) + _dxt1_block(c_yc, c_yc, [0] * 16)) * 4
            b_yc = build_bimage(FMT_DXT5, 8, 8, [(0, 8, 8, blk_yc)], color_fmt=CFM_YCOCG_DXT5, version=10)
            # #__1000 coverage alpha (Green = 0 on left blocks, 255 on right blocks)
            g0 = _enc565(0, 0, 0)
            g1 = _enc565(0, 255, 0)
            blk_cov = _dxt1_block(g0, g0, [0] * 16) + _dxt1_block(g1, g1, [0] * 16) + \
                _dxt1_block(g0, g0, [0] * 16) + _dxt1_block(g1, g1, [0] * 16)
            b_cov = build_bimage(FMT_DXT1, 8, 8, [(0, 8, 8, blk_cov)], color_fmt=CFM_GREEN_ALPHA, version=10)
            # #__0200 default alpha (A=64)
            d200 = np.full((8, 8, 4), 140, np.uint8)
            d200[..., 3] = 64
            b_0200 = build_bimage(FMT_RGBA8, 8, 8, [(0, 8, 8, d200.tobytes())], color_fmt=CFM_DEFAULT, version=10)
            # #__0300 normal (X=160 in A, Y=100 in G)
            cn = _enc565(0, 100, 123)
            blk_n = (_alpha_block(160, 160, [0] * 16) + _dxt1_block(cn, cn, [0] * 16)) * 4
            b_norm = build_bimage(FMT_DXT5, 8, 8, [(0, 8, 8, blk_n)], color_fmt=CFM_NORMAL_DXT5, version=10)
            with open(os.path.join(base, "maps", "m.resources"), "wb") as fh:
                fh.write(build_resources([
                    ("generated/images/textures/base_wall/grate_d#__0100.bimage", b_yc),
                    ("generated/images/textures/base_wall/grate_d#__1000.bimage", b_cov),
                    ("generated/images/textures/base_wall/dual_d#__0100.bimage", b_yc),
                    ("generated/images/textures/base_wall/dual_d#__0200.bimage", b_0200),
                    ("generated/images/textures/base_wall/wall_local#__0300.bimage", b_norm),
                    ("generated/images/addnormals/textures/base_wall/wall_local/heightmap/textures/base_wall/wall_h/5#__0300.bimage", b_norm),
                ]))
            ns = _mk_ns(game_dir=base, out_dir=out, emit_mtr=True, repack_diffuse_normals=True, jobs=2)
            old, sys.stdout = sys.stdout, io.StringIO()
            try:
                rc = run_convert(ns)
            finally:
                sys.stdout = old
            assert rc == 0
            # 1) .tga shadowing: snpanel2rust_d emitted as .tga (NOT .png)
            assert os.path.isfile(os.path.join(out, "textures", "base_wall", "snpanel2rust_d.tga"))
            assert not os.path.exists(os.path.join(out, "textures", "base_wall", "snpanel2rust_d.png"))
            # 2) #__1000 coverage alpha recovered into RGBA grate_d.png
            grate = np.asarray(Image.open(os.path.join(out, "textures", "base_wall", "grate_d.png")))
            assert grate.shape == (8, 8, 4) and int(grate[0, 0, 3]) == 0 and int(grate[0, 7, 3]) == 255, grate[0, :, 3]
            # 3) #__0200 companion alpha recovered into RGBA dual_d.png
            dual = np.asarray(Image.open(os.path.join(out, "textures", "base_wall", "dual_d.png")))
            assert dual.shape == (8, 8, 4) and int(dual[0, 0, 3]) == 64, dual[0, 0]
            # 4) Modern wave4a excluded
            assert not os.path.exists(os.path.join(out, "textures", "wave4a", "mod_d.png"))
            # 5) Prebaked addnormals rewritten in .mtr & standalone normal PNG written
            with open(os.path.join(out, "materials", "walls.mtr")) as fh:
                rew = fh.read()
            assert "addnormals(" not in rew and "textures/_baked_bump/" in rew, rew
            baked_files = os.listdir(os.path.join(out, "textures", "_baked_bump"))
            assert len(baked_files) == 1 and baked_files[0].endswith(".png"), baked_files
            bn = np.asarray(Image.open(os.path.join(out, "textures", "_baked_bump", baked_files[0])))
            assert bn.shape == (8, 8, 3) and int(bn[4, 4, 0]) > 160 and int(bn[4, 4, 1]) < 100, bn[4, 4]

    # -- 6b. Strict 2-pass idempotency across ALL modes (P1-4) --------------------------
    def t_two_pass_idempotency_all_modes():
        with tempfile.TemporaryDirectory(prefix="rmao_idem2_") as td:
            base = os.path.join(td, "base")
            ov1 = os.path.join(td, "overlay1")
            ov2 = os.path.join(td, "overlay2")
            ov3 = os.path.join(td, "overlay3_nomani")
            os.makedirs(os.path.join(base, "materials"))
            os.makedirs(os.path.join(base, "maps"))
            os.makedirs(os.path.join(base, "textures", "base_wall"))

            # Loose legacy .tga diffuse in base
            tga_diff = np.full((8, 8, 3), 90, dtype=np.uint8)
            tga_diff[:, 4:, :] = 170
            Image.fromarray(tga_diff, "RGB").save(
                os.path.join(base, "textures", "base_wall", "snpanel2rust_d.tga"), format="TGA", compression=None
            )

            mtr = (
                "textures/base_wall/panel1\n{\n"
                "\tdiffusemap textures/base_wall/snpanel2rust_d.tga\n"
                "\tbumpmap addnormals(textures/base_wall/wall_local.tga, heightmap(textures/base_wall/wall_h.tga, 5))\n"
                "\tspecularmap textures/base_wall/panel1_s.tga\n"
                "}\n"
                "textures/base_wall/panel2\n{\n"
                "\tdiffusemap textures/base_wall/panel2_d.tga\n"
                "\tbumpmap textures/base_wall/wall_local.tga\n"
                "}\n"
                "textures/decals/yesno\n{\n"
                "\tDECAL_MACRO\n\ttranslucent\n"
                "\t{ blend add\n\t  map textures/decals/yesno.tga }\n"
                "}\n"
                "textures/glass/glass1\n{\n\ttranslucent\n\tglass\n"
                "\t{ maskcolor\n\t  map makealpha(textures/glass/glass1) }\n"
                "\t{ blend gl_dst_alpha, gl_one\n\t  maskalpha\n\t  cubeMap env/gen2\n\t  texgen reflect }\n"
                "}\n"
                "textures/glass/outdoor_glass1\n{\n\ttranslucent\n\tglass\n"
                "\t{ maskcolor\n\t  map makealpha(textures/glass/glass1) }\n"
                "\t{ blend gl_dst_alpha, gl_one\n\t  maskalpha\n\t  cubeMap env/gen2\n\t  texgen reflect }\n"
                "\t{ blend filter\n\t  map textures/glass/outdoor_glass1fx }\n"
                "}\n"
                "textures/glass/breakyglass1\n{\n\ttranslucent\n\tglass\n"
                "\t{ maskcolor\n\t  map makealpha(textures/glass/glass1) }\n"
                "\t{ blend gl_dst_alpha, gl_one\n\t  maskalpha\n\t  cubeMap env/gen2\n\t  vertexColor\n\t  texgen reflect }\n"
                "}\n"
            )
            with open(os.path.join(base, "materials", "combo.mtr"), "w") as fh:
                fh.write(mtr)

            # Build clean legacy bimages in base/maps/m.resources
            spec_px = np.full((4, 4, 4), 255, np.uint8)
            spec_px[..., :3] = 80
            b_spec = build_bimage(FMT_RGBA8, 4, 4, [(0, 4, 4, spec_px.tobytes())], color_fmt=CFM_DEFAULT, version=10)
            diff2 = np.full((8, 8, 4), 255, np.uint8)
            diff2[:, :4, :3] = 70
            diff2[:, 4:, :3] = 180
            b_diff2 = build_bimage(FMT_RGBA8, 8, 8, [(0, 8, 8, diff2.tobytes())], color_fmt=CFM_DEFAULT, version=10)
            cn = _enc565(0, 100, 123)
            blk_n = (_alpha_block(170, 170, [0] * 16) + _dxt1_block(cn, cn, [0] * 16)) * 4
            b_norm = build_bimage(FMT_DXT5, 8, 8, [(0, 8, 8, blk_n)], color_fmt=CFM_NORMAL_DXT5, version=10)
            rune_px = np.zeros((8, 8, 4), np.uint8)
            rune_px[..., 3] = 255
            rune_px[1, :, :3] = (40, 20, 0)
            rune_px[3:5, 3:5, :3] = (200, 50, 10)
            b_rune = build_bimage(FMT_RGBA8, 8, 8, [(0, 8, 8, rune_px.tobytes())], color_fmt=CFM_DEFAULT, version=10)
            ma = np.full((8, 8, 4), 255, np.uint8)
            ma[:, :4, 3] = 255
            ma[:, 4:, 3] = 2
            fx = np.full((8, 8, 4), 255, np.uint8)
            fx[:, :4, 3] = 0
            fx[:, 4:, 3] = 253
            b_ma = build_bimage(FMT_RGBA8, 8, 8, [(0, 8, 8, ma.tobytes())], color_fmt=CFM_DEFAULT, version=10)
            b_fx = build_bimage(FMT_RGBA8, 8, 8, [(0, 8, 8, fx.tobytes())], color_fmt=CFM_DEFAULT, version=10)
            with open(os.path.join(base, "maps", "m.resources"), "wb") as fh:
                fh.write(build_resources([
                    ("generated/images/textures/base_wall/panel1_s#__0000.bimage", b_spec),
                    ("generated/images/textures/base_wall/panel2_d#__0200.bimage", b_diff2),
                    ("generated/images/textures/base_wall/wall_local#__0300.bimage", b_norm),
                    ("generated/images/addnormals/textures/base_wall/wall_local/heightmap/textures/base_wall/wall_h/5#__0300.bimage", b_norm),
                    ("generated/images/textures/decals/yesno#__0200.bimage", b_rune),
                    ("generated/images/makealpha/textures/glass/glass1#__0200.bimage", b_ma),
                    ("generated/images/textures/glass/outdoor_glass1fx#__0200.bimage", b_fx),
                ]))

            # PASS 1: base -> overlay1 (--all --emit-mtr)
            m1_path = os.path.join(td, "m1.json")
            old_out, old_err = sys.stdout, sys.stderr
            sys.stdout, sys.stderr = io.StringIO(), io.StringIO()
            try:
                rc1 = run_convert(_mk_ns(game_dir=base, out_dir=ov1, all=True, emit_mtr=True, manifest=m1_path))
            finally:
                sys.stdout, sys.stderr = old_out, old_err
            assert rc1 == 0
            assert os.path.isfile(os.path.join(ov1, OVERLAY_MANIFEST_NAME))
            with open(os.path.join(ov1, "materials", "combo.mtr")) as fh:
                mtr_p1 = fh.read()
            assert "bump-v2, spec-v2" in mtr_p1 and "glass-v2" in mtr_p1, mtr_p1
            assert "maskcolor" in mtr_p1 and "gl_dst_alpha, gl_one" in mtr_p1, mtr_p1
            assert not os.path.exists(os.path.join(ov1, "textures", "glass", "glass1_rmao.png"))
            assert not os.path.exists(os.path.join(ov1, "textures", "glass", "outdoor_glass1_rmao.png"))
            # Capture Pass 1 pixel hashes for every generated image
            nrm_p1 = np.asarray(Image.open(os.path.join(ov1, "textures", "base_wall", "wall_local.png")))
            dif_p1 = np.asarray(Image.open(os.path.join(ov1, "textures", "base_wall", "panel2_d.png")))
            tga_p1 = np.asarray(Image.open(os.path.join(ov1, "textures", "base_wall", "snpanel2rust_d.tga")))
            run_p1 = np.asarray(Image.open(os.path.join(ov1, "textures", "decals", "yesno.png")))
            assert tuple(int(v) for v in run_p1[1, 4, :3]) == (20, 10, 0)  # 0.5x border taper once

            # PASS 2A: overlay1 + base -> overlay2 (with overlay1 manifest present)
            m2_path = os.path.join(td, "m2.json")
            old_out, old_err = sys.stdout, sys.stderr
            sys.stdout, sys.stderr = io.StringIO(), io.StringIO()
            try:
                rc2 = run_convert(_mk_ns(game_dir=ov1, base_dir=[base], out_dir=ov2, all=True, emit_mtr=True, manifest=m2_path))
            finally:
                sys.stdout, sys.stderr = old_out, old_err
            assert rc2 == 0
            with open(m2_path) as fh:
                m2 = json.load(fh)
            assert m2["summary"]["mtr_files_with_changes"] == 0, m2["summary"]
            assert m2["summary"]["total_jobs_planned"] == 0, m2["summary"]
            assert not os.path.exists(os.path.join(ov2, "materials", "combo.mtr"))
            assert not os.path.exists(os.path.join(ov2, "textures", "converted", "glass_clean_rmao.png"))

            # PASS 2B: Delete overlay1's manifest JSON and re-run to verify PNG tEXt + .mtr marker resilience!
            os.unlink(os.path.join(ov1, OVERLAY_MANIFEST_NAME))
            m3_path = os.path.join(td, "m3.json")
            old_out, old_err = sys.stdout, sys.stderr
            sys.stdout, sys.stderr = io.StringIO(), io.StringIO()
            try:
                rc3 = run_convert(_mk_ns(game_dir=ov1, base_dir=[base], out_dir=ov3, all=True, emit_mtr=True, manifest=m3_path))
            finally:
                sys.stdout, sys.stderr = old_out, old_err
            assert rc3 == 0
            with open(m3_path) as fh:
                m3 = json.load(fh)
            # 0 additional .mtr edits, 0 glass grime loss, 0 compounded PNGs (normals/diffuse/runes skipped via PNG tEXt!)
            assert m3["summary"]["mtr_files_with_changes"] == 0, m3["summary"]
            assert not os.path.exists(os.path.join(ov3, "textures", "base_wall", "wall_local.png"))
            assert not os.path.exists(os.path.join(ov3, "textures", "base_wall", "panel2_d.png"))
            assert not os.path.exists(os.path.join(ov3, "textures", "decals", "yesno.png"))
            assert not os.path.exists(os.path.join(ov3, "textures", "converted", "glass_clean_rmao.png"))

            # PASS 2C: --in-place on non-manifest loose .tga/.png MUST REFUSE without --force (and refuse self-source!)
            ip_dir = os.path.join(td, "inplace_test")
            os.makedirs(os.path.join(ip_dir, "materials"))
            os.makedirs(os.path.join(ip_dir, "textures", "base_wall"))
            with open(os.path.join(ip_dir, "materials", "t.mtr"), "w") as fh:
                fh.write("textures/base_wall/a { diffusemap textures/base_wall/snpanel2rust_d.tga }\n")
            Image.fromarray(tga_diff, "RGB").save(
                os.path.join(ip_dir, "textures", "base_wall", "snpanel2rust_d.tga"), format="TGA", compression=None
            )
            old_out, old_err = sys.stdout, sys.stderr
            sys.stdout, sys.stderr = io.StringIO(), io.StringIO()
            try:
                rc_ip = run_convert(_mk_ns(game_dir=ip_dir, in_place=True, repack_diffuse_normals=True, emit_mtr=True))
                rc_ip_force = run_convert(_mk_ns(game_dir=ip_dir, in_place=True, force=True, repack_diffuse_normals=True, emit_mtr=True))
            finally:
                sys.stdout, sys.stderr = old_out, old_err
            assert rc_ip == 3, rc_ip              # refused!
            assert rc_ip_force == 3, rc_ip_force  # sole loose source == target -> STILL refused even with --force!
            # Verify original .tga is byte-for-byte untouched
            assert np.array_equal(np.asarray(Image.open(os.path.join(ip_dir, "textures", "base_wall", "snpanel2rust_d.tga"))), tga_diff)

            # PASS 2D: Incremental multi-pass marker merge (pass1 spec -> pass2 bump -> pass3 all == 0 edits)
            inc_ov = os.path.join(td, "inc_ov")
            old_out, old_err = sys.stdout, sys.stderr
            sys.stdout, sys.stderr = io.StringIO(), io.StringIO()
            try:
                rc_s = run_convert(_mk_ns(game_dir=base, out_dir=inc_ov, repack_spec=True, emit_mtr=True))
                rc_b = run_convert(_mk_ns(game_dir=inc_ov, base_dir=[base], in_place=True, repack_diffuse_normals=True, emit_mtr=True))
                rc_a = run_convert(_mk_ns(game_dir=inc_ov, base_dir=[base], in_place=True, all=True, emit_mtr=True))
                rc_a2 = run_convert(_mk_ns(game_dir=inc_ov, base_dir=[base], in_place=True, all=True, emit_mtr=True,
                                           manifest=os.path.join(td, "inc_m.json")))
            finally:
                sys.stdout, sys.stderr = old_out, old_err
            assert rc_s == 0 and rc_b == 0 and rc_a == 0 and rc_a2 == 0, (rc_s, rc_b, rc_a, rc_a2)
            with open(os.path.join(inc_ov, "materials", "combo.mtr")) as fh:
                inc_mtr = fh.read()
            assert "// convert_legacy_spec_to_rmao: bump-v2, spec-v2" in inc_mtr, inc_mtr
            assert "// convert_legacy_spec_to_rmao: glass-v2" in inc_mtr, inc_mtr
            with open(os.path.join(td, "inc_m.json")) as fh:
                inc_m = json.load(fh)
            assert inc_m["summary"]["mtr_files_with_changes"] == 0 and inc_m["summary"]["total_jobs_planned"] == 0, inc_m["summary"]
            # Confirm zero pixel compounding across incremental runs vs clean pass 1
            assert np.array_equal(np.asarray(Image.open(os.path.join(inc_ov, "textures", "base_wall", "wall_local.png"))), nrm_p1)
            assert np.array_equal(np.asarray(Image.open(os.path.join(inc_ov, "textures", "base_wall", "panel2_d.png"))), dif_p1)
            assert np.array_equal(np.asarray(Image.open(os.path.join(inc_ov, "textures", "base_wall", "snpanel2rust_d.tga"))), tga_p1)
            assert np.array_equal(np.asarray(Image.open(os.path.join(inc_ov, "textures", "decals", "yesno.png"))), run_p1)

    # -- 6c. P2-15 regressions (webs/urine sheen, makealpha leaf protection, #__0200 priority, reuse check, warn)
    def t_p2_15_regressions():
        with tempfile.TemporaryDirectory(prefix="rmao_p215_") as td:
            base = os.path.join(td, "base")
            out = os.path.join(td, "out")
            os.makedirs(os.path.join(base, "materials"))
            os.makedirs(os.path.join(base, "maps"))
            os.makedirs(os.path.join(base, "textures", "base_wall"))
            # Pre-existing dielectric RMAO for a metallic wall stem -> reuse check must NOT blindly reuse G=0!
            pre_diel = np.zeros((4, 4, 4), np.uint8)
            pre_diel[..., 0] = 200
            pre_diel[..., 2] = 255
            pre_diel[..., 3] = 255
            Image.fromarray(pre_diel, "RGBA").save(os.path.join(base, "textures", "base_wall", "panel_rmao.png"))

            mtr = (
                # Spectrum decal -> _defaultRmao
                "textures/hell/spectrum_symbol03\n{\n\tDECAL_MACRO\n\ttranslucent\n\tspectrum 1\n"
                "\tdiffusemap textures/decals/symbol03.tga\n\tspecularmap textures/decals/symbol03.tga\n}\n"
                # Non-rune decals / webs -> MUST NOT get _defaultRmao (keep authored sheen!)
                "textures/decals/urine_stain\n{\n\tDECAL_MACRO\n\ttranslucent\n"
                "\tdiffusemap textures/decals/urine_stain.tga\n\tspecularmap textures/decals/urine_stain.tga\n}\n"
                "textures/decals/glass_on_floor\n{\n\ttranslucent\n"
                "\tdiffusemap textures/decals/glass_on_floor.tga\n\tspecularmap textures/decals/glass_on_floor.tga\n}\n"
                "textures/sfx/web1\n{\n\tflesh\n\ttranslucent\n"
                "\tdiffusemap textures/sfx/web1.tga\n\tspecularmap textures/sfx/web1.tga\n}\n"
                # Opaque pentabase uses makealpha(pentastic1) -> MUST protect pentastic1 from rune black-floor pass!
                "textures/hell/pentabase\n{\n\tstone\n\tdiffusemap textures/hell/pentabase.tga\n"
                "\t{ maskcolor\n\t  map makealpha(textures/hell/pentastic1.tga) }\n}\n"
                "textures/hell/pentastic1_spectrum\n{\n\tDECAL_MACRO\n\ttranslucent\n\tspectrum 1\n"
                "\t{ blend diffusemap\n\t  map textures/hell/pentastic1.tga }\n}\n"
                # Belt2 has BOTH #__0200 (real alpha=123) and #__1000 (lossy alpha=40) -> #__0200 MUST win!
                "models/characters/player/belt2\n{\n\tdiffusemap models/characters/player/belt2.tga\n}\n"
                # Metallic wall whose existing panel_rmao.png is dielectric G=0 -> reuse check must split!
                "textures/base_wall/panel\n{\n\tspecularmap textures/base_wall/panel_s.tga\n}\n"
                # Split stem for --repack-spec without --emit-mtr warning check
                "models/characters/player/arm2_invis\n{\n\ttranslucent\n\tspecularmap models/invis_s.tga\n}\n"
                "models/weapons/chainsaw/w_chainsaw_invis\n{\n\tricochet\n\ttranslucent\n\tspecularmap models/invis_s.tga\n}\n"
            )
            with open(os.path.join(base, "materials", "p215.mtr"), "w") as fh:
                fh.write(mtr)

            px_hi = np.full((4, 4, 4), 255, np.uint8)
            px_hi[..., :3] = 100
            b_hi = build_bimage(FMT_RGBA8, 4, 4, [(0, 4, 4, px_hi.tobytes())], color_fmt=CFM_DEFAULT, version=10)
            px_rune = np.zeros((8, 8, 4), np.uint8)
            px_rune[..., 3] = 255
            px_rune[0, :, :3] = 15
            px_rune[4, 4, :3] = 200
            b_rune = build_bimage(FMT_RGBA8, 8, 8, [(0, 8, 8, px_rune.tobytes())], color_fmt=CFM_DEFAULT, version=10)
            c_yc = _enc565(128, 128, 0)
            blk_yc = (_alpha_block(160, 160, [0] * 16) + _dxt1_block(c_yc, c_yc, [0] * 16))
            b_yc = build_bimage(FMT_DXT5, 4, 4, [(0, 4, 4, blk_yc)], color_fmt=CFM_YCOCG_DXT5, version=10)
            g40 = _enc565(0, 40, 0)
            b_1000 = build_bimage(FMT_DXT1, 4, 4, [(0, 4, 4, _dxt1_block(g40, g40, [0] * 16))], color_fmt=CFM_GREEN_ALPHA, version=10)
            d200 = np.full((4, 4, 4), 150, np.uint8)
            d200[..., 3] = 123
            b_0200 = build_bimage(FMT_RGBA8, 4, 4, [(0, 4, 4, d200.tobytes())], color_fmt=CFM_DEFAULT, version=10)
            with open(os.path.join(base, "maps", "m.resources"), "wb") as fh:
                fh.write(build_resources([
                    ("generated/images/textures/decals/symbol03#__0200.bimage", b_rune),
                    ("generated/images/textures/decals/urine_stain#__0000.bimage", b_hi),
                    ("generated/images/textures/decals/glass_on_floor#__0000.bimage", b_hi),
                    ("generated/images/textures/sfx/web1#__0000.bimage", b_hi),
                    ("generated/images/textures/hell/pentastic1#__0200.bimage", b_rune),
                    ("generated/images/models/characters/player/belt2#__0100.bimage", b_yc),
                    ("generated/images/models/characters/player/belt2#__1000.bimage", b_1000),
                    ("generated/images/models/characters/player/belt2#__0200.bimage", b_0200),
                    ("generated/images/textures/base_wall/panel_s#__0000.bimage", b_hi),
                    ("generated/images/models/invis_s#__0000.bimage", b_hi),
                ]))

            # Check warning when --repack-spec runs without --emit-mtr and metal splits exist
            err_buf = io.StringIO()
            old_out, old_err = sys.stdout, sys.stderr
            sys.stdout, sys.stderr = io.StringIO(), err_buf
            try:
                rc_w = run_convert(_mk_ns(game_dir=base, dry_run=True, repack_spec=True, emit_mtr=False))
            finally:
                sys.stdout, sys.stderr = old_out, old_err
            assert rc_w == 0
            assert "stem splits (*_metal_rmao.png) without --emit-mtr" in err_buf.getvalue(), err_buf.getvalue()

            # Full run with --all --emit-mtr
            m_path = os.path.join(td, "m.json")
            old_out, old_err = sys.stdout, sys.stderr
            sys.stdout, sys.stderr = io.StringIO(), io.StringIO()
            try:
                rc = run_convert(_mk_ns(game_dir=base, out_dir=out, all=True, emit_mtr=True, manifest=m_path))
            finally:
                sys.stdout, sys.stderr = old_out, old_err
            assert rc == 0
            with open(os.path.join(out, "materials", "p215.mtr")) as fh:
                rew = fh.read()
            decls_out, _, _ = parse_mtr_full(rew)
            dm = {d.name: d for d in decls_out}
            # 1) Spectrum rune gets _defaultRmao; urine_stain, glass_on_floor, web1 keep authored sheen!
            assert dm["textures/hell/spectrum_symbol03"].spec_refs[0].img == "_defaultRmao"
            assert dm["textures/decals/urine_stain"].spec_refs[0].img == "textures/decals/urine_stain_rmao.png"
            assert dm["textures/decals/glass_on_floor"].spec_refs[0].img == "textures/decals/glass_on_floor_rmao.png"
            assert dm["textures/sfx/web1"].spec_refs[0].img == "textures/sfx/web1_rmao.png"
            # 2) pentastic1 skipped by rune pass (makealpha protected leaf!), while symbol03 IS fixed!
            assert not os.path.exists(os.path.join(out, "textures", "hell", "pentastic1.png"))
            assert os.path.isfile(os.path.join(out, "textures", "decals", "symbol03.png"))
            # 3) belt2 preferred #__0200 (alpha=123) over #__1000 (alpha=40)
            belt = np.asarray(Image.open(os.path.join(out, "models", "characters", "player", "belt2.png")))
            assert belt.shape == (4, 4, 4) and int(belt[0, 0, 3]) == 123, belt[0, 0]
            # 4) Reuse mode mismatch: metallic panel allocated panel_metal_rmao.png with G > 0!
            assert dm["textures/base_wall/panel"].spec_refs[0].img == "textures/base_wall/panel_metal_rmao.png"
            pm = np.asarray(Image.open(os.path.join(out, "textures", "base_wall", "panel_metal_rmao.png")))
            assert int(pm[0, 0, 1]) > 0, pm[0, 0]
            # 5) targets_shadowing_existing_files reports across all emitted passes (not spec-only!)
            with open(m_path) as fh:
                mani = json.load(fh)
            sh_by_kind = mani["summary"]["targets_shadowing_existing_by_kind"]
            assert sh_by_kind.get("diffuse", 0) >= 1 and sh_by_kind.get("rune_decal", 0) >= 1, sh_by_kind
            assert mani["summary"]["rune_decals_protected_skipped"] == 1, mani["summary"]

    # -- 7. Existing core decoders, containers, lexer, collisions, symlink & pk4 tests --
    def t_cli_flags():
        ap = build_arg_parser()
        ns0 = ap.parse_args([])
        assert _active_repack_modes(ns0) == (True, False, False)
        assert _effective_metallic_mode(ns0) == "none"
        assert _effective_metallic_mode(ap.parse_args(["--no-metallic"])) == "none"
        assert _effective_metallic_mode(ap.parse_args(["--with-metallic"])) == "auto"
        assert _effective_metallic_mode(ap.parse_args(["--metallic-mode", "auto"])) == "auto"
        assert _active_repack_modes(ap.parse_args(["--all"])) == (True, True, True)
        assert _active_repack_modes(ap.parse_args(["--repack-glass"])) == (False, True, False)
        assert ap.parse_args(["--workers", "8"]).jobs == 8
        assert ap.parse_args(["--jobs", "4"]).jobs == 4
        assert ap.parse_args(["--force"]).force is True
        assert ns0.roughness_curve == DEFAULT_ROUGHNESS_CURVE
        for curve in SPEC_ROUGHNESS_CURVES:
            assert ap.parse_args(["--roughness-curve", curve]).roughness_curve == curve

    def t_curve_change_idempotency():
        with tempfile.TemporaryDirectory() as td:
            base = os.path.join(td, "base")
            os.makedirs(os.path.join(base, "textures", "test"), exist_ok=True)
            os.makedirs(os.path.join(base, "materials"), exist_ok=True)
            spec = np.full((8, 8, 4), (100, 100, 100, 255), np.uint8)
            Image.fromarray(spec, "RGBA").save(os.path.join(base, "textures", "test", "wall_s.png"))
            with open(os.path.join(base, "materials", "test.mtr"), "w") as fh:
                fh.write("textures/test/wall\n{\n\tspecularmap textures/test/wall_s.png\n}\n")
            ns1 = _mk_ns(game_dir=base, in_place=True, emit_mtr=False, metallic_mode="none", roughness_curve="sq_25x")
            old, sys.stdout = sys.stdout, io.StringIO()
            try:
                assert run_convert(ns1) == 0
            finally:
                sys.stdout = old
            p_rmao = os.path.join(base, "textures", "test", "wall_rmao.png")
            r_sq25 = int(np.asarray(Image.open(p_rmao))[0, 0, 0])
            # Re-running with cal_pbr over an existing sq_25x tree MUST regenerate instead of skipping
            ns2 = _mk_ns(game_dir=base, in_place=True, emit_mtr=False, metallic_mode="none", roughness_curve="cal_pbr")
            old, sys.stdout = sys.stdout, io.StringIO()
            try:
                assert run_convert(ns2) == 0
            finally:
                sys.stdout = old
            r_cal = int(np.asarray(Image.open(p_rmao))[0, 0, 0])
            assert r_cal != r_sq25 and r_cal == spec_to_rmao_scalar(100, 100, 100, is_metal=False, roughness_curve="cal_pbr")[0], (r_sq25, r_cal)
            vfs_chk = VFS([base])
            assert vfs_chk.is_already_generated("textures/test/wall_rmao.png", "spec_rmao", is_metal=False, roughness_curve="cal_pbr")
            assert not vfs_chk.is_already_generated("textures/test/wall_rmao.png", "spec_rmao", is_metal=False, roughness_curve="sq_25x")

    def t_dxt1():
        red, blue = _enc565(255, 0, 0), _enc565(0, 0, 255)
        idx = [0, 1, 2, 3] * 4
        px = decode_dxt1(_dxt1_block(red, blue, idx), 4, 4)
        assert tuple(px[0, 0]) == (255, 0, 0, 255) and tuple(px[0, 1]) == (0, 0, 255, 255)
        assert tuple(px[0, 2]) == (170, 0, 85, 255) and tuple(px[0, 3]) == (85, 0, 170, 255)
        px = decode_dxt1(_dxt1_block(blue, red, idx), 4, 4)
        assert tuple(px[1, 2]) == (127, 0, 127, 255) and tuple(px[1, 3]) == (0, 0, 0, 0)
        g = _enc565(0, 255, 0)
        data = _dxt1_block(red, red, [0] * 16) + _dxt1_block(g, g, [0] * 16) + \
            _dxt1_block(blue, blue, [0] * 16) + _dxt1_block(0xFFFF, 0xFFFF, [0] * 16)
        px = decode_dxt1(data, 6, 5)
        assert px.shape == (5, 6, 4)
        assert tuple(px[0, 0, :3]) == (255, 0, 0) and tuple(px[0, 5, :3]) == (0, 255, 0)
        assert tuple(px[4, 0, :3]) == (0, 0, 255) and tuple(px[4, 5, :3]) == (255, 255, 255)

    def t_dxt5():
        aidx = list(range(8)) * 2
        blk = _alpha_block(255, 0, aidx) + _dxt1_block(_enc565(0, 0, 255), _enc565(255, 0, 0), [0, 1, 2, 3] * 4)
        px = decode_dxt5(blk, 4, 4)
        alphas = [255, 0, 218, 182, 145, 109, 72, 36]
        assert [int(px[0, i, 3]) for i in range(4)] == alphas[:4]
        assert [int(px[1, i, 3]) for i in range(4)] == alphas[4:]
        assert tuple(px[0, 3, :3]) == (170, 0, 85)
        blk = _alpha_block(10, 200, aidx) + _dxt1_block(0, 0, [0] * 16)
        px = decode_dxt5(blk, 4, 4)
        assert [int(v) for v in px[0, :, 3]] + [int(v) for v in px[1, :, 3]] == [10, 200, 48, 86, 124, 162, 0, 255]

    def t_ycocg():
        def ref(co, cg, s, y):
            co, cg, s, y = co / 255.0, cg / 255.0, s / 255.0, y / 255.0
            z = 1.0 / (s * 31.875 + 1.0)
            vec = (co * z, cg * z, z, y)
            rows = ((1.0, -1.0, 0.0, 1.0), (0.0, 1.0, -0.50196078, 1.0), (-1.0, -1.0, 1.00392156, 1.0))
            return tuple(int(math.floor(min(max(sum(a * b for a, b in zip(vec, row)), 0), 1) * 255 + 0.5))
                         for row in rows)
        assert tuple(ycocg_to_rgb(np.array([[128, 128, 0, 128]], np.uint8))[0, :3]) == (128, 128, 128)
        rng = np.random.default_rng(7)
        t = rng.integers(0, 256, size=(500, 4), dtype=np.uint8)
        out = ycocg_to_rgb(t)
        for k in range(t.shape[0]):
            assert tuple(int(v) for v in out[k, :3]) == ref(*[int(v) for v in t[k]]), t[k]
        c = _enc565(192, 64, 8)
        blk = _alpha_block(100, 100, [0] * 16) + _dxt1_block(c, c, [0] * 16)
        px, _ = decode_bimage(build_bimage(FMT_DXT5, 4, 4, [(0, 4, 4, blk)], color_fmt=CFM_YCOCG_DXT5))
        raw = decode_dxt5(blk, 4, 4)[0, 0]
        assert tuple(int(v) for v in px[0, 0, :3]) == ref(*[int(v) for v in raw])

    def t_bimage_v10_v11_formats():
        w, h = 4, 2
        rgba = bytes(range(32))
        for version in (10, 11):
            px, info = decode_bimage(build_bimage(FMT_RGBA8, w, h, [(0, w, h, rgba), (1, 2, 1, bytes(8))],
                                                  version=version))
            assert info.version == version and px.shape == (2, 4, 4) and tuple(px[0, 1]) == (4, 5, 6, 7)
        lum = bytes([0, 50, 100, 150, 200, 250, 1, 2])
        px, _ = decode_bimage(build_bimage(FMT_LUM8, w, h, [(0, w, h, lum)], version=10))
        assert tuple(px[0, 1]) == (50, 50, 50, 255)
        px, _ = decode_bimage(build_bimage(FMT_INT8, w, h, [(0, w, h, lum)]))
        assert tuple(px[0, 1]) == (50, 50, 50, 50)
        px, _ = decode_bimage(build_bimage(FMT_ALPHA, w, h, [(0, w, h, lum)]))
        assert tuple(px[0, 2]) == (255, 255, 255, 100)
        px, _ = decode_bimage(build_bimage(FMT_L8A8, w, h, [(0, w, h, bytes([9, 77] * 8))]))
        assert tuple(px[1, 3]) == (9, 9, 9, 77)
        c = _enc565(255, 128, 0)
        px, _ = decode_bimage(build_bimage(FMT_RGB565, w, h, [(0, w, h, struct.pack(">H", c) * 8)]))
        assert tuple(px[0, 0]) == ((31 * 527 + 23) >> 6, (32 * 259 + 33) >> 6, 0, 255)
        blk = _dxt1_block(_enc565(255, 255, 255), 0, [0] * 16)
        px, _ = decode_bimage(build_bimage(FMT_DXT1, 3, 3, [(0, 3, 3, blk)], version=10))
        assert px.shape == (3, 3, 4) and int(px[2, 2, 0]) == 255
        info_v12 = parse_bimage_header(build_bimage(FMT_BC7_SRGB, 4, 4, [(0, 4, 4, b"\0" * 16)], version=12))
        assert info_v12.version == 12 and info_v12.fmt == FMT_BC7_SRGB

    def t_dds():
        blk = _dxt1_block(_enc565(255, 0, 0), _enc565(0, 0, 255), [1] * 16)
        hdr = bytearray(128)
        hdr[0:4] = b"DDS "
        struct.pack_into("<IIII", hdr, 4, 124, 0x1007, 4, 4)
        struct.pack_into("<II4s", hdr, 76, 32, 0x4, b"DXT1")
        px = decode_dds(bytes(hdr) + blk)
        assert tuple(px[3, 3]) == (0, 0, 255, 255)
        hdr2 = bytearray(hdr)
        struct.pack_into("<II4sIIIII", hdr2, 76, 32, 0x41, b"\0\0\0\0", 32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000)
        px = decode_dds(bytes(hdr2) + bytes([10, 20, 30, 40]) * 16)
        assert tuple(px[0, 0]) == (30, 20, 10, 40)

    def t_resources_container():
        bim = build_bimage(FMT_LUM8, 2, 2, [(0, 2, 2, bytes([0, 64, 128, 255]))], version=10)
        blob = build_resources([("Generated\\Images\\Textures\\Foo\\Bar_S#__0000.bimage", bim),
                                ("materials/x.mtr", b"m { }")])
        assert struct.unpack(">I", blob[:4])[0] == RESOURCE_FILE_MAGIC
        to, tl = struct.unpack(">II", blob[4:12])
        ents = parse_resources_table(blob[to:to + tl])
        assert ents[0][0] == "generated/images/textures/foo/bar_s#__0000.bimage"
        assert blob[ents[0][1]:ents[0][1] + ents[0][2]] == bim
        assert blob[to + 4:to + 8] == struct.pack("<i", len(ents[0][0]))

    def t_mtr_rewrite_and_collisions():
        decls, refs, warns = parse_mtr_full(SELFTEST_MTR)
        assert not warns, warns
        stems = sorted({normalize_image(r.img)[0] for r in refs if classify_ref(r, decls[r.decl_index]) == "convert"})
        assert "textures/commented/never" not in " ".join(stems) and "notthis" not in " ".join(stems)
        assert "fake" not in " ".join(stems)
        mapping, _ = assign_targets(stems)
        assert mapping["models/test/dm_laser"] == "models/test/dm_laser_spec_rmao"
        assert mapping["models/test/dm_laser_s"] == "models/test/dm_laser_rmao"
        doc = MtrDoc("materials/t.mtr", "materials/t.mtr", "t", SELFTEST_MTR.encode(), SELFTEST_MTR, refs, warns, decls=decls)
        key_paths = {(s, False): t + ".png" for s, t in mapping.items() if "unshipped" not in s}
        edits = _collect_doc_edits(doc, True, False, False, "none", key_paths, {}, {}, set(), False)
        out = apply_edits(doc.text, edits)
        if out != SELFTEST_MTR_EXPECTED:
            import difflib
            raise AssertionError("rewrite mismatch:\n" + "".join(difflib.unified_diff(
                SELFTEST_MTR_EXPECTED.splitlines(True), out.splitlines(True), "expected", "got")))
        # Idempotent
        decls2, refs2, _ = parse_mtr_full(out)
        doc2 = MtrDoc("m", "m", "t", out.encode(), out, refs2, [], decls=decls2)
        edits2 = _collect_doc_edits(doc2, True, False, False, "none", {}, {}, {}, set(), False)
        assert apply_edits(doc2.text, edits2) == out

    def t_collision_triples():
        mapping, moves = assign_targets(["a/foo", "a/foo_s", "a/foo_spec", "a/foo_spec_s", "b/x_s"])
        assert len(set(mapping.values())) == len(mapping)
        assert mapping["a/foo_s"] == "a/foo_rmao" and mapping["a/foo_spec_s"] == "a/foo_spec_rmao"
        assert mapping["a/foo"] == "a/foo_spec2_rmao"
        assert mapping["a/foo_spec"] == "a/foo_spec_spec_rmao"
        assert moves and moves[0]["moved"] == "a/foo"
        assert assign_targets(["c/_s"])[0]["c/_s"] == "c/_s_rmao"

    def t_symlink_refusal_and_materialize():
        with tempfile.TemporaryDirectory(prefix="rmao_selftest_") as td:
            base = os.path.join(td, "stock_base")
            os.makedirs(os.path.join(base, "textures", "wall"))
            os.makedirs(os.path.join(base, "materials"))
            with open(os.path.join(base, "textures", "wall", "a_d.tga"), "wb") as fh:
                fh.write(b"diffuse")
            with open(os.path.join(base, "materials", "m.mtr"), "wb") as fh:
                fh.write(b"stock mtr")
            mod = os.path.join(td, "mod_base")
            os.makedirs(mod)
            os.symlink(os.path.join(base, "textures"), os.path.join(mod, "textures"))
            os.makedirs(os.path.join(mod, "materials"))
            os.symlink(os.path.join(base, "materials", "m.mtr"), os.path.join(mod, "materials", "m.mtr"))
            w = SafeWriter(mod, materialize=False, dry_run=False)
            for rel in ("textures/wall/a_rmao.png", "materials/m.mtr"):
                try:
                    w.prepare_file(rel)
                    raise AssertionError("symlink write was not refused: " + rel)
                except RefusedError:
                    pass
            assert os.path.islink(os.path.join(mod, "textures"))
            w = SafeWriter(mod, materialize=True, dry_run=False)
            p = w.prepare_file("textures/wall/a_rmao.png")
            write_file_nofollow(mod, p, b"rmao")
            assert not os.path.islink(os.path.join(mod, "textures"))
            assert not os.path.exists(os.path.join(base, "textures", "wall", "a_rmao.png"))

    def t_end_to_end():
        old_err = sys.stderr
        sys.stderr = io.StringIO()
        try:
            _t_end_to_end()
        finally:
            sys.stderr = old_err

    def _t_end_to_end():
        with tempfile.TemporaryDirectory(prefix="rmao_selftest_") as td:
            game = os.path.join(td, "game")
            stock = os.path.join(td, "stock")
            out = os.path.join(td, "out")
            os.makedirs(os.path.join(game, "materials"))
            os.makedirs(os.path.join(game, "textures", "test"))
            os.makedirs(os.path.join(game, "models", "test"))
            os.makedirs(os.path.join(stock, "maps"))
            with open(os.path.join(game, "materials", "t.mtr"), "w", newline="") as fh:
                fh.write(SELFTEST_MTR)
            Image.fromarray(np.full((4, 4, 3), 255, np.uint8)).save(os.path.join(game, "textures", "test", "Mat1_S.tga"))
            Image.fromarray(np.full((4, 4, 3), 60, np.uint8)).save(os.path.join(game, "textures", "test", "stage_spec.png"))
            Image.fromarray(np.full((4, 4, 3), 30, np.uint8)).save(os.path.join(game, "textures", "test", "quoted_s.jpg"))
            Image.fromarray(np.full((4, 4, 4), 7, np.uint8)).save(os.path.join(game, "models", "test", "layer_b_rmao.png"))
            c = _enc565(128, 128, 128)
            b1 = build_bimage(FMT_DXT1, 4, 4, [(0, 4, 4, _dxt1_block(c, c, [0] * 16))], version=10)
            b2 = build_bimage(FMT_LUM8, 2, 2, [(0, 2, 2, bytes([200] * 4))], version=11)
            with open(os.path.join(stock, "maps", "m1.resources"), "wb") as fh:
                fh.write(build_resources([
                    ("generated/images/models/test/dm_laser#__0000.bimage", b1),
                    ("generated/images/models/test/dm_laser_s#__0000_m1.bimage", b2),
                ]))
            ns = _mk_ns(game_dir=game, base_dir=[stock], out_dir=out, emit_mtr=True,
                        manifest=os.path.join(out, "manifest.json"), jobs=1)
            old, sys.stdout = sys.stdout, io.StringIO()
            try:
                rc = run_convert(ns)
            finally:
                sys.stdout = old
            assert rc == 0
            with open(os.path.join(out, "materials", "t.mtr"), newline="") as fh:
                assert fh.read() == SELFTEST_MTR_EXPECTED
            px = np.asarray(Image.open(os.path.join(out, "textures", "test", "mat1_rmao.png")))
            assert tuple(int(v) for v in px[0, 0]) == spec_to_rmao_scalar(255, 255, 255, False)
            # Verify overlay (removing makeintensity line)
            with open(os.path.join(out, "materials", "t.mtr"), "r+", newline="") as fh:
                txt = fh.read().replace("\tspecularmap\tmakeintensity( textures/test/prog_s.tga )\r\n", "")
                fh.seek(0)
                fh.truncate()
                fh.write(txt)
            vns = _mk_ns(game_dir=game, base_dir=[stock], out_dir=out, allow_missing=True)
            old, sys.stdout = sys.stdout, io.StringIO()
            try:
                assert run_verify(vns) == 0
                vns.allow_missing = False
                assert run_verify(vns) == 1
            finally:
                sys.stdout = old

    def t_pk4_override_mtr_preservation():
        with tempfile.TemporaryDirectory(prefix="rmao_selftest_pk4_") as td:
            base = os.path.join(td, "base")
            os.makedirs(os.path.join(base, "materials"))
            os.makedirs(os.path.join(base, "textures", "test"))
            Image.fromarray(np.full((4, 4, 3), 120, np.uint8)).save(os.path.join(base, "textures", "test", "wall_s.tga"))
            decals_mtr = (
                "textures/test/wall\r\n{\r\n\tspecularmap textures/test/wall_s.tga\r\n}\r\n"
                "textures/decals/splat1\r\n{\r\n\t{ blend gl_zero, gl_one_minus_src_color\r\n"
                "\t  map textures/decals/splat1.tga }\r\n}\r\n"
            )
            with open(os.path.join(base, "materials", "decals.mtr"), "w", newline="") as fh:
                fh.write(decals_mtr)
            blood_mtr_bytes = (
                "textures/decals/splat1\r\n{\r\n"
                "\tbumpmap heightmap( textures/decals/splat1.tga, 1 )\r\n"
                "\t{ maskalpha\r\n\t  texgen reflect2\r\n\t  cubeMap env/genb\r\n\t}\r\n}\r\n"
            ).encode("latin-1")
            with zipfile.ZipFile(os.path.join(base, "_rbdoom_blood.pk4"), "w") as zf:
                zf.writestr("materials/_rbdoom_decals_blood.mtr", blood_mtr_bytes)
            out1 = os.path.join(td, "out1")
            ns = _mk_ns(game_dir=base, out_dir=out1, emit_mtr=True, manifest=os.path.join(out1, "manifest.json"))
            old, sys.stdout = sys.stdout, io.StringIO()
            try:
                rc = run_convert(ns)
            finally:
                sys.stdout = old
            assert rc == 0
            with open(os.path.join(out1, "materials", "_rbdoom_decals_blood.mtr"), "rb") as fh:
                assert fh.read() == blood_mtr_bytes

    check("Direct 2x spec->RMAO math, Rec.601 lum, contrast & vector==scalar", t_math_direct2x_and_contrast)
    check("Def D metallic vs strict char/monster/fist/organic dielectric + _metal_rmao split", t_def_d_metallic_and_stem_split)
    check("Rune/spectrum decal _defaultRmao + non-YCoCg decode + <=6 clamp + 2px border taper", t_rune_decals_and_black_border)
    check("Glass SSR + premult reflect2 + vertexColor + custom cubemaps + no-fx-soften + grime", t_glass_repack_and_grime_math)
    check("CFM_NORMAL_DXT5 RxGB decode (+Y down), #__1000 coverage, alpha-safe USM, normal boost (nz>=0.05)",
          t_normal_dxt5_diffuse_usm_and_normal_boost)
    check("Prebaked addnormals rewrite, #__1000/#__0200 alpha recovery, .tga shadowing & fork MP",
          t_diffuse_normals_prebake_tga_and_mp)
    check("Strict 2-pass idempotency across ALL modes (0 .mtr edits, 0 pixel compounding, 0 grime loss, --in-place guard)",
          t_two_pass_idempotency_all_modes)
    check("P2-15 regressions (webs/urine sheen, makealpha leaf protection, #__0200 priority, reuse check, warn, shadow audit)",
          t_p2_15_regressions)
    check("CLI flags (--all, --repack-*, --workers/--jobs, --no-metallic, --force)", t_cli_flags)
    check("Curve-change idempotency (sq_25x -> cal_pbr regenerates instead of skipping)", t_curve_change_idempotency)
    check("DXT1 decode (4-colour, 3-colour + punch-through, crop 6x5)", t_dxt1)
    check("DXT5 decode (8- and 6-step alpha, forced 4-colour)", t_dxt5)
    check("YCoCg-DXT5 ConvertYCoCgToRGB (500 random texels + bimage path)", t_ycocg)
    check(".bimage v10/v11 headers + RGBA8/LUM8/INT8/ALPHA/L8A8/RGB565/DXT1", t_bimage_v10_v11_formats)
    check(".dds header parser (DXT1, BGRA8)", t_dds)
    check(".resources container (<i strLen, >II offset/length, \\ -> /, lowercase)", t_resources_container)
    check(".mtr comment/quote-faithful rewrite, CRLF, idempotence, dm_laser vs dm_laser_s", t_mtr_rewrite_and_collisions)
    check("target collision disambiguation (foo / foo_s / foo_spec / foo_spec_s)", t_collision_triples)
    check("symlink refusal + --materialize-overlay never mutates link targets", t_symlink_refusal_and_materialize)
    check("end-to-end: loose + .resources bimage sources, reuse, overlay, --verify", t_end_to_end)
    check(".pk4 higher-priority materials/_*.mtr override preservation with --emit-mtr", t_pk4_override_mtr_preservation)
    nfail = sum(1 for r in results if not r[1])
    log("self-test: %d passed, %d failed" % (len(results) - nfail, nfail))
    return 1 if nfail else 0


