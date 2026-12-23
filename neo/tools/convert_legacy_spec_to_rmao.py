#!/usr/bin/env python3
"""
convert_legacy_spec_to_rmao.py  --  Doom 3 / RBDOOM-3-BFG PBR Asset Repacker
============================================================================

Standalone (Python 3 stdlib + PIL + numpy, ZERO dependency on the compiled engine)
offline asset repacker and surgical `.mtr` rewriter for Doom 3 / RBDOOM-3-BFG:

1. Specular -> PBR RMAO (`--repack-spec`, default when no repack flag is passed):
   * Direct Doom 3 2x specular conversion (no KennyPBR fourth-root compression):
       spec_lum  = 0.299 * r + 0.587 * g + 0.114 * b        (normalized [0, 1])
       s         = clamp( 2.0 * spec_lum, 0.0, 1.0 )
       roughness = clamp( 1.0 - s, 0.08, 0.98 )             (R channel, uint8)
       metallic  = round( s * 0.85 * 255 ) or 0             (G channel, uint8)
       ao        = 255                                      (B channel, uint8)
   * Def D metallic classification + strict Character/Monster/Corpse dielectric
     override (G = 0 on ALL characters, monsters, corpses, gibs even if `.mtr`
     declares `metal`, ALL explicit non-metal surftypes, and ALL hell/cave/rock/
     dirt/flesh/organic/decal paths). Shared stems colliding between metallic
     and dielectric/character decls are split cleanly into `<stem>_rmao.png`
     (dielectric) and `<stem>_metal_rmao.png` (metallic).
   * Translucent `DECAL_MACRO` spectrum / additive black-background rune decals
     whose specularmap equals diffusemap emit `rmaomap _defaultRmao` (eliminating
     dielectric F0=0.04 gray quad boxes) while leaving non-rune translucent decals
     and spiderwebs with their authored sheen, and repack eligible non-protected
     rune textures from non-YCoCg retail `.bimage`s with a <= 6/255 near-black
     clamp and 2px outer border taper to (0, 0, 0).

2. Glass SSR & Grime-Subtracted RMAO (`--repack-glass`):
   * Marks eligible generic-cubemap (`env/gen2` / `env/bland`) translucent
     glass/window materials with `glass` and `ssr` (preserving art-directed custom
     cubemaps, skipping `ppr`, `refract`, warp-only, and unresolved-spec decls,
     and never injecting `reflect2` where the retail decl had none).
   * Rewrites legacy `maskcolor` / `GL_DST_ALPHA` / `texgen reflect` reflection
     hacks cleanly to premultiplied `{ blend gl_one, gl_one_minus_src_alpha;
     map _white; texgen reflect2 }`, preserving `vertexColor` / `colored` and
     propagating `vertexColor` to glass `bumpmap` and `rmaomap` stages so
     breakable glass shards fade cleanly.
   * Subtracts static glass detail/grime alphas (`outdoor_glass1fx` alpha,
     `makealpha` inverted alpha, untransformed `blend filter` stain luminance)
     from glass specularity directly into `*_rmao.png` roughness (`G = 0, B = 255`).

3. Diffuse & Normal Map Repacking (`--repack-diffuse-normals`):
   * Decodes retail diffuse `.bimage`s (`CFM_YCOCG_DXT5`), recovering opacity
     alpha by preferring `#__0200` (`CFM_DEFAULT`, 8-bit alpha) whenever it carries
     genuine non-opaque alpha over lossy `#__1000` (`CFM_GREEN_ALPHA`), so
     alphaTest cutouts and translucent materials keep clean alpha.
   * Applies wrap-padded alpha-safe +15% unsharp mask to legacy diffuse maps.
   * Decodes retail `CFM_NORMAL_DXT5` RxGB (`X = A, Y = G`, plain 4-color DXT5,
     preserving Doom 3 `+Y down` tangent space) and prebaked `addnormals(...)` /
     `heightmap(...)` `#__0300` `.bimage`s, applies +15% unsharp mask + 1.15x XY
     slope boost with strict `nz >= 0.05` unit-length renormalization, emits
     standalone normal maps, and surgically rewrites prebaked bump programs in
     overlay `.mtr`s so `Image_program.cpp` never corrupts shared `arg1` mixes.
   * Emits uncompressed `.tga` (instead of `.png`) for any stem shadowed by a
     loose or `.pk4` `.tga` in `base/`, and skips modern PBR/test/GUI/light/
     particle/`makealpha`/`heightmap`-leaf textures.

Typical use
-----------
  # read-only dry-run audit
  convert_legacy_spec_to_rmao.py --game-dir NecroGameBuild/base --all --dry-run

  # full non-destructive overlay (spec + glass + diffuse/normals + .mtr)
  convert_legacy_spec_to_rmao.py --game-dir NecroGameBuild/base --out-dir /path/overlay \\
      --all --emit-mtr --workers 16 --manifest /path/overlay/repack_manifest.json

  # mod tree layered over stock tree
  convert_legacy_spec_to_rmao.py --game-dir owedfarm/base --base-dir NecroGameBuild/base \\
      --out-dir /path/overlay_owed --all --emit-mtr --workers 16

  # verify overlay
  convert_legacy_spec_to_rmao.py --game-dir NecroGameBuild/base --out-dir /path/overlay \\
      --verify --allow-missing

  convert_legacy_spec_to_rmao.py --self-test
"""

from __future__ import annotations

import argparse
import bisect
import concurrent.futures
import hashlib
import io
import json
import math
import multiprocessing
import os
import re
import stat
import struct
import sys
import tempfile
import time
import zipfile
import zlib
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Sequence, Set, Tuple

try:
    import numpy as np
except ImportError:  # pragma: no cover
    sys.stderr.write("convert_legacy_spec_to_rmao.py: numpy is required (pip install numpy)\n")
    raise
try:
    from PIL import Image, PngImagePlugin
except ImportError:  # pragma: no cover
    sys.stderr.write("convert_legacy_spec_to_rmao.py: Pillow is required (pip install pillow)\n")
    raise

TOOL_VERSION = "2.1"
OVERLAY_MANIFEST_NAME = ".convert_legacy_spec_to_rmao_manifest.json"
PNG_META_KEY = "convert_legacy_spec_to_rmao"
MTR_MARKER_PREFIX = "// convert_legacy_spec_to_rmao:"
MTR_MARKER_RE = re.compile(r"//\s*convert_legacy_spec_to_rmao:\s*([A-Za-z0-9_., -]+)")
MARKER_SPEC = "spec-v2"
MARKER_GLASS = "glass-v2"
MARKER_BUMP = "bump-v2"

# ----------------------------------------------------------------------------------------
# engine constants (neo/renderer/Image.h, BinaryImageData.h, File_Resource.h)
# ----------------------------------------------------------------------------------------
RESOURCE_FILE_MAGIC = 0xD000000D
BIMAGE_MAGIC_BFG = 0x0A4D4942  # 'B' | 'I'<<8 | 'M'<<16 | 10<<24  (v10)
BIMAGE_MAGIC = 0x0B4D4942      # v11 (BC6H / BC7 era)
BIMAGE_MAGIC_BC7 = 0x0C4D4942  # v12 (BC7 / BC7_SRGB)

FMT_NONE, FMT_RGBA8, FMT_XRGB8, FMT_ALPHA, FMT_L8A8, FMT_LUM8, FMT_INT8 = 0, 1, 2, 3, 4, 5, 6
FMT_DXT1, FMT_DXT5, FMT_DEPTH, FMT_X16, FMT_Y16_X16, FMT_RGB565 = 7, 8, 9, 10, 11, 12
FMT_BC6H, FMT_BC7, FMT_BC7_SRGB = 20, 21, 25
FMT_NAMES = {
    0: "FMT_NONE", 1: "FMT_RGBA8", 2: "FMT_XRGB8", 3: "FMT_ALPHA", 4: "FMT_L8A8", 5: "FMT_LUM8",
    6: "FMT_INT8", 7: "FMT_DXT1", 8: "FMT_DXT5", 9: "FMT_DEPTH", 10: "FMT_X16", 11: "FMT_Y16_X16",
    12: "FMT_RGB565", 20: "FMT_BC6H", 21: "FMT_BC7", 25: "FMT_BC7_SRGB",
}
SUPPORTED_BIMAGE_FORMATS = {
    FMT_RGBA8, FMT_XRGB8, FMT_ALPHA, FMT_L8A8, FMT_LUM8, FMT_INT8, FMT_DXT1, FMT_DXT5, FMT_RGB565,
}

CFM_DEFAULT, CFM_NORMAL_DXT5, CFM_YCOCG_DXT5, CFM_GREEN_ALPHA, CFM_NORMAL_DXT5_NV = 0, 1, 2, 3, 4

DTT_CUBIC = 2  # textureType_t: DTT_DISABLED, DTT_2D, DTT_CUBIC, DTT_2D_ARRAY

# textureUsage_t indices used in generated .bimage names ("#__%02d%02d" usage, cube)
TD_SPECULAR, TD_DIFFUSE, TD_DEFAULT, TD_BUMP, TD_FONT, TD_LIGHT = 0, 1, 2, 3, 4, 5
TD_LOOKUP_TABLE_MONO, TD_LOOKUP_TABLE_ALPHA, TD_LOOKUP_TABLE_RGB1, TD_LOOKUP_TABLE_RGBA = 6, 7, 8, 9
TD_COVERAGE = 10
TD_SPECULAR_PBR_RMAO, TD_SPECULAR_PBR_RMAOD = 12, 13
TD_DIFFUSE_SLOT = 28

# Usage preference orders per asset role
BIMAGE_USAGE_PREFERENCE = [
    TD_SPECULAR, TD_DIFFUSE, TD_DEFAULT, TD_LIGHT,
    TD_LOOKUP_TABLE_RGBA, TD_LOOKUP_TABLE_RGB1, TD_LOOKUP_TABLE_MONO,
]
DIFFUSE_USAGE_PREFERENCE = [TD_DIFFUSE, TD_DEFAULT, TD_SPECULAR]
RUNE_DIFFUSE_USAGE_PREFERENCE = [TD_DEFAULT, TD_SPECULAR, TD_DIFFUSE]
FILTER_USAGE_PREFERENCE = [TD_DEFAULT, TD_DIFFUSE, TD_SPECULAR]
BUMP_USAGE_PREFERENCE = [TD_BUMP]

IMAGE_EXTS = (".png", ".tga", ".jpg", ".jpeg", ".dds", ".bmp")
STRIPPABLE_EXTS = IMAGE_EXTS + (".exr", ".hdr")
EXT_FALLBACK_ORDER = [".png", ".tga", ".jpg", ".jpeg", ".dds", ".bmp"]
CLEAN_SOURCE_SKIP_DIRS = ("generated", "_tb", "screenshots", "rmao_overlay")

# ----------------------------------------------------------------------------------------
# material keyword & classification tables
# ----------------------------------------------------------------------------------------
LEGACY_SHORTHAND = {"specularmap": "rmaomap", "specularmap2": "rmaomap2"}
RMAO_SHORTHAND = {"rmaomap", "pbrmap", "reflectionmap", "rmaomap2", "pbrmap2"}
SHORTHAND2 = {"specularmap2", "rmaomap2", "pbrmap2"}
DIFFUSE_SHORTHAND = {"diffusemap", "diffusemap2"}
BUMP_SHORTHAND = {"bumpmap", "normalmap", "bumpmap2", "normalmap2"}
BLEND_SPEC_LEGACY = "specularmap"
BLEND_SPEC_RMAO = {"rmaomap"}
BLEND_DIFFUSE = {"diffusemap"}
BLEND_BUMP = {"bumpmap", "normalmap"}

INTRINSIC_KEEP = {"_chromespec": "_chromeSpec", "_plasticspec": "_plasticSpec", "_defaultrmao": "_defaultRmao"}
WHITE_TARGET_STEM = "textures/converted/white_spec_rmao"
WHITE_METAL_TARGET_STEM = "textures/converted/white_spec_metal_rmao"
GLASS_CLEAN_TARGET_STEM = "textures/converted/glass_clean_rmao"
BAKED_BUMP_DIR = "textures/_baked_bump"
VERIFY_OK_INTRINSICS = set(INTRINSIC_KEEP)

# Surface-type keywords (neo/renderer/Material.cpp infoParms[])
METAL_SURFTYPES = frozenset({"metal", "ricochet"})
NON_METAL_SURFTYPES = frozenset({"stone", "flesh", "wood", "cardboard", "plastic", "glass", "liquid"})
ALL_SURFTYPES = METAL_SURFTYPES | NON_METAL_SURFTYPES

# Strict non-metal Character / Monster / Corpse / Gib / Viewmodel-Hand classification
CHAR_MONSTER_PREFIXES = (
    "models/characters/",
    "models/monsters/",
    "models/gibs/",
    "models/mapobjects/corpses/",
    "models/mapobjects/skeleton_gibs/",
    "models/mapobjects/dead_sentry/",
    "models/weapons/hands/",
    "models/weapons/berserk/",
)
CHAR_MONSTER_EXACT_DECLS = frozenset({
    "models/johnc/stest",
    "ase/bfgguy",
    "ase/bfgguy_v",
    "shaderdemos/sargenoselfshadow",
    "shaderdemos/sargenoshadow",
    "shaderdemos/sargehighquality",
    "shaderdemos/mumble",
    "shaderdemos/hmumble",
    "texture/smf/skeleton",
    "models/weapons/berserk/fist",
    "models/weapons/berserk/fist_invis",
})
SENECA_CHAR_HINTS = ("char", "npc", "head", "body", "marine", "scientist", "monster", "zombie", "corpse", "flesh")

# Strict non-metal organic / hell / cave / rock / dirt / decal path prefixes
NON_METAL_PATH_PREFIXES = (
    "textures/hell/",
    "textures/helld3xp/",
    "textures/caves/",
    "textures/cavesd3xp/",
    "textures/rock/",
    "textures/rockd3xp/",
    "textures/dirt/",
    "textures/dirty/",
    "textures/decals/",
    "textures/decals2/",
    "textures/decalsd3xp/",
    "textures/splat",
    "textures/flesh/",
    "textures/wood/",
    "textures/ice/",
    "textures/liquid/",
    "textures/particles/",
    "textures/erebus/",
    "textures/sfx/web",
    "textures/pat/pj_web",
    "textures/pat/slime",
    "textures/david/ribwallsharprock",
    "d3xp/bloodstone/",
    "particles/",
    "substances/wood/",
    "models/mapobjects/hell/",
    "models/mapobjects/hellgrowth/",
    "models/mapobjects/hellskulls/",
    "models/mapobjects/hellbody/",
    "models/mapobjects/hellbodyb/",
    "models/mapobjects/helldoll/",
    "models/mapobjects/hellhorn/",
    "models/mapobjects/skullgate/",
    "models/mapobjects/alphalabs3/vagary/",
    "models/mapobjects/demonmuseum/",
    "models/mapobjects/demonrib/",
    "models/mapobjects/delta2/demonpork/",
    "models/mapobjects/commoutside/commo_hellhead",
    "models/mapobjects/meathead/",
    "models/mapobjects/teleporter/telegoo",
    "models/mapobjects/teleporter/teleskull",
    "models/mapobjects/teleporter/telecolon",
    "models/mapobjects/tables/bunkbed/blanket",
    "models/mapobjects/tables/bunkbed/mattress",
    "models/mapobjects/tables/bunkbed/pillow",
    "models/mapobjects/filler/burgereat",
    "models/mapobjects/filler/lunchbag",
    "models/mapobjects/radiogoop/nukerock",
    "models/mapobjects/radiogoop/nukewall",
    "models/mapobjects/veg/",
    "models/ctf/d3ctf2/rockface",
    "models/items/powerups/invisbrain",
    "models/items/powerups/berserker",
    "models/weapons/artifact/artifact_s",
    "models/weapons/artifact/artifact3rd",
    "models/weapons/artifact/artifact_petrified",
    "models/weapons/artifact/artifact_fx",
    "models/weapons/artifact/worm",
    "models/weapons/blood_orb/",
    "models/particles/",
)
NON_METAL_EXACT_DECLS = frozenset({
    "models/weapons/artifact/artifact",
})

# Generic Doom 3 glass cubemaps eligible for SSR + reflect2 upgrade (custom art-directed cubemaps are preserved)
GLASS_GENERIC_CUBEMAPS = frozenset({"env/gen2", "env/bland"})
STAGE_TEX_XFORM_KEYWORDS = frozenset({"scale", "translate", "scroll", "rotate", "centerscale", "shear"})

# UAC / industrial / weapon / prop path prefixes where SURFTYPE_NONE defaults to metal (Def D)
UAC_INDUSTRIAL_METAL_PREFIXES = (
    "textures/base_",
    "textures/lab",
    "textures/recyc",
    "textures/mcity",
    "textures/tech",
    "textures/door",
    "textures/trim",
    "textures/wall",
    "textures/floor",
    "textures/pipes",
    "textures/panel",
    "textures/object/",
    "textures/enpro/",
    "textures/alphalabs/",
    "textures/phobos/",
    "textures/researchoutpost/",
    "textures/washroom/",
    "textures/morgue/",
    "textures/outside/",
    "textures/ctf/",
    "specialcase/delta1/",
    "models/weapons/",
    "models/items/",
    "models/mapobjects/",
    "models/seneca/",
    "models/ctf/",
    "models/md5/vehicles/",
    "models/shwood/marsrover/",
)

# Exclusions for diffuse/normal & glass repacking (modern authored PBR / engine tests / UI / lights / particles)
MODERN_OR_TEST_PREFIXES = (
    "models/mapobjects/pbr/",
    "models/mapobjects/sponza/",
    "models/mapobjects/veg/",
    "models/dmm/",
    "models/jd/",
    "models/ms/",
    "textures/cc0textures_",
    "textures/polyhaven/",
    "textures/lofi/",
    "textures/test/",
    "textures/wave4a/",
    "textures/wave4b/",
    "textures/wave4c/",
    "textures/floor_tile/",
    "textures/trim/",
    "textures/layout/",
    "textures/p3show/",
    "textures/owed/",
    "textures/_baked_bump/",
    "textures/converted/",
)

NON_DIFFUSE_NORMAL_PREFIXES = (
    "fonts/",
    "guis/",
    "gui/",
    "ui/",
    "_tb/",
    "screenshots/",
    "lights/",
    "fog/",
    "env/",
    "sky/",
    "maps/",
    "textures/particles/",
    "models/particles/",
)

LIGHT_MATERIAL_KEYWORDS = frozenset({"lightfalloffimage", "foglight", "blendlight", "ambientlight"})

# Top-level material directives that consume 1+ tokens (excluded from standalone top_keywords)
TOP_SKIP_LINE_DIRECTIVES = frozenset({"renderbump", "renderbumpflat", "decalinfo"})
TOP_ONE_ARG_DIRECTIVES = frozenset({
    "qer_editorimage", "description", "sort", "spectrum", "guisurf", "qer_trans",
    "metallic", "roughness", "transmission", "lightfalloffimage", "deform",
})

# Glass base specular default when a clean glass material has no separate specularmap
GLASS_DEFAULT_BASE_SPEC = 0.94  # clean glass roughness = 1.0 - 0.94 = 0.06 (in 0.05..0.08 crisp SSR band)
GLASS_ROUGH_MIN = 0.045
GLASS_ROUGH_MAX = 0.98
SPEC_ROUGH_MIN = 0.08
SPEC_ROUGH_MAX = 0.98
SPEC_METALLIC_SCALE = 0.85
NORMAL_MIN_NZ = 0.05

SPEC_ROUGHNESS_CURVES = ("linear_2x", "sq_2x", "linear_35x", "sq_25x", "sq_3x", "cal_pbr")
DEFAULT_ROUGHNESS_CURVE = "cal_pbr"
_ROUGHNESS_CURVE_PARAMS = {
    "linear_2x": (2.0, 1.0, 0.08, 0.98),
    "sq_2x": (2.0, 2.0, 0.08, 0.98),
    "linear_35x": (3.5, 1.0, 0.08, 0.98),
    "sq_25x": (2.5, 2.0, 0.06, 0.98),
    "sq_3x": (3.0, 2.0, 0.05, 0.98),
    "cal_pbr": (1.6, 0.85, 0.28, 0.96),
}

# ----------------------------------------------------------------------------------------
# logging
# ----------------------------------------------------------------------------------------
_VERBOSE = False


def log(msg: str) -> None:
    sys.stdout.write(msg + "\n")
    sys.stdout.flush()


def vlog(msg: str) -> None:
    if _VERBOSE:
        log(msg)


def warn(msg: str) -> None:
    sys.stderr.write("WARNING: " + msg + "\n")


# ========================================================================================
# 1. Direct Doom 3 2x Specular -> RMAO, Glass RMAO, Rune Fix, and Diffuse/Normal DSP
# ========================================================================================
def _spec_roughness_params(roughness_curve: str) -> Tuple[float, float, float, float]:
    """Return (gain, power, r_min, r_max) for a named specular->roughness curve."""
    if roughness_curve not in _ROUGHNESS_CURVE_PARAMS:
        raise ValueError("unknown roughness_curve %r (expected one of %s)" % (roughness_curve, SPEC_ROUGHNESS_CURVES))
    return _ROUGHNESS_CURVE_PARAMS[roughness_curve]


def spec_to_rmao(
    rgb_u8: "np.ndarray",
    is_metal: bool = False,
    roughness_curve: str = DEFAULT_ROUGHNESS_CURVE,
) -> "np.ndarray":
    """Convert legacy Doom 3 specular RGB to PBR RMAO (without KennyPBR fourth-root washout).

    Curves:
      linear_2x  : R = clamp( 1 - clamp(2.0 * lum, 0, 1),        0.08, 0.98 )
      sq_2x      : R = clamp( (1 - clamp(2.0 * lum, 0, 1)) ** 2, 0.08, 0.98 )
      linear_35x : R = clamp( 1 - clamp(3.5 * lum, 0, 1),        0.08, 0.98 )
      sq_25x     : R = clamp( (1 - clamp(2.5 * lum, 0, 1)) ** 2, 0.06, 0.98 )
      sq_3x      : R = clamp( (1 - clamp(3.0 * lum, 0, 1)) ** 2, 0.05, 0.98 )
      cal_pbr    : R = clamp( 0.92 - 0.64 * clamp(1.6 * lum, 0, 1) ** 0.85, 0.28, 0.96 )

    Metallic (G) always uses s_metal = clamp(2.0 * lum, 0, 1):
      G = round( s_metal * 0.85 * 255 ) if is_metal else 0
      B = 255, A = 255
    """
    gain, power, r_min, r_max = _spec_roughness_params(roughness_curve)
    spec = rgb_u8[..., :3].astype(np.float64) / 255.0
    spec_lum = 0.299 * spec[..., 0] + 0.587 * spec[..., 1] + 0.114 * spec[..., 2]
    s_rough = np.clip(gain * spec_lum, 0.0, 1.0)
    if roughness_curve == "cal_pbr":
        roughness = np.clip(0.92 - 0.64 * np.power(s_rough, power), r_min, r_max)
    else:
        base_r = 1.0 - s_rough
        if power != 1.0:
            base_r = np.power(base_r, power)
        roughness = np.clip(base_r, r_min, r_max)
    out = np.empty(spec.shape[:-1] + (4,), dtype=np.uint8)
    out[..., 0] = np.floor(roughness * 255.0 + 0.5).astype(np.uint8)
    if is_metal:
        s_metal = np.clip(2.0 * spec_lum, 0.0, 1.0)
        out[..., 1] = np.floor(np.clip(s_metal * SPEC_METALLIC_SCALE, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)
    else:
        out[..., 1] = 0
    out[..., 2] = 255
    out[..., 3] = 255
    return out


def spec_to_rmao_scalar(
    r: int,
    g: int,
    b: int,
    is_metal: bool = False,
    roughness_curve: str = DEFAULT_ROUGHNESS_CURVE,
) -> Tuple[int, int, int, int]:
    """Scalar reference implementation of spec_to_rmao for --self-test."""
    gain, power, r_min, r_max = _spec_roughness_params(roughness_curve)
    spec_lum = 0.299 * (r / 255.0) + 0.587 * (g / 255.0) + 0.114 * (b / 255.0)
    s_rough = min(max(gain * spec_lum, 0.0), 1.0)
    if roughness_curve == "cal_pbr":
        roughness = min(max(0.92 - 0.64 * (s_rough ** power), r_min), r_max)
    else:
        base_r = (1.0 - s_rough) ** power if power != 1.0 else (1.0 - s_rough)
        roughness = min(max(base_r, r_min), r_max)
    r_u8 = int(math.floor(roughness * 255.0 + 0.5))
    s_metal = min(max(2.0 * spec_lum, 0.0), 1.0)
    g_u8 = int(math.floor(min(max(s_metal * SPEC_METALLIC_SCALE, 0.0), 1.0) * 255.0 + 0.5)) if is_metal else 0
    return r_u8, g_u8, 255, 255


def _resize_float_2d(arr: "np.ndarray", target_h: int, target_w: int) -> "np.ndarray":
    if arr.shape[0] == target_h and arr.shape[1] == target_w:
        return arr
    im = Image.fromarray(np.clip(np.floor(arr * 255.0 + 0.5), 0.0, 255.0).astype(np.uint8), "L")
    im = im.resize((target_w, target_h), Image.Resampling.BILINEAR)
    return np.asarray(im, dtype=np.float64) / 255.0


def _resize_u8_2d(arr: "np.ndarray", target_h: int, target_w: int) -> "np.ndarray":
    if arr.shape[0] == target_h and arr.shape[1] == target_w:
        return arr
    im = Image.fromarray(arr, "L").resize((target_w, target_h), Image.Resampling.BILINEAR)
    return np.asarray(im, dtype=np.uint8)


def build_glass_rmao(
    base_spec_rgba: Optional["np.ndarray"] = None,
    makealpha_rgba: Optional["np.ndarray"] = None,
    filter_rgba: Optional["np.ndarray"] = None,
    filter_is_alpha_grime: Optional[bool] = None,
    default_base_spec: float = GLASS_DEFAULT_BASE_SPEC,
) -> "np.ndarray":
    """Merge glass base specularity with detail/grime alphas directly into RMAO.r.

    Grime subtraction rules:
      * outdoor_glass1fx (alpha: 253=dirty, 0=clean) -> grime = fx_alpha / 255.0
      * makealpha(glass1) (alpha: 255=clean, 2=dirty) -> grime = 1.0 - ma_alpha / 255.0
      * blend filter stain maps (no grime alpha)      -> grime = 1.0 - lum(filter_rgb)
    When multiple grime maps exist on the same material (e.g. outdoor_glass1 having both
    makealpha(glass1) and outdoor_glass1fx whose alphas are 0.9994 correlated), combine via
    element-wise maximum so grime is never double-counted.

      eff_spec  = clip( base_spec - grime, 0.0, 1.0 )
      roughness = clamp( 1.0 - eff_spec, 0.045, 0.98 )
      G = 0 (dielectric), B = 255 (AO = 1.0), A = 255.
    """
    present = [x for x in (base_spec_rgba, makealpha_rgba, filter_rgba) if x is not None]
    if not present:
        h, w = 8, 8
    else:
        h = max(x.shape[0] for x in present)
        w = max(x.shape[1] for x in present)

    if base_spec_rgba is not None:
        rgb = base_spec_rgba[..., :3].astype(np.float64) / 255.0
        lum = 0.299 * rgb[..., 0] + 0.587 * rgb[..., 1] + 0.114 * rgb[..., 2]
        base_spec = _resize_float_2d(np.clip(2.0 * lum, 0.0, 1.0), h, w)
    else:
        base_spec = np.full((h, w), float(default_base_spec), dtype=np.float64)

    grime = np.zeros((h, w), dtype=np.float64)
    if makealpha_rgba is not None:
        ma_a = makealpha_rgba[..., 3].astype(np.float64) / 255.0
        grime_ma = _resize_float_2d(1.0 - ma_a, h, w)
        grime = np.maximum(grime, grime_ma)

    if filter_rgba is not None:
        fa_u8 = filter_rgba[..., 3]
        if filter_is_alpha_grime is None:
            # Distinguish real grime-alpha maps (e.g. outdoor_glass1fx: A=0..253, 99.9% < 250)
            # from opaque/near-opaque RGB stain filter maps (e.g. bevglass01: 94.6% A=255).
            use_alpha = bool(int(fa_u8.min()) < 250 and float((fa_u8 < 250).mean()) > 0.15)
        else:
            use_alpha = bool(filter_is_alpha_grime)
        if use_alpha:
            grime_f = _resize_float_2d(fa_u8.astype(np.float64) / 255.0, h, w)
        else:
            frgb = filter_rgba[..., :3].astype(np.float64) / 255.0
            flum = 0.299 * frgb[..., 0] + 0.587 * frgb[..., 1] + 0.114 * frgb[..., 2]
            grime_f = _resize_float_2d(1.0 - flum, h, w)
        grime = np.maximum(grime, grime_f)

    eff_spec = np.clip(base_spec - grime, 0.0, 1.0)
    roughness = np.clip(1.0 - eff_spec, GLASS_ROUGH_MIN, GLASS_ROUGH_MAX)
    out = np.empty((h, w, 4), dtype=np.uint8)
    out[..., 0] = np.floor(roughness * 255.0 + 0.5).astype(np.uint8)
    out[..., 1] = 0
    out[..., 2] = 255
    out[..., 3] = 255
    return out


def fix_rune_decal_rgba(rgba_u8: "np.ndarray", black_floor: int = 6, border_px: int = 2) -> "np.ndarray":
    """Fix additive / spectrum translucent rune decals so quads have zero visible border:
      1. Smooth 2px outer border taper to (0, 0, 0): d=0 -> 0.0, d=1 -> 0.5, d>=2 -> 1.0
      2. Near-black floor clamp: pixels with max(R, G, B) <= black_floor (6/255) -> (0, 0, 0)
    """
    out = rgba_u8.copy()
    h, w = out.shape[:2]
    rgb = out[..., :3].astype(np.float64)
    if border_px > 0 and h > 0 and w > 0:
        yy = np.minimum(np.arange(h), (h - 1) - np.arange(h))[:, None]
        xx = np.minimum(np.arange(w), (w - 1) - np.arange(w))[None, :]
        dist = np.minimum(yy, xx).astype(np.float64)
        taper = np.minimum(1.0, dist / float(border_px))
        rgb = rgb * taper[..., None]
    rgb_u8 = np.clip(np.floor(rgb + 0.5), 0.0, 255.0).astype(np.uint8)
    if black_floor > 0:
        dark = rgb_u8.max(axis=-1) <= int(black_floor)
        rgb_u8[dark] = 0
    out[..., :3] = rgb_u8
    return out


def _gaussian_blur_wrap(arr: "np.ndarray", sigma: float = 1.0) -> "np.ndarray":
    """Periodic wrap-padded separable 2D Gaussian blur (float32, zero tile-boundary seams)."""
    a = np.asarray(arr, dtype=np.float32)
    if sigma <= 0.0:
        return a.copy()
    r = max(1, int(math.ceil(3.0 * sigma)))
    d = np.arange(-r, r + 1, dtype=np.float32)
    k = np.exp(-0.5 * (d / float(sigma)) ** 2)
    k /= k.sum()
    h, w = a.shape[:2]
    extra_pad = ((0, 0),) * (a.ndim - 2)
    pad_w = np.pad(a, ((0, 0), (r, r)) + extra_pad, mode="wrap")
    tmp = np.zeros_like(a, dtype=np.float32)
    for i, kv in enumerate(k):
        tmp += kv * pad_w[:, i:i + w]
    pad_h = np.pad(tmp, ((r, r), (0, 0)) + extra_pad, mode="wrap")
    out = np.zeros_like(a, dtype=np.float32)
    for i, kv in enumerate(k):
        out += kv * pad_h[i:i + h, :]
    return out


def unsharp_mask_diffuse(rgba_u8: "np.ndarray", amount: float = 0.15, sigma: float = 1.0) -> Tuple["np.ndarray", bool]:
    """Wrap-padded +15% RGB unsharp mask with alpha-safe normalized convolution.

    Returns (out_array, has_alpha):
      * If alpha is all 255: returns (HxWx3 uint8 RGB, False)
      * If alpha varies (< 255): uses normalized convolution weighted by alpha so transparent
        borders NEVER bleed black/gutter halos into foreground pixels, leaves A==0 RGB gutters
        intact, and preserves A bit-for-bit identically -> (HxWx4 uint8 RGBA, True).
    """
    rgb = rgba_u8[..., :3].astype(np.float32)
    alpha = rgba_u8[..., 3]
    has_alpha = bool(int(alpha.min()) < 255)
    if amount <= 0.0:
        if has_alpha:
            return rgba_u8.copy(), True
        return rgba_u8[..., :3].copy(), False

    if not has_alpha:
        blur = _gaussian_blur_wrap(rgb, sigma=sigma)
        sharp = rgb + float(amount) * (rgb - blur)
        out_rgb = np.clip(np.floor(sharp + 0.5), 0.0, 255.0).astype(np.uint8)
        return out_rgb, False

    w = alpha.astype(np.float32) / 255.0
    num = _gaussian_blur_wrap(rgb * w[..., None], sigma=sigma)
    den = _gaussian_blur_wrap(w, sigma=sigma)
    blur = np.where(den[..., None] > 1e-4, num / np.maximum(den[..., None], 1e-4), rgb)
    sharp = rgb + float(amount) * (rgb - blur)
    # Keep A == 0 gutter RGB untouched so bilinear filtering / mipmaps never gain black fringes
    fg = (alpha > 0)[..., None]
    final_rgb = np.where(fg, sharp, rgb)
    out = np.empty_like(rgba_u8)
    out[..., :3] = np.clip(np.floor(final_rgb + 0.5), 0.0, 255.0).astype(np.uint8)
    out[..., 3] = alpha  # bit-for-bit untouched
    return out, True


def normal_rxgb_to_xyz(rxgb_u8: "np.ndarray") -> "np.ndarray":
    """Unpack Doom 3 CFM_NORMAL_DXT5 RxGB (X=A, Y=G, ignoring R/B) to tangent-space RGB8.
    Preserves Doom 3 +Y down convention and reconstructs positive hemisphere +Z."""
    nx = (rxgb_u8[..., 3].astype(np.float64) / 255.0) * 2.0 - 1.0
    ny = (rxgb_u8[..., 1].astype(np.float64) / 255.0) * 2.0 - 1.0
    r2 = np.minimum(nx * nx + ny * ny, 1.0 - 0.01 * 0.01)
    nz = np.sqrt(1.0 - r2)
    out = np.empty(rxgb_u8.shape[:-1] + (4,), dtype=np.uint8)
    out[..., 0] = rxgb_u8[..., 3]
    out[..., 1] = rxgb_u8[..., 1]
    out[..., 2] = np.clip(np.floor((nz * 0.5 + 0.5) * 255.0 + 0.5), 0.0, 255.0).astype(np.uint8)
    out[..., 3] = 255
    return out


def enhance_normal_map(
    xyz_u8: "np.ndarray",
    usm_amount: float = 0.15,
    depth_scale: float = 1.15,
    sigma: float = 1.0,
    min_nz: float = NORMAL_MIN_NZ,
) -> "np.ndarray":
    """Apply wrap-padded +15% unsharp mask + 1.15x XY slope boost to a tangent-space normal map.

    * Preserves Doom 3 DirectX tangent convention (+X right, +Y down, +Z out) — NEVER flips Y.
    * Scales (nx', ny') relative to reconstructed nz and renormalizes so steep bevels never
      clip to nz = 0; enforces strict unit length with nz >= min_nz (0.05).
    * Flat normal (128, 128, 255) maps back to (128, 128, 255) with zero drift.
    * Returns HxWx3 uint8 RGB.
    """
    nx = (xyz_u8[..., 0].astype(np.float32) / 255.0) * 2.0 - 1.0
    ny = (xyz_u8[..., 1].astype(np.float32) / 255.0) * 2.0 - 1.0
    min_nz_f = float(max(min_nz, 1e-4))
    max_r2 = 1.0 - min_nz_f * min_nz_f
    r2 = np.minimum(nx * nx + ny * ny, max_r2)
    nz = np.sqrt(np.maximum(1.0 - r2, min_nz_f * min_nz_f))

    xy = np.stack([nx, ny], axis=-1)
    if usm_amount > 0.0:
        bxy = _gaussian_blur_wrap(xy, sigma=sigma)
        xy = xy + float(usm_amount) * (xy - bxy)
    xy = float(depth_scale) * xy

    nxp, nyp = xy[..., 0], xy[..., 1]
    inv_len = 1.0 / np.sqrt(nxp * nxp + nyp * nyp + nz * nz + 1e-12)
    nx2 = nxp * inv_len
    ny2 = nyp * inv_len
    nz2 = nz * inv_len

    # Enforce strict nz >= min_nz while keeping unit length
    steep = nz2 < min_nz_f
    if np.any(steep):
        target_xy = math.sqrt(max(1.0 - min_nz_f * min_nz_f, 0.0))
        cur_xy = np.sqrt(np.maximum(nx2 * nx2 + ny2 * ny2, 1e-12))
        scale = np.where(steep, target_xy / cur_xy, 1.0)
        nx2 = nx2 * scale
        ny2 = ny2 * scale
        nz2 = np.where(steep, min_nz_f, nz2)

    out = np.empty(xyz_u8.shape[:-1] + (3,), dtype=np.uint8)
    out[..., 0] = np.clip(np.floor((nx2 * 0.5 + 0.5) * 255.0 + 0.5), 0.0, 255.0).astype(np.uint8)
    out[..., 1] = np.clip(np.floor((ny2 * 0.5 + 0.5) * 255.0 + 0.5), 0.0, 255.0).astype(np.uint8)
    out[..., 2] = np.clip(np.floor((nz2 * 0.5 + 0.5) * 255.0 + 0.5), 0.0, 255.0).astype(np.uint8)
    return out


# ========================================================================================
# 2. block / pixel decoders
# ========================================================================================
def _expand565(c: "np.ndarray") -> "np.ndarray":
    c = c.astype(np.int32)
    r = (c >> 11) & 31
    g = (c >> 5) & 63
    b = c & 31
    return np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], axis=-1)


def _decode_color_blocks(blk: "np.ndarray", force_four: bool) -> "np.ndarray":
    """blk (N, 8) uint8 -> (N, 16, 4) int32 RGBA, matching idDxtDecoder::DecodeColorValues"""
    n = blk.shape[0]
    c0 = blk[:, 0].astype(np.int32) | (blk[:, 1].astype(np.int32) << 8)
    c1 = blk[:, 2].astype(np.int32) | (blk[:, 3].astype(np.int32) << 8)
    col0 = _expand565(c0)
    col1 = _expand565(c1)
    four = np.full(n, True) if force_four else (c0 > c1)
    f = four[:, None]
    p2 = np.where(f, (2 * col0 + col1) // 3, (col0 + col1) // 2)
    p3 = np.where(f, (col0 + 2 * col1) // 3, 0)
    a = np.full(n, 255, dtype=np.int32)
    a3 = np.where(four, 255, 0).astype(np.int32)
    pal = np.empty((n, 4, 4), dtype=np.int32)
    pal[:, 0, :3], pal[:, 0, 3] = col0, a
    pal[:, 1, :3], pal[:, 1, 3] = col1, a
    pal[:, 2, :3], pal[:, 2, 3] = p2, a
    pal[:, 3, :3], pal[:, 3, 3] = p3, a3
    bits = (blk[:, 4].astype(np.uint32) | (blk[:, 5].astype(np.uint32) << 8)
            | (blk[:, 6].astype(np.uint32) << 16) | (blk[:, 7].astype(np.uint32) << 24))
    shifts = (2 * np.arange(16, dtype=np.uint32))[None, :]
    idx = ((bits[:, None] >> shifts) & 3).astype(np.intp)
    return pal[np.arange(n)[:, None], idx]


def _decode_alpha_blocks(blk: "np.ndarray") -> "np.ndarray":
    """blk (N, 8) uint8 -> (N, 16) int32, matching idDxtDecoder::DecodeAlphaValues"""
    n = blk.shape[0]
    a0 = blk[:, 0].astype(np.int32)
    a1 = blk[:, 1].astype(np.int32)
    eight = (a0 > a1)[:, None]
    k = np.arange(1, 7, dtype=np.int32)[None, :]
    interp8 = ((7 - k) * a0[:, None] + k * a1[:, None]) // 7  # alphas[2..7]
    k5 = np.arange(1, 5, dtype=np.int32)[None, :]
    interp6 = ((5 - k5) * a0[:, None] + k5 * a1[:, None]) // 5  # alphas[2..5]
    interp6 = np.concatenate([interp6, np.zeros((n, 1), np.int32), np.full((n, 1), 255, np.int32)], axis=1)
    pal = np.concatenate([a0[:, None], a1[:, None], np.where(eight, interp8, interp6)], axis=1)
    bits = np.zeros(n, dtype=np.uint64)
    for i in range(6):
        bits |= blk[:, 2 + i].astype(np.uint64) << np.uint64(8 * i)
    shifts = (3 * np.arange(16, dtype=np.uint64))[None, :]
    idx = ((bits[:, None] >> shifts) & np.uint64(7)).astype(np.intp)
    return pal[np.arange(n)[:, None], idx]


def _assemble_blocks(px: "np.ndarray", width: int, height: int) -> "np.ndarray":
    bw, bh = (width + 3) // 4, (height + 3) // 4
    c = px.shape[-1]
    img = px.reshape(bh, bw, 4, 4, c).transpose(0, 2, 1, 3, 4).reshape(bh * 4, bw * 4, c)
    return np.ascontiguousarray(img[:height, :width]).astype(np.uint8)


def decode_dxt1(data: bytes, width: int, height: int) -> "np.ndarray":
    bw, bh = (width + 3) // 4, (height + 3) // 4
    need = bw * bh * 8
    if len(data) < need:
        raise ValueError("DXT1 data too short: %d < %d" % (len(data), need))
    blk = np.frombuffer(data, dtype=np.uint8, count=need).reshape(-1, 8)
    return _assemble_blocks(_decode_color_blocks(blk, force_four=False), width, height)


def decode_dxt3(data: bytes, width: int, height: int) -> "np.ndarray":
    bw, bh = (width + 3) // 4, (height + 3) // 4
    need = bw * bh * 16
    if len(data) < need:
        raise ValueError("DXT3 data too short")
    blk = np.frombuffer(data, dtype=np.uint8, count=need).reshape(-1, 16)
    px = _decode_color_blocks(np.ascontiguousarray(blk[:, 8:]), force_four=True)
    nib = blk[:, :8].astype(np.int32)
    alpha = np.empty((blk.shape[0], 16), np.int32)
    alpha[:, 0::2] = (nib & 15) * 17
    alpha[:, 1::2] = (nib >> 4) * 17
    px[:, :, 3] = alpha
    return _assemble_blocks(px, width, height)


def decode_dxt5(data: bytes, width: int, height: int) -> "np.ndarray":
    bw, bh = (width + 3) // 4, (height + 3) // 4
    need = bw * bh * 16
    if len(data) < need:
        raise ValueError("DXT5 data too short: %d < %d" % (len(data), need))
    blk = np.frombuffer(data, dtype=np.uint8, count=need).reshape(-1, 16)
    px = _decode_color_blocks(np.ascontiguousarray(blk[:, 8:]), force_four=True)
    px[:, :, 3] = _decode_alpha_blocks(np.ascontiguousarray(blk[:, :8]))
    return _assemble_blocks(px, width, height)


def ycocg_to_rgb(rgba_u8: "np.ndarray") -> "np.ndarray":
    """exact ConvertYCoCgToRGB ( global_inc.hlsl ): texel = ( Co, Cg, scale, Y )"""
    v = rgba_u8.astype(np.float64) / 255.0
    co, cg, z, y = v[..., 0], v[..., 1], v[..., 2], v[..., 3]
    z = 1.0 / (z * 31.875 + 1.0)
    co = co * z
    cg = cg * z
    r = co - cg + y                                   # ( 1.0, -1.0,  0.0,        1.0 )
    g = cg - 0.50196078 * z + y                       # ( 0.0,  1.0, -0.50196078, 1.0 )
    b = -co - cg + 1.00392156 * z + y                 # (-1.0, -1.0,  1.00392156, 1.0 )
    out = np.empty(rgba_u8.shape[:-1] + (4,), np.uint8)
    for i, ch in enumerate((r, g, b)):
        out[..., i] = np.floor(np.clip(ch, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)
    out[..., 3] = 255
    return out


def decode_rgb565_be(data: bytes, width: int, height: int) -> "np.ndarray":
    """BinaryImage.cpp stores FMT_RGB565 high byte first; expansion as the SRS loader does"""
    need = width * height * 2
    raw = np.frombuffer(data, dtype=">u2", count=need // 2).astype(np.int32).reshape(height, width)
    out = np.empty((height, width, 4), np.uint8)
    out[..., 0] = (((raw >> 11) & 31) * 527 + 23) >> 6
    out[..., 1] = (((raw >> 5) & 63) * 259 + 33) >> 6
    out[..., 2] = ((raw & 31) * 527 + 23) >> 6
    out[..., 3] = 255
    return out


def decode_raw_format(fmt: int, data: bytes, width: int, height: int) -> "np.ndarray":
    n = width * height
    if fmt in (FMT_RGBA8, FMT_XRGB8):
        a = np.frombuffer(data, np.uint8, count=n * 4).reshape(height, width, 4).copy()
        if fmt == FMT_XRGB8:
            a[..., 3] = 255
        return a
    if fmt in (FMT_LUM8, FMT_INT8):
        v = np.frombuffer(data, np.uint8, count=n).reshape(height, width)
        a = np.repeat(v[..., None], 4, axis=2).copy()
        if fmt == FMT_LUM8:
            a[..., 3] = 255
        return a
    if fmt == FMT_ALPHA:  # "straight alpha gives 0 for color, but we want 1"
        v = np.frombuffer(data, np.uint8, count=n).reshape(height, width)
        a = np.full((height, width, 4), 255, np.uint8)
        a[..., 3] = v
        return a
    if fmt == FMT_L8A8:
        v = np.frombuffer(data, np.uint8, count=n * 2).reshape(height, width, 2)
        a = np.empty((height, width, 4), np.uint8)
        a[..., 0] = a[..., 1] = a[..., 2] = v[..., 0]
        a[..., 3] = v[..., 1]
        return a
    if fmt == FMT_RGB565:
        return decode_rgb565_be(data, width, height)
    if fmt == FMT_DXT1:
        return decode_dxt1(data, width, height)
    if fmt == FMT_DXT5:
        return decode_dxt5(data, width, height)
    raise ValueError("unsupported texture format %s" % FMT_NAMES.get(fmt, fmt))


# ----------------------------------------------------------------------------------------
# .bimage
# ----------------------------------------------------------------------------------------
BIMAGE_HEADER = struct.Struct(">QIIIIIII")  # 36 bytes
BIMAGE_LEVEL = struct.Struct(">IIIII")     # 20 bytes


@dataclass
class BImageInfo:
    magic: int
    texture_type: int
    fmt: int
    color_fmt: int
    width: int
    height: int
    num_levels: int

    @property
    def version(self) -> int:
        return self.magic >> 24


def parse_bimage_header(data: bytes) -> BImageInfo:
    if len(data) < BIMAGE_HEADER.size:
        raise ValueError("bimage too short")
    _t, magic, ttype, fmt, cfm, w, h, nl = BIMAGE_HEADER.unpack_from(data, 0)
    if magic not in (BIMAGE_MAGIC_BFG, BIMAGE_MAGIC, BIMAGE_MAGIC_BC7):
        raise ValueError("bad bimage magic 0x%08x" % magic)
    return BImageInfo(magic, ttype, fmt, cfm, w, h, nl)


def decode_bimage(data: bytes, unpack_normal: bool = True) -> Tuple["np.ndarray", BImageInfo]:
    """Decode mip0 / slice 0 of a .bimage.

    Handles:
      * CFM_YCOCG_DXT5 -> RGB8 (A=255)
      * CFM_NORMAL_DXT5 / CFM_NORMAL_DXT5_NV -> plain 4-color DXT5 (no UnRotateNormals),
        unpacked RxGB (X=A, Y=G) -> tangent XYZ (A=255) when unpack_normal=True
      * CFM_GREEN_ALPHA -> DXT1 Green channel unpacked into RGBA alpha (R=G=B=255, A=G)
      * CFM_DEFAULT -> RGBA8
    """
    info = parse_bimage_header(data)
    if info.fmt not in SUPPORTED_BIMAGE_FORMATS:
        raise ValueError("unsupported bimage format %s" % FMT_NAMES.get(info.fmt, info.fmt))
    count = info.num_levels * (6 if info.texture_type == DTT_CUBIC else 1)
    p = BIMAGE_HEADER.size
    for _ in range(max(count, 1)):
        if p + BIMAGE_LEVEL.size > len(data):
            break
        level, dest_z, w, h, size = BIMAGE_LEVEL.unpack_from(data, p)
        p += BIMAGE_LEVEL.size
        if level == 0 and dest_z == 0:
            px = decode_raw_format(info.fmt, data[p:p + size], w, h)
            if info.fmt == FMT_DXT5 and info.color_fmt == CFM_YCOCG_DXT5:
                px = ycocg_to_rgb(px)
            elif info.color_fmt in (CFM_NORMAL_DXT5, CFM_NORMAL_DXT5_NV) and unpack_normal:
                px = normal_rxgb_to_xyz(px)
            elif info.color_fmt == CFM_GREEN_ALPHA:
                out = np.full(px.shape, 255, dtype=np.uint8)
                out[..., 3] = px[..., 1]  # TD_COVERAGE stores alpha in Green channel
                px = out
            return px, info
        p += size
    raise ValueError("bimage has no level 0 / slice 0 image")


def build_bimage(fmt: int, width: int, height: int, levels: List[Tuple[int, int, int, bytes]],
                 color_fmt: int = CFM_DEFAULT, version: int = 11, ttype: int = 1) -> bytes:
    """synthesizes a .bimage (self-test). levels = [ (level, w, h, data) ]"""
    magic = BIMAGE_MAGIC_BC7 if version == 12 else (BIMAGE_MAGIC if version == 11 else BIMAGE_MAGIC_BFG)
    out = bytearray(BIMAGE_HEADER.pack(0x1234, magic, ttype, fmt, color_fmt, width, height, len(levels)))
    for lvl, w, h, d in levels:
        out += BIMAGE_LEVEL.pack(lvl, 0, w, h, len(d)) + d
    return bytes(out)


# ----------------------------------------------------------------------------------------
# .dds ( custom header parser; PIL fallback )
# ----------------------------------------------------------------------------------------
def decode_dds(data: bytes) -> "np.ndarray":
    if len(data) < 128 or data[:4] != b"DDS ":
        raise ValueError("not a DDS file")
    h, w = struct.unpack_from("<II", data, 12)
    pf_flags, fourcc, bitcount, rmask, gmask, bmask, amask = struct.unpack_from("<I4sIIIII", data, 80)
    off = 128
    if pf_flags & 0x4:  # DDPF_FOURCC
        if fourcc == b"DX10":
            dxgi = struct.unpack_from("<I", data, 128)[0]
            off = 148
            fourcc = {71: b"DXT1", 72: b"DXT1", 74: b"DXT3", 75: b"DXT3", 77: b"DXT5", 78: b"DXT5"}.get(dxgi)
            if fourcc is None:
                if dxgi in (28, 29):
                    return np.frombuffer(data, np.uint8, count=w * h * 4, offset=off).reshape(h, w, 4).copy()
                if dxgi in (87, 91):
                    a = np.frombuffer(data, np.uint8, count=w * h * 4, offset=off).reshape(h, w, 4)
                    return a[..., [2, 1, 0, 3]].copy()
                raise ValueError("unsupported DX10 DXGI format %d" % dxgi)
        body = data[off:]
        if fourcc == b"DXT1":
            return decode_dxt1(body, w, h)
        if fourcc in (b"DXT2", b"DXT3"):
            return decode_dxt3(body, w, h)
        if fourcc in (b"DXT4", b"DXT5"):
            return decode_dxt5(body, w, h)
        raise ValueError("unsupported DDS fourCC %r" % fourcc)
    if bitcount not in (8, 16, 24, 32):
        raise ValueError("unsupported DDS bit count %d" % bitcount)
    bpp = bitcount // 8
    raw = np.frombuffer(data, np.uint8, count=w * h * bpp, offset=off).reshape(h, w, bpp)
    pix = np.zeros((h, w), np.uint32)
    for i in range(bpp):
        pix |= raw[..., i].astype(np.uint32) << np.uint32(8 * i)
    out = np.full((h, w, 4), 255, np.uint8)

    def chan(mask: int):
        if mask == 0:
            return None
        shift = (mask & -mask).bit_length() - 1
        width = bin(mask).count("1")
        v = (pix & np.uint32(mask)) >> np.uint32(shift)
        return ((v.astype(np.uint64) * 255 + ((1 << width) - 1) // 2) // ((1 << width) - 1)).astype(np.uint8)

    luminance = bool(pf_flags & 0x20000)  # DDPF_LUMINANCE
    r = chan(rmask)
    if luminance and r is not None:
        out[..., 0] = out[..., 1] = out[..., 2] = r
    else:
        for i, m in enumerate((rmask, gmask, bmask)):
            c = chan(m)
            if c is not None:
                out[..., i] = c
    if pf_flags & 0x1:  # DDPF_ALPHAPIXELS
        a = chan(amask)
        if a is not None:
            out[..., 3] = a
    return out


def decode_image_bytes(data: bytes, ext: str) -> Tuple["np.ndarray", str]:
    """-> ( HxWx4 uint8 RGBA, description )"""
    ext = ext.lower()
    if ext == ".bimage":
        px, info = decode_bimage(data, unpack_normal=True)
        cfm_tag = {
            CFM_YCOCG_DXT5: " YCoCg",
            CFM_NORMAL_DXT5: " NormalDXT5",
            CFM_NORMAL_DXT5_NV: " NormalDXT5_NV",
            CFM_GREEN_ALPHA: " GreenAlpha",
        }.get(info.color_fmt, "")
        return px, "bimage v%d %s%s %dx%d" % (
            info.version, FMT_NAMES.get(info.fmt, str(info.fmt)), cfm_tag, px.shape[1], px.shape[0],
        )
    if ext == ".dds" or data[:4] == b"DDS ":
        try:
            px = decode_dds(data)
            return px, "dds %dx%d" % (px.shape[1], px.shape[0])
        except Exception:
            pass  # fall through to PIL
    with Image.open(io.BytesIO(data)) as im:
        im.load()
        desc = "%s %s %dx%d" % (ext.lstrip(".") or "img", im.mode, im.width, im.height)
        if im.mode in ("I;16", "I;16B", "I;16L", "I"):
            arr = np.asarray(im, dtype=np.float64)
            mx = 65535.0 if arr.max() > 255 else 255.0
            g = np.floor(arr / mx * 255.0 + 0.5).astype(np.uint8)
            return np.dstack([g, g, g, np.full_like(g, 255)]), desc
        return np.asarray(im.convert("RGBA"), dtype=np.uint8).copy(), desc


# ========================================================================================
# 3. containers + multi-root VFS
# ========================================================================================
def read_resources_index(path: str) -> List[Tuple[str, int, int]]:
    """idResourceContainer::Init: >III ( magic, tableOffset, tableLength ); at tableOffset >I count;
    entries = <i strLen ( idFile::ReadString uses ReadInt = LITTLE endian ) + name + >II ( offset, length )"""
    with open(path, "rb") as fh:
        head = fh.read(12)
        if len(head) < 12:
            raise ValueError("%s: truncated" % path)
        magic, table_offset, table_length = struct.unpack(">III", head)
        if magic != RESOURCE_FILE_MAGIC:
            raise ValueError("%s: bad resource magic 0x%08x" % (path, magic))
        fh.seek(table_offset)
        buf = fh.read(table_length)
    return parse_resources_table(buf)


def parse_resources_table(buf: bytes) -> List[Tuple[str, int, int]]:
    (count,) = struct.unpack_from(">I", buf, 0)
    p = 4
    out = []
    for _ in range(count):
        (slen,) = struct.unpack_from("<i", buf, p)
        p += 4
        name = buf[p:p + max(slen, 0)].decode("latin-1").replace("\\", "/").lower()
        p += max(slen, 0)
        off, length = struct.unpack_from(">II", buf, p)
        p += 8
        out.append((name, off, length))
    return out


def build_resources(entries: List[Tuple[str, bytes]]) -> bytes:
    """synthesizes a .resources container ( self-test )"""
    body = bytearray()
    table = bytearray(struct.pack(">I", len(entries)))
    offs = []
    for name, data in entries:
        offs.append((name, 12 + len(body), len(data)))
        body += data
    for name, off, ln in offs:
        nb = name.encode("latin-1")
        table += struct.pack("<i", len(nb)) + nb + struct.pack(">II", off, ln)
    return struct.pack(">III", RESOURCE_FILE_MAGIC, 12 + len(body), len(table)) + bytes(body) + bytes(table)


# ----------------------------------------------------------------------------------------
# SMF1 outer pack container + pure-Python raw LZ4 block decoder (zero pip dependencies)
# ----------------------------------------------------------------------------------------
SMF_MAGIC = b"SMF1"
SMF_HEADER_STRUCT = struct.Struct("<4sHHIIQQQQIIII")
SMF_ENTRY_STRUCT = struct.Struct("<QQQqIIIHBB")
assert SMF_HEADER_STRUCT.size == 64 and SMF_ENTRY_STRUCT.size == 48
SMF_COMP_NONE = 0
SMF_COMP_LZ4_CHUNKED = 1
SMF_LZ4_CHUNK_BYTES = 65536


def lz4_decompress_block(src: bytes, expected_size: int) -> bytes:
    """Pure-Python raw LZ4 block decoder (zero pip dependencies)."""
    if expected_size == 0:
        return b""
    out = bytearray()
    pos = 0
    end = len(src)
    while pos < end:
        token = src[pos]
        pos += 1
        lit_len = token >> 4
        if lit_len == 15:
            while True:
                if pos >= end:
                    raise ValueError("truncated LZ4 literal length")
                b = src[pos]
                pos += 1
                lit_len += b
                if b != 255:
                    break
        if pos + lit_len > end or len(out) + lit_len > expected_size:
            raise ValueError("LZ4 literal out of bounds")
        if lit_len:
            out.extend(src[pos:pos + lit_len])
            pos += lit_len
        if pos >= end:
            break
        if pos + 2 > end:
            raise ValueError("truncated LZ4 match offset")
        offset = src[pos] | (src[pos + 1] << 8)
        pos += 2
        if offset == 0 or offset > len(out):
            raise ValueError("invalid LZ4 match offset %d" % offset)
        match_len = (token & 0x0F) + 4
        if (token & 0x0F) == 15:
            while True:
                if pos >= end:
                    raise ValueError("truncated LZ4 match length")
                b = src[pos]
                pos += 1
                match_len += b
                if b != 255:
                    break
        if len(out) + match_len > expected_size:
            raise ValueError("LZ4 match output overflow")
        start = len(out) - offset
        if offset >= match_len:
            out.extend(out[start:start + match_len])
        else:
            for _ in range(match_len):
                out.append(out[start])
                start += 1
    if len(out) != expected_size:
        raise ValueError("LZ4 decoded size mismatch: got %d expected %d" % (len(out), expected_size))
    return bytes(out)


class SmfContainer:
    """Read-only SMF1 outer pack parser supporting SMF_COMP_NONE and SMF_COMP_LZ4_CHUNKED."""

    def __init__(self, path: str):
        self.path = path
        self.entries: List[Tuple[str, int, int, int, int]] = []
        with open(path, "rb") as fh:
            fh.seek(0, os.SEEK_END)
            file_size = fh.tell()
            if file_size < SMF_HEADER_STRUCT.size:
                raise ValueError("%s: truncated SMF header" % path)
            fh.seek(0)
            hdr_bytes = fh.read(SMF_HEADER_STRUCT.size)
            (magic, version, pack_flags, entry_count, hash_slot_count,
             total_bytes, index_offset, index_bytes, data_start,
             string_pool_bytes, _content_crc, index_crc, header_crc) = SMF_HEADER_STRUCT.unpack(hdr_bytes)
            if magic != SMF_MAGIC:
                raise ValueError("%s: invalid SMF magic %r" % (path, magic))
            if version != 1:
                raise ValueError("%s: unsupported SMF version %d" % (path, version))
            if (zlib.crc32(hdr_bytes[:60]) & 0xFFFFFFFF) != header_crc:
                raise ValueError("%s: SMF headerCRC32 mismatch" % path)
            if (pack_flags & 1) == 0 or index_offset != 64 or total_bytes != file_size or data_start > total_bytes:
                raise ValueError("%s: invalid SMF header layout" % path)
            if entry_count == 0:
                return
            fh.seek(index_offset)
            slab = fh.read(index_bytes)
            if len(slab) != index_bytes:
                raise ValueError("%s: truncated SMF index slab" % path)
            if (zlib.crc32(slab) & 0xFFFFFFFF) != index_crc:
                raise ValueError("%s: SMF indexCRC32 mismatch" % path)
        entries_bytes = entry_count * SMF_ENTRY_STRUCT.size
        hash_rel_off = (entries_bytes + 63) & ~63
        hash_bytes = hash_slot_count * 8
        str_rel_off = (hash_rel_off + hash_bytes + 63) & ~63
        if str_rel_off + string_pool_bytes != index_bytes:
            raise ValueError("%s: SMF index layout mismatch" % path)
        for i in range(entry_count):
            (data_off, uncomp_sz, stored_sz, _ts, name_off,
             _uncomp_crc, _stored_crc, name_len, comp, _flags) = SMF_ENTRY_STRUCT.unpack_from(slab, i * 48)
            if comp not in (SMF_COMP_NONE, SMF_COMP_LZ4_CHUNKED):
                continue
            name_start = str_rel_off + name_off
            name = slab[name_start:name_start + name_len].decode("latin-1")
            self.entries.append((name, data_off, uncomp_sz, stored_sz, comp))

    @staticmethod
    def read_entry(path: str, data_off: int, uncomp_sz: int, stored_sz: int, comp: int) -> bytes:
        if uncomp_sz == 0:
            return b""
        with open(path, "rb") as fh:
            fh.seek(data_off)
            raw = fh.read(stored_sz)
        if len(raw) != stored_sz:
            raise IOError("short read from %s at %d" % (path, data_off))
        if comp == SMF_COMP_NONE:
            return raw
        if comp != SMF_COMP_LZ4_CHUNKED:
            raise ValueError("unsupported SMF compression %d in %s" % (comp, path))
        if stored_sz < 17:
            raise ValueError("truncated SMF LZ4 payload in %s" % path)
        chunk_size, num_chunks = struct.unpack_from("<II", raw, 0)
        expected_chunks = (uncomp_sz + SMF_LZ4_CHUNK_BYTES - 1) // SMF_LZ4_CHUNK_BYTES
        if chunk_size != SMF_LZ4_CHUNK_BYTES or num_chunks != expected_chunks:
            raise ValueError("invalid SMF LZ4 chunk header in %s" % path)
        table_bytes = 8 + (num_chunks + 1) * 4
        if table_bytes > stored_sz:
            raise ValueError("SMF LZ4 offset table exceeds stored size in %s" % path)
        offsets = struct.unpack_from("<%dI" % (num_chunks + 1), raw, 8)
        if offsets[0] != table_bytes or offsets[num_chunks] != stored_sz:
            raise ValueError("invalid SMF LZ4 chunk offset endpoints in %s" % path)
        parts: List[bytes] = []
        for k in range(num_chunks):
            raw_chunk_len = SMF_LZ4_CHUNK_BYTES if (k + 1 < num_chunks) else (uncomp_sz - k * SMF_LZ4_CHUNK_BYTES)
            c0, c1 = offsets[k], offsets[k + 1]
            chunk_len = c1 - c0
            if chunk_len <= 0 or chunk_len > raw_chunk_len or c1 > stored_sz:
                raise ValueError("invalid SMF LZ4 chunk bounds in %s" % path)
            if chunk_len == raw_chunk_len:
                parts.append(raw[c0:c1])
            else:
                parts.append(lz4_decompress_block(raw[c0:c1], raw_chunk_len))
        return b"".join(parts)

    @staticmethod
    def read_entry_head(path: str, data_off: int, uncomp_sz: int, stored_sz: int, comp: int, n: int) -> bytes:
        if n <= 0 or uncomp_sz == 0:
            return b""
        if comp == SMF_COMP_NONE:
            with open(path, "rb") as fh:
                fh.seek(data_off)
                return fh.read(min(n, uncomp_sz))
        if comp == SMF_COMP_LZ4_CHUNKED and n <= SMF_LZ4_CHUNK_BYTES:
            with open(path, "rb") as fh:
                fh.seek(data_off)
                hdr4 = fh.read(16)
                if len(hdr4) != 16:
                    raise ValueError("truncated SMF LZ4 chunk-0 header in %s" % path)
                chunk_size, num_chunks, off0, off1 = struct.unpack("<4I", hdr4)
                expected_chunks = (uncomp_sz + SMF_LZ4_CHUNK_BYTES - 1) // SMF_LZ4_CHUNK_BYTES
                expected_off0 = 8 + (num_chunks + 1) * 4
                raw_chunk0_len = min(uncomp_sz, SMF_LZ4_CHUNK_BYTES)
                chunk0_len = off1 - off0
                if (chunk_size != SMF_LZ4_CHUNK_BYTES or num_chunks != expected_chunks or
                        off0 != expected_off0 or off1 <= off0 or off1 > stored_sz or
                        chunk0_len <= 0 or chunk0_len > raw_chunk0_len):
                    raise ValueError("invalid SMF LZ4 chunk-0 header in %s" % path)
                fh.seek(data_off + off0)
                if chunk0_len == raw_chunk0_len:
                    return fh.read(min(n, raw_chunk0_len))
                chunk0 = fh.read(chunk0_len)
            return lz4_decompress_block(chunk0, raw_chunk0_len)[:n]
        return SmfContainer.read_entry(path, data_off, uncomp_sz, stored_sz, comp)[:n]


# a source descriptor is a plain tuple ( picklable for worker processes ):
#   ( "loose", abs_path )   ( "pk4", zip_path, member )
#   ( "smf", smf_path, offset, uncomp_size, stored_size, comp, name )
#   ( "res", res_path, offset, length, name )
_ZIP_CACHE: Dict[str, zipfile.ZipFile] = {}


def clear_zip_cache() -> None:
    """Close and clear cached ZipFile handles (must be called before fork multiprocessing)."""
    for zf in _ZIP_CACHE.values():
        try:
            zf.close()
        except Exception:
            pass
    _ZIP_CACHE.clear()


def read_source(desc: tuple) -> bytes:
    kind = desc[0]
    if kind == "loose":
        with open(desc[1], "rb") as fh:
            return fh.read()
    if kind == "pk4":
        zf = _ZIP_CACHE.get(desc[1])
        if zf is None:
            zf = _ZIP_CACHE[desc[1]] = zipfile.ZipFile(desc[1])
        return zf.read(desc[2])
    if kind == "smf":
        return SmfContainer.read_entry(desc[1], desc[2], desc[3], desc[4], desc[5])
    if kind == "res":
        with open(desc[1], "rb") as fh:
            fh.seek(desc[2])
            data = fh.read(desc[3])
        if len(data) != desc[3]:
            raise IOError("short read from %s:%s" % (desc[1], desc[4]))
        return data
    raise ValueError("bad descriptor %r" % (desc,))


def read_source_head(desc: tuple, n: int) -> bytes:
    if desc[0] == "res":
        with open(desc[1], "rb") as fh:
            fh.seek(desc[2])
            return fh.read(min(n, desc[3]))
    if desc[0] == "smf":
        return SmfContainer.read_entry_head(desc[1], desc[2], desc[3], desc[4], desc[5], n)
    if desc[0] == "loose":
        with open(desc[1], "rb") as fh:
            return fh.read(n)
    return read_source(desc)[:n]


def describe_source(desc: tuple) -> str:
    if desc[0] == "loose":
        return desc[1]
    if desc[0] == "pk4":
        return "%s:%s" % (desc[1], desc[2])
    if desc[0] == "smf":
        return "%s:%s" % (desc[1], desc[6])
    return "%s:%s" % (desc[1], desc[4])


def desc_ext(desc: tuple) -> str:
    if desc[0] == "loose":
        name = desc[1]
    elif desc[0] == "pk4":
        name = desc[2]
    elif desc[0] == "smf":
        name = desc[6]
    else:
        name = desc[4]
    return os.path.splitext(name)[1].lower()


BIMAGE_NAME_RE = re.compile(r"^generated/images/(?P<stem>.+?)#__(?P<usage>\d\d)(?P<cube>\d\d)(?P<suffix>[^/]*)\.bimage$")

TIER_LOOSE, TIER_PK4, TIER_BIMAGE = 0, 1, 2
TIER_NAMES = {TIER_LOOSE: "loose", TIER_PK4: "pk4", TIER_BIMAGE: "bimage"}


def strip_image_ext(path: str) -> Tuple[str, str]:
    root, ext = os.path.splitext(path)
    if ext.lower() in STRIPPABLE_EXTS:
        return root, ext.lower()
    return path, ""


def norm_key(path: str) -> str:
    p = path.replace("\\", "/").lower()
    while p.startswith("./"):
        p = p[2:]
    return p.lstrip("/")


def read_png_tool_tag(path: str) -> Optional[str]:
    """Read `convert_legacy_spec_to_rmao` PNG tEXt chunk before IDAT without full image decode."""
    try:
        with open(path, "rb") as fh:
            head = fh.read(2048)
    except OSError:
        return None
    if len(head) < 24 or head[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    key_prefix = PNG_META_KEY.encode("latin-1") + b"\x00"
    p = 8
    n = len(head)
    while p + 12 <= n:
        ln = struct.unpack_from(">I", head, p)[0]
        ctype = head[p + 4:p + 8]
        data_s = p + 8
        data_e = data_s + ln
        if ctype == b"IDAT" or ctype == b"IEND":
            break
        if ctype == b"tEXt" and data_e <= n:
            chunk = head[data_s:data_e]
            if chunk.startswith(key_prefix):
                return chunk[len(key_prefix):].decode("latin-1", errors="replace")
        p = data_e + 4
        if p > n:
            break
    return None


def load_overlay_manifest(root: str) -> dict:
    """Load the per-output-root tool marker manifest if present."""
    p = os.path.join(os.path.abspath(root), OVERLAY_MANIFEST_NAME)
    if not os.path.isfile(p):
        return {}
    try:
        with open(p, "r", encoding="utf-8") as fh:
            data = json.load(fh)
        if isinstance(data, dict) and data.get("tool") == "convert_legacy_spec_to_rmao.py":
            return data
    except Exception:  # noqa: BLE001
        pass
    return {}


def save_overlay_manifest(
    root: str,
    writer: "SafeWriter",
    new_outputs: Dict[str, dict],
    mtr_rels: Sequence[str],
) -> None:
    """Merge and atomically write the per-output-root tool marker manifest."""
    existing = load_overlay_manifest(root)
    merged_outputs: Dict[str, dict] = {}
    if isinstance(existing.get("outputs"), dict):
        for k, v in existing["outputs"].items():
            if isinstance(v, dict):
                merged_outputs[norm_key(k)] = v
    for k, v in new_outputs.items():
        merged_outputs[norm_key(k)] = v
    merged_mtrs = set()
    if isinstance(existing.get("mtr_files"), list):
        for m in existing["mtr_files"]:
            merged_mtrs.add(norm_key(str(m)))
    for m in mtr_rels:
        merged_mtrs.add(norm_key(str(m)))
    doc = {
        "tool": "convert_legacy_spec_to_rmao.py",
        "version": TOOL_VERSION,
        "updated": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "outputs": dict(sorted(merged_outputs.items())),
        "mtr_files": sorted(merged_mtrs),
    }
    p = writer.prepare_file(OVERLAY_MANIFEST_NAME)
    write_file_nofollow(root, p, (json.dumps(doc, indent=1, sort_keys=False) + "\n").encode("utf-8"))


class VFS:
    """case-insensitive multi-root virtual file system over loose files, .pk4 and .resources"""

    def __init__(self, roots: Sequence[str], skip_dirs: Sequence[str] = CLEAN_SOURCE_SKIP_DIRS):
        self.roots = [os.path.abspath(r) for r in roots]
        self.skip_dirs = set(d.lower() for d in skip_dirs)
        # stem -> [ ( root_index, tier, ext, desc ) ] in insertion ( = priority ) order
        self.images: Dict[str, List[tuple]] = {}
        # stem -> [ ( root_index, usage, cube, suffix, desc ) ]
        self.bimages: Dict[str, List[tuple]] = {}
        # lower relpath -> [ ( root_index, desc, display_relpath ) ] for materials/*.mtr
        self.mtrs: Dict[str, List[tuple]] = {}
        # ( root_index, norm_relpath ) -> manifest output entry for tool-generated files
        self.root_manifests: List[dict] = []
        self.generated_meta: Dict[Tuple[int, str], dict] = {}
        self._png_tag_cache: Dict[str, Optional[str]] = {}
        self.stats = {
            "loose_images": 0, "pk4": 0, "pk4_images": 0, "smf": 0, "smf_entries": 0,
            "resources": 0, "resources_entries": 0,
            "bimages": 0, "mtr": 0, "errors": [],
        }
        for i, r in enumerate(self.roots):
            mani = load_overlay_manifest(r)
            self.root_manifests.append(mani)
            outputs = mani.get("outputs") if isinstance(mani.get("outputs"), dict) else {}
            for rel_k, entry in outputs.items():
                if isinstance(entry, dict):
                    self.generated_meta[(i, norm_key(rel_k))] = entry
            self._index_root(i, r)

    # -- generated-output tracking (strict P1-4 idempotency guard) -------------------------
    def _loose_rel(self, ri: int, abs_path: str) -> str:
        return norm_key(os.path.relpath(abs_path, self.roots[ri]).replace(os.sep, "/"))

    def get_tool_tag(self, ri: int, desc: tuple) -> Optional[str]:
        """Return tool tag (e.g. 'diffuse', 'normal', 'rune_decal', 'spec_rmao:metal') if `desc`
        is a loose file previously generated by this tool (via root manifest or PNG tEXt chunk)."""
        if desc[0] != "loose":
            return None
        abs_path = desc[1]
        rel = self._loose_rel(ri, abs_path)
        meta = self.generated_meta.get((ri, rel))
        if meta is not None:
            return str(meta.get("tool_tag") or meta.get("kind") or "generated")
        if abs_path.lower().endswith(".png"):
            if abs_path not in self._png_tag_cache:
                self._png_tag_cache[abs_path] = read_png_tool_tag(abs_path)
            return self._png_tag_cache[abs_path]
        return None

    def is_generated_source(self, ri: int, desc: tuple) -> bool:
        return self.get_tool_tag(ri, desc) is not None

    def is_generated_path(self, ri: int, rel_path: str) -> bool:
        rel = norm_key(rel_path)
        if (ri, rel) in self.generated_meta:
            return True
        full = os.path.join(self.roots[ri], *rel.split("/"))
        if full.lower().endswith(".png") and os.path.isfile(full):
            if full not in self._png_tag_cache:
                self._png_tag_cache[full] = read_png_tool_tag(full)
            return self._png_tag_cache[full] is not None
        return False

    def is_already_generated(
        self,
        rel_path: str,
        kind: str,
        is_metal: Optional[bool] = None,
        roots_to_check: Optional[Sequence[int]] = None,
        roughness_curve: Optional[str] = None,
    ) -> bool:
        """True if `rel_path` already exists on disk in any checked VFS root as a tool-generated
        output of `kind` (and matching `is_metal` and `roughness_curve` when specified)."""
        rel = norm_key(rel_path)
        base_tag = kind if (kind != "spec_rmao" or is_metal is None) else (
            "spec_rmao:metal" if is_metal else "spec_rmao:dielectric"
        )
        want_tag = (
            "%s:%s" % (base_tag, roughness_curve)
            if (kind == "spec_rmao" and is_metal is not None and roughness_curve)
            else base_tag
        )
        rlist = range(len(self.roots)) if roots_to_check is None else roots_to_check
        for ri in rlist:
            full = os.path.join(self.roots[ri], *rel.split("/"))
            if not os.path.isfile(full):
                continue
            meta = self.generated_meta.get((ri, rel))
            if meta is not None:
                mk = str(meta.get("kind") or "")
                mt = str(meta.get("tool_tag") or mk)
                if mk == kind:
                    if kind == "spec_rmao" and is_metal is not None:
                        metal_ok = (
                            bool(meta["is_metal"]) == bool(is_metal)
                            if meta.get("is_metal") is not None
                            else (mt == base_tag or mt.startswith(base_tag + ":"))
                        )
                        curve_ok = (
                            True
                            if roughness_curve is None
                            else (meta.get("roughness_curve") == roughness_curve or mt == want_tag)
                        )
                        if metal_ok and curve_ok:
                            return True
                    else:
                        return True
            if full.lower().endswith(".png"):
                if full not in self._png_tag_cache:
                    self._png_tag_cache[full] = read_png_tool_tag(full)
                tag = self._png_tag_cache[full]
                if tag is not None:
                    if kind == "spec_rmao" and is_metal is not None:
                        if roughness_curve is not None:
                            if tag == want_tag:
                                return True
                        elif tag == base_tag or tag.startswith(base_tag + ":"):
                            return True
                    elif tag == kind or tag.startswith(kind + ":"):
                        return True
        return False

    # -- indexing --------------------------------------------------------------------------
    def _add_image(self, key: str, ri: int, tier: int, desc: tuple) -> None:
        stem, ext = strip_image_ext(key)
        if ext not in IMAGE_EXTS:
            return
        self.images.setdefault(stem, []).append((ri, tier, ext, desc))
        if stem.startswith("dds/"):  # classic Doom 3 dds/<path>.dds layout
            self.images.setdefault(stem[4:], []).append((ri, tier, ".dds_legacy", desc))

    def _add_bimage(self, key: str, ri: int, desc: tuple) -> None:
        m = BIMAGE_NAME_RE.match(key)
        if not m:
            return
        stem, _ = strip_image_ext(m.group("stem"))
        self.bimages.setdefault(stem, []).append((
            ri, int(m.group("usage")), int(m.group("cube")), m.group("suffix"), desc,
        ))
        self.stats["bimages"] += 1

    def _add_entry(self, key: str, ri: int, tier: int, desc: tuple, display: str) -> None:
        if key.endswith(".bimage"):
            self._add_bimage(key, ri, desc)
        elif key.endswith(".mtr") and key.startswith("materials/"):
            self.mtrs.setdefault(key, []).append((ri, desc, display))
            self.stats["mtr"] += 1
        else:
            if tier == TIER_LOOSE:
                self.stats["loose_images"] += 1
            self._add_image(key, ri, tier, desc)

    def _index_root(self, ri: int, root: str) -> None:
        if not os.path.isdir(root):
            raise SystemExit("error: root %r is not a directory" % root)
        pk4s, smfs, resources, seen = [], [], [], set()
        for dirpath, dirnames, filenames in os.walk(root, followlinks=True):
            real = os.path.realpath(dirpath)
            if real in seen:
                dirnames[:] = []
                continue
            seen.add(real)
            rel_dir = os.path.relpath(dirpath, root)
            rel_dir = "" if rel_dir == "." else rel_dir.replace(os.sep, "/")
            if rel_dir == "":
                dirnames[:] = [
                    d for d in dirnames
                    if d.lower() not in self.skip_dirs
                    and not d.lower().startswith(("renderprogs", "rmao_overlay", "rmao-overlay"))
                    and not os.path.isfile(os.path.join(dirpath, d, OVERLAY_MANIFEST_NAME))
                ]
            else:
                dirnames[:] = [
                    d for d in dirnames
                    if d.lower() not in ("rmao_overlay",)
                    and not d.lower().startswith(("rmao_overlay", "rmao-overlay"))
                    and not os.path.isfile(os.path.join(dirpath, d, OVERLAY_MANIFEST_NAME))
                ]
            dirnames.sort()
            for fn in sorted(filenames):
                rel = (rel_dir + "/" + fn) if rel_dir else fn
                low = norm_key(rel)
                full = os.path.join(dirpath, fn)
                if low.endswith(".pk4"):
                    pk4s.append(full)
                elif low.endswith(".smf") and rel_dir.lower() in ("", "maps"):
                    smfs.append((rel_dir.lower() == "maps", low, full))
                elif low.endswith(".resources"):
                    resources.append((low, full))
                elif low.endswith(IMAGE_EXTS) or low.endswith(".bimage") or low.endswith(".mtr"):
                    self._add_entry(low, ri, TIER_LOOSE, ("loose", full), rel)
        # Stage-1 pack precedence: .pk4 > .smf > .resources (highest priority appended first)
        # .pk4: later ( alphabetically ) archives override earlier ones, as in idFileSystem
        for zp in sorted(pk4s, key=lambda p: os.path.basename(p).lower(), reverse=True):
            try:
                zf = zipfile.ZipFile(zp)
            except Exception as e:  # noqa: BLE001
                self.stats["errors"].append("pk4 %s: %s" % (zp, e))
                continue
            self.stats["pk4"] += 1
            for info in zf.infolist():
                if info.is_dir():
                    continue
                low = norm_key(info.filename)
                if low.endswith(IMAGE_EXTS):
                    self.stats["pk4_images"] += 1
                if low.endswith(IMAGE_EXTS) or low.endswith(".bimage") or low.endswith(".mtr"):
                    self._add_entry(low, ri, TIER_PK4, ("pk4", zp, info.filename), "%s:%s" % (zp, info.filename))
            zf.close()
        # .smf: maps/*.smf then root *.smf, reverse-lex within each (matching idFileSystemLocal::AddGameDirectory)
        for _is_map, _low_smf, sp in sorted(
            smfs, key=lambda item: (1 if item[0] else 0, os.path.basename(item[2]).lower()), reverse=True
        ):
            try:
                sc = SmfContainer(sp)
            except Exception as e:  # noqa: BLE001
                self.stats["errors"].append("smf %s: %s" % (sp, e))
                continue
            self.stats["smf"] += 1
            self.stats["smf_entries"] += len(sc.entries)
            for name, data_off, uncomp_sz, stored_sz, comp in sc.entries:
                if name.endswith(".bimage") or name.endswith(".mtr") or name.endswith(IMAGE_EXTS):
                    self._add_entry(
                        name, ri, TIER_PK4,
                        ("smf", sp, data_off, uncomp_sz, stored_sz, comp, name),
                        "%s:%s" % (sp, name),
                    )
        # .resources: _ordered, _common, then the rest ( maps/*.resources ) by name
        def res_order(item):
            low = item[0]
            base = os.path.basename(low)
            return (0 if base == "_ordered.resources" else 1 if base == "_common.resources" else 2, low)

        for low_name, rp in sorted(resources, key=res_order):
            try:
                entries = read_resources_index(rp)
            except Exception as e:  # noqa: BLE001
                self.stats["errors"].append("resources %s: %s" % (rp, e))
                continue
            self.stats["resources"] += 1
            self.stats["resources_entries"] += len(entries)
            for name, off, ln in entries:
                if name.endswith(".bimage") or name.endswith(".mtr") or name.endswith(IMAGE_EXTS):
                    self._add_entry(name, ri, TIER_PK4, ("res", rp, off, ln, name), "%s:%s" % (rp, name))

    # -- lookup ----------------------------------------------------------------------------
    def has_tga(self, stem: str) -> bool:
        """True if any mounted root contains a non-generated loose or .pk4 .tga for `stem`
        (shadows .png in LoadTGA)."""
        for (ri, tier, ext, desc) in self.images.get(stem, ()):
            if ext != ".tga":
                continue
            if tier == TIER_LOOSE and self.is_generated_source(ri, desc):
                continue
            return True
        return False

    def bimage_candidates(
        self,
        stem: str,
        ri: int,
        usage_pref: Sequence[int] = BIMAGE_USAGE_PREFERENCE,
        skip_nv: bool = True,
    ) -> List[tuple]:
        out = []
        for (r, usage, cube, suffix, desc) in self.bimages.get(stem, ()):
            if r != ri or cube != 0 or usage not in usage_pref:
                continue
            if skip_nv and "_nv" in suffix:
                continue
            rank = (usage_pref.index(usage), 0 if suffix == "" else 1 if suffix.startswith("_m") else 2)
            out.append((rank, usage, suffix, desc))
        out.sort(key=lambda t: t[0])
        return out

    def _probe_bimage(self, desc: tuple, allowed_cfm: Set[int]) -> Optional[BImageInfo]:
        try:
            info = parse_bimage_header(read_source_head(desc, BIMAGE_HEADER.size))
        except Exception:  # noqa: BLE001
            return None
        if info.fmt not in SUPPORTED_BIMAGE_FORMATS:
            return None
        if info.color_fmt not in allowed_cfm:
            return None
        if info.color_fmt == CFM_YCOCG_DXT5 and info.fmt != FMT_DXT5:
            return None
        return info

    def _bimage_hit(self, desc: tuple, ri: int, usage: int, suffix: str, info: Optional[BImageInfo]) -> dict:
        hit = {
            "desc": desc, "root": self.roots[ri], "root_index": ri, "tier": "bimage", "ext": ".bimage",
            "usage": usage, "suffix": suffix,
        }
        if info is not None:
            hit.update(
                format=FMT_NAMES.get(info.fmt, info.fmt),
                color_format=info.color_fmt,
                bimage_version=info.version,
                width=info.width,
                height=info.height,
            )
        return hit

    def resolve(
        self,
        stem: str,
        want_ext: str = ".tga",
        probe: bool = True,
        usage_pref: Sequence[int] = BIMAGE_USAGE_PREFERENCE,
        allowed_cfm: Set[int] = frozenset({CFM_DEFAULT, CFM_YCOCG_DXT5}),
        prefer_non_ycocg: bool = False,
        skip_generated: bool = True,
        exclude_realpaths: Optional[Set[str]] = None,
    ) -> Optional[dict]:
        """VFS order: for each root (game dir, then base dirs): loose -> pk4/resources images -> bimage.
        When `skip_generated=True` (default), tool-generated overlay outputs are never re-ingested
        as legacy sources. When `exclude_realpaths` is given, loose files matching those realpaths
        are skipped so a target image can never equal its own source."""
        order = [want_ext or ".tga"] + [e for e in EXT_FALLBACK_ORDER if e != want_ext] + [".dds_legacy"]
        cands = self.images.get(stem, ())
        for ri in range(len(self.roots)):
            for tier in (TIER_LOOSE, TIER_PK4):
                hits = []
                for c in cands:
                    if c[0] != ri or c[1] != tier:
                        continue
                    if tier == TIER_LOOSE:
                        if skip_generated and self.is_generated_source(ri, c[3]):
                            continue
                        if exclude_realpaths and os.path.realpath(c[3][1]) in exclude_realpaths:
                            continue
                    hits.append(c)
                if hits:
                    hits.sort(key=lambda c: order.index(c[2]) if c[2] in order else 99)
                    c = hits[0]
                    return {
                        "desc": c[3], "root": self.roots[ri], "root_index": ri, "tier": TIER_NAMES[tier],
                        "ext": ".dds" if c[2] == ".dds_legacy" else c[2],
                    }
            bcands = self.bimage_candidates(stem, ri, usage_pref=usage_pref)
            ycocg_fallback = None
            for rank, usage, suffix, desc in bcands:
                if probe:
                    info = self._probe_bimage(desc, allowed_cfm)
                    if info is None:
                        continue
                    hit = self._bimage_hit(desc, ri, usage, suffix, info)
                    if prefer_non_ycocg and info.color_fmt == CFM_YCOCG_DXT5:
                        if ycocg_fallback is None:
                            ycocg_fallback = hit
                        continue
                    return hit
                return self._bimage_hit(desc, ri, usage, suffix, None)
            if ycocg_fallback is not None:
                return ycocg_fallback
        return None

    def resolve_bimage_only(
        self,
        stem: str,
        usage_pref: Sequence[int],
        allowed_cfm: Set[int],
        skip_nv: bool = True,
    ) -> Optional[dict]:
        for ri in range(len(self.roots)):
            for rank, usage, suffix, desc in self.bimage_candidates(stem, ri, usage_pref=usage_pref, skip_nv=skip_nv):
                info = self._probe_bimage(desc, allowed_cfm)
                if info is not None:
                    return self._bimage_hit(desc, ri, usage, suffix, info)
        return None

    def resolve_diffuse_with_alpha(
        self,
        stem: str,
        want_ext: str = ".tga",
        exclude_realpaths: Optional[Set[str]] = None,
    ) -> Optional[dict]:
        """Resolve a diffuse texture + optional companion #__0200 (TD_DEFAULT, preferred whenever
        it carries genuine non-opaque alpha) or #__1000 (TD_COVERAGE) alpha."""
        # Image_load.cpp:1400-1413 retail quirk: bulletglass1_d redirects #__0100 -> #__0200
        pref = RUNE_DIFFUSE_USAGE_PREFERENCE if stem == "textures/decals/bulletglass1_d" else DIFFUSE_USAGE_PREFERENCE
        src = self.resolve(
            stem, want_ext=want_ext, probe=True, usage_pref=pref,
            allowed_cfm={CFM_DEFAULT, CFM_YCOCG_DXT5},
            skip_generated=True, exclude_realpaths=exclude_realpaths,
        )
        if src is None:
            return None
        # Companion alpha lookup for YCoCg diffuse bimages (which drop opacity alpha):
        # Prefer #__0200 (8-bit DXT5/RGBA8 alpha) over lossy #__1000 (6-bit DXT1 green)
        # whenever #__0200 exists with genuine non-opaque alpha (min(A) < 255 and max(A) > 0).
        if src["tier"] == "bimage" and src.get("color_format") == CFM_YCOCG_DXT5:
            def_alpha = self.resolve_bimage_only(stem, [TD_DEFAULT], {CFM_DEFAULT})
            use_0200 = False
            if def_alpha is not None:
                try:
                    a_px, _ = decode_bimage(read_source(def_alpha["desc"]), unpack_normal=False)
                    a_ch = a_px[..., 3]
                    if int(a_ch.min()) < 255 and int(a_ch.max()) > 0:
                        use_0200 = True
                except Exception:  # noqa: BLE001
                    use_0200 = False
            if use_0200:
                src["alpha_desc"] = def_alpha["desc"]
                src["alpha_kind"] = "default_0200"
            else:
                cov = self.resolve_bimage_only(stem, [TD_COVERAGE], {CFM_GREEN_ALPHA, CFM_DEFAULT})
                if cov is not None:
                    src["alpha_desc"] = cov["desc"]
                    src["alpha_kind"] = "coverage_1000"
        return src

    def resolve_normal(
        self,
        stem: str,
        want_ext: str = ".tga",
        exclude_realpaths: Optional[Set[str]] = None,
    ) -> Optional[dict]:
        """Resolve a direct normal map (loose/pk4 image or #__0300 CFM_NORMAL_DXT5 bimage)."""
        return self.resolve(
            stem, want_ext=want_ext, probe=True, usage_pref=BUMP_USAGE_PREFERENCE,
            allowed_cfm={CFM_NORMAL_DXT5, CFM_DEFAULT},
            skip_generated=True, exclude_realpaths=exclude_realpaths,
        )

    def resolve_bump_program(self, prog_key: str) -> Optional[dict]:
        """Resolve a prebaked addnormals(...)/heightmap(...) #__0300 bimage."""
        candidates = [prog_key]
        # Match Image_load.cpp:774 StripFileExtension on decimal scale tails (e.g. 2.5 -> 2)
        tail = prog_key.rsplit("/", 1)[-1]
        if "." in tail:
            candidates.append(prog_key[:prog_key.rfind(".")])
        for key in candidates:
            hit = self.resolve_bimage_only(key, BUMP_USAGE_PREFERENCE, {CFM_NORMAL_DXT5, CFM_DEFAULT})
            if hit is not None:
                hit["prog_key"] = key
                return hit
        return None

    def resolve_makealpha(self, stem: str, exclude_realpaths: Optional[Set[str]] = None) -> Optional[dict]:
        """Resolve makealpha(<stem>): prefer prebaked makealpha/<stem>#__0200.bimage,
        else fall back to raw <stem> image (where alpha = mean RGB)."""
        ma_key = "makealpha/" + stem
        hit = self.resolve_bimage_only(ma_key, [TD_DEFAULT, TD_DIFFUSE], {CFM_DEFAULT})
        if hit is not None:
            hit["makealpha_mode"] = "prebaked"
            return hit
        raw = self.resolve(
            stem, want_ext=".tga", probe=True, usage_pref=FILTER_USAGE_PREFERENCE,
            allowed_cfm={CFM_DEFAULT, CFM_YCOCG_DXT5},
            skip_generated=True, exclude_realpaths=exclude_realpaths,
        )
        if raw is not None:
            raw["makealpha_mode"] = "compute_from_rgb"
            return raw
        return None

    def exists(self, stem: str, include_generated: bool = True) -> Optional[dict]:
        """any image or any .bimage ( any usage ) for the stem: what the engine could load"""
        r = self.resolve(stem, probe=False, skip_generated=not include_generated)
        if r is not None:
            return r
        for (ri, usage, cube, suffix, desc) in self.bimages.get(stem, ()):
            return {
                "desc": desc, "root": self.roots[ri], "root_index": ri,
                "tier": "bimage", "ext": ".bimage", "usage": usage,
            }
        return None


# ========================================================================================
# 4. comment / quote faithful .mtr lexer + full material / stage parser + surgical rewriter
# ========================================================================================
TOKEN_RE = re.compile(
    r"""(?P<ws>[ \t\r\n\v\f]+)
      | (?P<lc>//[^\n]*)
      | (?P<bc>/\*.*?(?:\*/|\Z))
      | (?P<str>"[^"\n]*(?:"|(?=\n)|\Z))
      | (?P<punct>[{}(),;])
      | (?P<word>(?:[^ \t\r\n\v\f{}(),;"/]|/(?![/*]))+)
    """, re.S | re.X)
LEXER_NAME_RE = re.compile(r"^[A-Za-z_/\\.][A-Za-z0-9_/\\:.-]*$")


@dataclass
class Tok:
    kind: str     # word | str | punct
    start: int
    end: int
    line: int
    text: str

    @property
    def value(self) -> str:
        if self.kind == "str":
            inner_end = self.end - 1 if (self.end - self.start >= 2 and self.text.endswith('"')) else self.end
            return self.text[1:inner_end - self.start] if inner_end > self.start else ""
        return self.text

    @property
    def value_span(self) -> Tuple[int, int]:
        if self.kind == "str":
            inner_end = self.end - 1 if (self.end - self.start >= 2 and self.text.endswith('"')) else self.end
            return self.start + 1, inner_end
        return self.start, self.end


def tokenize(text: str) -> List[Tok]:
    nl = [m.start() for m in re.finditer("\n", text)]
    toks = []
    for m in TOKEN_RE.finditer(text):
        k = m.lastgroup
        if k in ("ws", "lc", "bc"):
            continue
        s = m.start()
        toks.append(Tok(k, s, m.end(), bisect.bisect_right(nl, s - 1) + 1, m.group()))
    return toks


@dataclass
class ImageOperand:
    is_program: bool = False
    bad_token: bool = False
    img: Optional[str] = None          # plain image path OR program head name
    span: Optional[Tuple[int, int]] = None
    line: int = 0
    prog_func: str = ""                # e.g. "addnormals", "heightmap", "makealpha"
    prog_key: str = ""                 # canonical bimage key e.g. "addnormals/a/heightmap/b/5"
    leaves: List[Tuple[str, str]] = field(default_factory=list)  # [(func_ctx, leaf_stem)]
    end_index: int = 0                 # token index immediately after this operand


@dataclass
class SpecRef:
    form: str                       # shorthand | shorthand2 | stage
    keyword: str                    # original keyword text ( specularMap, rmaomap, ... )
    kw_span: Tuple[int, int]
    line: int
    img: Optional[str] = None       # image token value ( None = missing )
    img_span: Optional[Tuple[int, int]] = None
    img_line: int = 0
    is_program: bool = False
    bad_token: bool = False
    rmao_keyword: bool = False      # already rmaomap / pbrmap / blend rmaomap
    stage_line: int = 0
    note: str = ""
    decl_index: int = -1            # index into MtrDoc.decls


@dataclass
class MapRef:
    role: str                       # diffuse | bump
    form: str                       # shorthand | stage
    keyword: str
    kw_span: Tuple[int, int]
    line: int
    operand: ImageOperand
    decl_index: int = -1
    stage_index: int = -1


@dataclass
class MtrStage:
    index: int
    open_pos: int                   # char offset of '{'
    close_pos: int                  # char offset of '}'
    line: int
    tokens: List[Tok]
    blend: Optional[str] = None
    blend_custom: Optional[Tuple[str, str]] = None
    map_op: Optional[ImageOperand] = None
    cubemap: Optional[str] = None
    texgen: Optional[str] = None
    has_maskcolor: bool = False
    has_maskalpha: bool = False
    has_alphatest: bool = False
    vertex_color_kw: Optional[str] = None
    has_colored: bool = False
    has_tex_xform: bool = False
    program: Optional[str] = None
    if_clause: Optional[str] = None


@dataclass
class MtrDecl:
    index: int
    dtype: str                      # material | table | ...
    name: str                       # lowercased / normalized
    orig_name: str
    open_pos: int                   # char offset of '{'
    close_pos: int                  # char offset of '}'
    line: int
    top_keywords: Set[str] = field(default_factory=set)
    stages: List[MtrStage] = field(default_factory=list)
    spec_refs: List[SpecRef] = field(default_factory=list)
    diffuse_refs: List[MapRef] = field(default_factory=list)
    bump_refs: List[MapRef] = field(default_factory=list)
    all_prog_leaves: List[Tuple[str, str]] = field(default_factory=list)
    repack_markers: Set[str] = field(default_factory=set)
    marker_span: Optional[Tuple[int, int]] = None

    @property
    def has_spec_marker(self) -> bool:
        return MARKER_SPEC in self.repack_markers

    @property
    def has_glass_marker(self) -> bool:
        return MARKER_GLASS in self.repack_markers

    @property
    def has_bump_marker(self) -> bool:
        return MARKER_BUMP in self.repack_markers

    @property
    def surftypes(self) -> Set[str]:
        return self.top_keywords & ALL_SURFTYPES

    @property
    def has_translucent(self) -> bool:
        return "translucent" in self.top_keywords

    @property
    def has_decal_macro(self) -> bool:
        return "decal_macro" in self.top_keywords

    @property
    def has_spectrum(self) -> bool:
        return "spectrum" in self.top_keywords

    @property
    def has_ppr(self) -> bool:
        return "ppr" in self.top_keywords

    @property
    def has_ssr(self) -> bool:
        return "ssr" in self.top_keywords

    @property
    def has_glass_kw(self) -> bool:
        return "glass" in self.top_keywords

    @property
    def has_refract(self) -> bool:
        if "transmission" in self.top_keywords:
            return True
        return any((st.program or "").lower().startswith("refract") for st in self.stages)

    @property
    def has_alphatest(self) -> bool:
        return any(st.has_alphatest for st in self.stages)

    @property
    def has_bump(self) -> bool:
        return len(self.bump_refs) > 0

    @property
    def diffuse_stems(self) -> Set[str]:
        out: Set[str] = set()
        for mr in self.diffuse_refs:
            if not mr.operand.is_program and not mr.operand.bad_token and mr.operand.img:
                out.add(normalize_image(mr.operand.img)[0])
        return out


def _canonicalize_prog_tokens(prog_toks: List[Tok]) -> str:
    """Match ImageManager.cpp:424-429 + BinaryImage.cpp:1947-1954 image-program bimage key."""
    parts = []
    for t in prog_toks:
        if t.kind == "punct":
            if t.text in ("(", ","):
                parts.append("/")
            elif t.text == ")":
                continue
            else:
                parts.append(t.text)
        else:
            v = t.value.replace("\\", "/").lower()
            for ext in (".tga", ".jpg", ".jpeg", ".png", ".exr", ".hdr"):
                if ext in v:
                    v = v.replace(ext, "")
            v = v.replace("(", "/").replace(",", "/").replace(")", "").replace(" ", "")
            parts.append(v)
    return "".join(parts)


def _extract_prog_leaves(prog_toks: List[Tok]) -> List[Tuple[str, str]]:
    """Extract (enclosing_func, leaf_stem) pairs from a balanced image-program token slice."""
    leaves: List[Tuple[str, str]] = []
    func_stack: List[str] = []
    i = 0
    n = len(prog_toks)
    while i < n:
        t = prog_toks[i]
        if t.kind == "punct":
            if t.text == ")" and func_stack:
                func_stack.pop()
            i += 1
            continue
        if i + 1 < n and prog_toks[i + 1].kind == "punct" and prog_toks[i + 1].text == "(":
            func_stack.append(t.value.lower())
            i += 2
            continue
        # Leaf argument (ignore plain numeric scale arguments like "5" or ".5" or "-2")
        val = t.value.strip()
        if val and not re.match(r"^[+-]?(?:\d+\.?\d*|\.\d+)$", val):
            stem, _ = normalize_image(val)
            ctx = func_stack[-1] if func_stack else ""
            if stem and not stem.startswith("_"):
                leaves.append((ctx, stem))
        i += 1
    return leaves


def _parse_image_operand_full(toks: List[Tok], j: int, stop_at: Optional[int] = None) -> ImageOperand:
    """Parse a plain image token OR a balanced image-program expression starting at toks[j]."""
    limit = len(toks) if stop_at is None else min(len(toks), stop_at)
    if j >= limit or toks[j].kind == "punct":
        return ImageOperand(bad_token=True, end_index=j)
    t = toks[j]
    # Balanced image program: func( ... )
    if j + 1 < limit and toks[j + 1].kind == "punct" and toks[j + 1].text == "(":
        depth = 0
        k = j + 1
        while k < limit:
            tk = toks[k]
            if tk.kind == "punct" and tk.text == "(":
                depth += 1
            elif tk.kind == "punct" and tk.text == ")":
                depth -= 1
                if depth == 0:
                    prog_toks = toks[j:k + 1]
                    return ImageOperand(
                        is_program=True,
                        bad_token=False,
                        img=t.value,
                        span=(t.start, tk.end),
                        line=t.line,
                        prog_func=t.value.lower(),
                        prog_key=_canonicalize_prog_tokens(prog_toks),
                        leaves=_extract_prog_leaves(prog_toks),
                        end_index=k + 1,
                    )
            elif tk.kind == "punct" and tk.text in ("{", "}"):
                return ImageOperand(is_program=True, bad_token=True, img=t.value,
                                    span=t.value_span, line=t.line, prog_func=t.value.lower(), end_index=k)
            k += 1
        return ImageOperand(is_program=True, bad_token=True, img=t.value,
                            span=t.value_span, line=t.line, prog_func=t.value.lower(), end_index=limit)
    if "(" in t.value or ")" in t.value:
        return ImageOperand(is_program=True, bad_token=False, img=t.value,
                            span=t.value_span, line=t.line, prog_func=t.value.split("(", 1)[0].lower(),
                            end_index=j + 1)
    if t.kind == "word" and not LEXER_NAME_RE.match(t.value):
        return ImageOperand(bad_token=True, img=t.value, span=t.value_span, line=t.line, end_index=j + 1)
    if t.kind == "str" and (t.value.strip() == "" or any(ch.isspace() for ch in t.value)):
        return ImageOperand(bad_token=True, img=t.value, span=t.value_span, line=t.line, end_index=j + 1)
    return ImageOperand(is_program=False, bad_token=False, img=t.value,
                        span=t.value_span, line=t.line, end_index=j + 1)


def _extract_if_clause(text: str, toks: List[Tok], idxs: List[int]) -> Optional[str]:
    """If a stage begins with `if ( ... )` or `if parm`, extract its exact source text."""
    for k, ti in enumerate(idxs):
        t = toks[ti]
        if t.kind == "word" and t.text.lower() == "if" and k + 1 < len(idxs):
            nxt = toks[idxs[k + 1]]
            if nxt.kind == "punct" and nxt.text == "(":
                depth = 0
                for m in range(k + 1, len(idxs)):
                    tm = toks[idxs[m]]
                    if tm.kind == "punct" and tm.text == "(":
                        depth += 1
                    elif tm.kind == "punct" and tm.text == ")":
                        depth -= 1
                        if depth == 0:
                            return text[t.start:tm.end]
            else:
                return text[t.start:nxt.end]
            break
    return None


def _process_stage_full(
    text: str,
    toks: List[Tok],
    idxs: List[int],
    open_tok: Tok,
    close_tok: Tok,
    decl: MtrDecl,
    refs: List[SpecRef],
    warnings: List[str],
) -> MtrStage:
    st_toks = [toks[ti] for ti in idxs]
    st = MtrStage(
        index=len(decl.stages),
        open_pos=open_tok.start,
        close_pos=close_tok.start,
        line=open_tok.line,
        tokens=st_toks,
        if_clause=_extract_if_clause(text, toks, idxs),
    )
    blend_tok = None
    blend_kind = None
    maps: List[Tuple[int, ImageOperand]] = []
    stage_end_ti = idxs[-1] + 1 if idxs else open_tok.start
    k = 0
    m_len = len(idxs)
    while k < m_len:
        ti = idxs[k]
        t = toks[ti]
        if t.kind != "word":
            k += 1
            continue
        low = t.text.lower()
        if low == "blend" and k + 1 < m_len:
            nt = toks[idxs[k + 1]]
            if nt.kind == "word":
                nlow = nt.text.lower()
                if (k + 3 < m_len and toks[idxs[k + 2]].kind == "punct" and toks[idxs[k + 2]].text == ","
                        and toks[idxs[k + 3]].kind == "word"):
                    st.blend = "custom"
                    st.blend_custom = (nlow, toks[idxs[k + 3]].text.lower())
                    if st.blend_custom == ("gl_dst_color", "gl_zero"):
                        st.blend = "filter"
                    elif st.blend_custom == ("gl_one", "gl_one"):
                        st.blend = "add"
                    k += 4
                    continue
                st.blend = nlow
                if nlow in ({BLEND_SPEC_LEGACY} | BLEND_SPEC_RMAO):
                    blend_tok = nt
                    blend_kind = "spec"
                elif nlow in BLEND_DIFFUSE:
                    blend_tok = nt
                    blend_kind = "diffuse"
                elif nlow in BLEND_BUMP:
                    blend_tok = nt
                    blend_kind = "bump"
                k += 2
                continue
        elif low == "map" and k + 1 < m_len:
            op = _parse_image_operand_full(toks, idxs[k + 1], stop_at=stage_end_ti)
            maps.append((k, op))
            if op.is_program and op.leaves:
                decl.all_prog_leaves.extend(op.leaves)
            # advance k past operand tokens
            while k + 1 < m_len and idxs[k + 1] < op.end_index:
                k += 1
            k += 1
            continue
        elif low in ("cubemap", "cameracubemap", "cubemapsingle", "equirectangularmap") and k + 1 < m_len:
            st.cubemap = toks[idxs[k + 1]].value
            k += 2
            continue
        elif low == "texgen" and k + 1 < m_len:
            st.texgen = toks[idxs[k + 1]].value.lower()
            k += 2
            continue
        elif low == "maskcolor":
            st.has_maskcolor = True
        elif low == "maskalpha":
            st.has_maskalpha = True
        elif low == "alphatest":
            st.has_alphatest = True
        elif low == "vertexcolor":
            st.vertex_color_kw = "vertexColor"
        elif low == "inversevertexcolor":
            st.vertex_color_kw = "inverseVertexColor"
        elif low == "colored":
            st.has_colored = True
        elif low in STAGE_TEX_XFORM_KEYWORDS:
            st.has_tex_xform = True
        elif low in ("program", "fragmentprogram", "vertexprogram") and k + 1 < m_len:
            st.program = toks[idxs[k + 1]].value.lower()
            k += 2
            continue
        elif low == "fragmentmap" and k + 2 < m_len:
            op = _parse_image_operand_full(toks, idxs[k + 2], stop_at=stage_end_ti)
            if op.is_program and op.leaves:
                decl.all_prog_leaves.extend(op.leaves)
            while k + 1 < m_len and idxs[k + 1] < op.end_index:
                k += 1
            k += 1
            continue
        k += 1

    if maps:
        st.map_op = maps[-1][1]

    if blend_kind == "spec" and blend_tok is not None:
        r = SpecRef(
            form="stage",
            keyword=blend_tok.text,
            kw_span=(blend_tok.start, blend_tok.end),
            line=blend_tok.line,
            rmao_keyword=blend_tok.text.lower() in BLEND_SPEC_RMAO,
            stage_line=open_tok.line,
            decl_index=decl.index,
        )
        if not maps:
            r.bad_token = True
            r.note = "specular stage without a map"
        else:
            if len(maps) > 1:
                warnings.append("line %d: specular stage with %d 'map' keywords, the last one wins"
                                % (open_tok.line, len(maps)))
            op = maps[-1][1]
            r.img, r.img_span, r.img_line = op.img, op.span, op.line
            r.is_program, r.bad_token = op.is_program, op.bad_token
        refs.append(r)
        decl.spec_refs.append(r)
    elif blend_kind in ("diffuse", "bump") and blend_tok is not None and maps:
        op = maps[-1][1]
        mr = MapRef(
            role=blend_kind,
            form="stage",
            keyword=blend_tok.text,
            kw_span=(blend_tok.start, blend_tok.end),
            line=blend_tok.line,
            operand=op,
            decl_index=decl.index,
            stage_index=st.index,
        )
        if blend_kind == "diffuse":
            decl.diffuse_refs.append(mr)
        else:
            decl.bump_refs.append(mr)

    decl.stages.append(st)
    return st


DECL_TYPE_KEYWORDS = frozenset({
    "table", "material", "skin", "sound", "entitydef", "mapdef", "fx",
    "particle", "af", "pda", "email", "video", "audio", "modelexport",
})


def parse_mtr_full(text: str) -> Tuple[List[MtrDecl], List[SpecRef], List[str]]:
    """Parse a .mtr file into full MtrDecl objects + SpecRef list + warnings."""
    toks = tokenize(text)
    decls: List[MtrDecl] = []
    refs: List[SpecRef] = []
    warnings: List[str] = []
    depth = 0
    header_buf: List[Tok] = []
    cur_decl: Optional[MtrDecl] = None
    stage_idxs: Optional[List[int]] = None
    stage_open_tok: Optional[Tok] = None
    i = 0
    n = len(toks)
    while i < n:
        t = toks[i]
        if t.kind == "punct" and t.text == "{":
            if depth == 0:
                words = [x for x in header_buf if x.kind in ("word", "str")]
                if len(words) >= 2 and words[-2].value.lower() in DECL_TYPE_KEYWORDS:
                    dtype = words[-2].value.lower()
                    orig_name = words[-1].value
                elif len(words) >= 1:
                    dtype = "material"
                    orig_name = words[-1].value
                else:
                    dtype = "material"
                    orig_name = ""
                cur_decl = MtrDecl(
                    index=len(decls),
                    dtype=dtype,
                    name=norm_key(orig_name),
                    orig_name=orig_name,
                    open_pos=t.start,
                    close_pos=t.start,
                    line=t.line,
                )
                decls.append(cur_decl)
                header_buf = []
            elif depth == 1:
                stage_idxs = []
                stage_open_tok = t
            depth += 1
            i += 1
            continue
        if t.kind == "punct" and t.text == "}":
            if depth == 2 and stage_idxs is not None and stage_open_tok is not None and cur_decl is not None:
                if cur_decl.dtype == "material":
                    _process_stage_full(text, toks, stage_idxs, stage_open_tok, t, cur_decl, refs, warnings)
                stage_idxs = None
                stage_open_tok = None
            elif depth == 1 and cur_decl is not None:
                cur_decl.close_pos = t.start
                if cur_decl.dtype == "material":
                    body = text[cur_decl.open_pos:cur_decl.close_pos]
                    for mm in MTR_MARKER_RE.finditer(body):
                        if cur_decl.marker_span is None:
                            cur_decl.marker_span = (cur_decl.open_pos + mm.start(), cur_decl.open_pos + mm.end())
                        for tag in re.split(r"[\s,]+", mm.group(1).strip()):
                            if tag:
                                cur_decl.repack_markers.add(tag.lower())
                cur_decl = None
            depth = max(0, depth - 1)
            if depth == 0:
                header_buf = []
            i += 1
            continue
        if depth == 0:
            if t.kind == "punct":
                header_buf = []
            else:
                header_buf.append(t)
            i += 1
            continue
        if depth >= 2:
            if stage_idxs is not None:
                stage_idxs.append(i)
            i += 1
            continue
        # depth == 1 (top-level material keywords and shorthand map directives)
        if cur_decl is None or cur_decl.dtype != "material":
            i += 1
            continue
        if t.kind == "word":
            low = t.text.lower()
            if low in TOP_SKIP_LINE_DIRECTIVES:
                cur_decl.top_keywords.add(low)
                ln = t.line
                i += 1
                while i < n and toks[i].line == ln and not (toks[i].kind == "punct" and toks[i].text in ("{", "}")):
                    i += 1
                continue
            if low in LEGACY_SHORTHAND or low in RMAO_SHORTHAND:
                op = _parse_image_operand_full(toks, i + 1)
                r = SpecRef(
                    form="shorthand2" if low in SHORTHAND2 else "shorthand",
                    keyword=t.text,
                    kw_span=(t.start, t.end),
                    line=t.line,
                    img=op.img,
                    img_span=op.span,
                    img_line=op.line,
                    is_program=op.is_program,
                    bad_token=op.bad_token,
                    rmao_keyword=low in RMAO_SHORTHAND,
                    decl_index=cur_decl.index,
                )
                if op.is_program and op.leaves:
                    cur_decl.all_prog_leaves.extend(op.leaves)
                refs.append(r)
                cur_decl.spec_refs.append(r)
                i = op.end_index if op.end_index > i else i + 1
                continue
            if low in DIFFUSE_SHORTHAND:
                op = _parse_image_operand_full(toks, i + 1)
                if op.is_program and op.leaves:
                    cur_decl.all_prog_leaves.extend(op.leaves)
                cur_decl.diffuse_refs.append(MapRef(
                    role="diffuse", form="shorthand", keyword=t.text,
                    kw_span=(t.start, t.end), line=t.line, operand=op, decl_index=cur_decl.index,
                ))
                i = op.end_index if op.end_index > i else i + 1
                continue
            if low in BUMP_SHORTHAND:
                op = _parse_image_operand_full(toks, i + 1)
                if op.is_program and op.leaves:
                    cur_decl.all_prog_leaves.extend(op.leaves)
                cur_decl.bump_refs.append(MapRef(
                    role="bump", form="shorthand", keyword=t.text,
                    kw_span=(t.start, t.end), line=t.line, operand=op, decl_index=cur_decl.index,
                ))
                i = op.end_index if op.end_index > i else i + 1
                continue
            if low in TOP_ONE_ARG_DIRECTIVES:
                cur_decl.top_keywords.add(low)
                if low == "lightfalloffimage":
                    op = _parse_image_operand_full(toks, i + 1)
                    if op.is_program and op.leaves:
                        cur_decl.all_prog_leaves.extend(op.leaves)
                    i = op.end_index if op.end_index > i else i + 1
                elif low == "deform":
                    # deform <type> [optional expr tokens on same line]
                    ln = t.line
                    i += 1
                    while i < n and toks[i].line == ln and not (toks[i].kind == "punct" and toks[i].text in ("{", "}")):
                        i += 1
                else:
                    # skip 1 argument token (if not a brace)
                    if i + 1 < n and not (toks[i + 1].kind == "punct" and toks[i + 1].text in ("{", "}")):
                        i += 2
                    else:
                        i += 1
                continue
            cur_decl.top_keywords.add(low)
        i += 1
    if depth != 0:
        warnings.append("unbalanced braces at EOF (depth %d)" % depth)
    return decls, refs, warnings


def parse_mtr(text: str) -> Tuple[List[SpecRef], List[str]]:
    _, refs, warnings = parse_mtr_full(text)
    return refs, warnings


def parse_mtr_decls(text: str) -> set:
    """Extract canonical top-level (decl_type, decl_name) pairs defined in a .mtr file."""
    decls, _, _ = parse_mtr_full(text)
    out = set()
    for d in decls:
        if d.dtype != "modelexport" and d.name:
            out.add((d.dtype, d.name))
    return out


def apply_edits(text: str, edits: List[Tuple[int, int, str]]) -> str:
    # Combine multiple zero-width insertions at the exact same offset cleanly
    merged: List[Tuple[int, int, str]] = []
    for s, e, rep in sorted(edits, key=lambda x: (x[0], x[1])):
        if merged and s == e and merged[-1][0] == merged[-1][1] == s:
            prev_s, prev_e, prev_rep = merged[-1]
            merged[-1] = (prev_s, prev_e, prev_rep + rep)
        else:
            merged.append((s, e, rep))
    for a, b in zip(merged, merged[1:]):
        if a[1] > b[0]:
            raise ValueError("overlapping edits %r %r" % (a, b))
    out = []
    pos = 0
    for s, e, rep in merged:
        out.append(text[pos:s])
        out.append(rep)
        pos = e
    out.append(text[pos:])
    return "".join(out)


# ========================================================================================
# 5. classification + planning (Def D metallic, rune decals, glass, diffuse/normals)
# ========================================================================================
def normalize_image(img: str) -> Tuple[str, str]:
    """-> ( lowercase stem key, lowercase ext or '' )"""
    return strip_image_ext(norm_key(img.strip()))


def is_already_rmao_stem(stem: str) -> bool:
    base = stem.rsplit("/", 1)[-1]
    return base.endswith("_rmao") or base.endswith("_rmaod") or "_rmao" in base


def is_modern_or_test_path(path: str) -> bool:
    return path.startswith(MODERN_OR_TEST_PREFIXES)


def is_character_or_monster_decl(decl_name: str, spec_stem: str = "") -> bool:
    """Strict Character / Monster / Corpse / Gib check (neon1_materials_census.md §4.7).
    ALWAYS forces dielectric (G = 0), even if the .mtr declares `metal` or `ricochet`."""
    dn = decl_name.lower()
    st = spec_stem.lower()
    if dn in CHAR_MONSTER_EXACT_DECLS:
        return True
    if dn.startswith(CHAR_MONSTER_PREFIXES) or st.startswith(CHAR_MONSTER_PREFIXES):
        return True
    if dn.startswith("models/seneca/") and any(h in dn for h in SENECA_CHAR_HINTS):
        return True
    if st.startswith("models/seneca/") and any(h in st for h in SENECA_CHAR_HINTS):
        return True
    return False


def is_metallic_decl(decl: Optional[MtrDecl], spec_stem: str, metallic_mode: str = "auto") -> bool:
    """Def D metallic classification + strict Character/Monster dielectric override.

    Priority order:
      0. metallic_mode == "none" (--no-metallic) -> False
      1. Character / Monster / Corpse / Gib -> ALWAYS False (even with `metal`/`ricochet`)
      2. Explicit non-metal surftypes (stone/flesh/wood/cardboard/plastic/glass/liquid) -> False
      3. Hell / cave / rock / dirt / flesh / organic / decal paths (decl or spec_stem) -> False
      4. Modern/test paths -> False
      5. Explicit `metal` or `ricochet` keyword -> True
      6. SURFTYPE_NONE on UAC / industrial / weapon / item / mapobject paths -> True
      7. Otherwise -> False
    """
    if metallic_mode == "none" or decl is None:
        return False
    dn = decl.name
    st = spec_stem.lower()
    # 1. Strict Character / Monster / Corpse override
    if is_character_or_monster_decl(dn, st):
        return False
    # 2. Explicit non-metal surftypes
    if decl.top_keywords & NON_METAL_SURFTYPES:
        return False
    # 3. Strict non-metal organic / hell / cave / rock / dirt / decal paths
    if dn in NON_METAL_EXACT_DECLS or dn.startswith(NON_METAL_PATH_PREFIXES) or st.startswith(NON_METAL_PATH_PREFIXES):
        return False
    # 4. Modern/test paths
    if is_modern_or_test_path(dn) or is_modern_or_test_path(st):
        return False
    # 5. Explicit `metal` or `ricochet` keyword
    if decl.top_keywords & METAL_SURFTYPES:
        return True
    # 6. SURFTYPE_NONE on UAC / industrial / weapon / item / mapobject paths
    if not decl.surftypes:
        if dn.startswith(UAC_INDUSTRIAL_METAL_PREFIXES) or st.startswith(UAC_INDUSTRIAL_METAL_PREFIXES):
            return True
    return False


def is_translucent_same_as_diffuse_decal(decl: Optional[MtrDecl], spec_stem: str) -> bool:
    """True strictly for translucent `DECAL_MACRO` spectrum or additive black-background decals
    whose specularmap matches diffusemap / additive map (e.g. the 12 spectrum rune decals).
    Emits `rmaomap _defaultRmao` instead of a dielectric `*_rmao.png` (no F0=0.04 gray box!),
    while leaving non-rune translucent decals & webs (`urine_stain`, `glass_on_floor`, `pj_web`,
    `web1/2/4`, `web1nonsolid`) with their authored sheen."""
    if decl is None or not decl.has_translucent or decl.has_alphatest or decl.has_glass_kw:
        return False
    if not decl.has_decal_macro:
        return False
    if is_glass_repack_candidate(decl):
        return False
    # Case 1: spectrum DECAL_MACRO with specularmap == diffusemap
    if decl.has_spectrum and spec_stem in decl.diffuse_stems:
        return True
    # Case 2: additive black-background DECAL_MACRO with blend-add stage matching spec_stem
    for st in decl.stages:
        if st.blend == "add" and st.map_op and not st.map_op.is_program and not st.map_op.bad_token and st.map_op.img:
            if normalize_image(st.map_op.img)[0] == spec_stem:
                return True
    return False


def is_rune_blackfloor_candidate_decl(decl: MtrDecl) -> List[str]:
    """Return diffuse / additive texture stems on translucent DECAL_MACRO / spectrum rune decals
    that suffer from YCoCg black-floor lift or edge glow bleed."""
    if not decl.has_translucent or decl.has_alphatest or not decl.has_decal_macro:
        return []
    if is_modern_or_test_path(decl.name):
        return []
    # Skip multiplicative filter decals (dirty_frame, blood_drip1, splat*) whose bg is white/colored
    for st in decl.stages:
        if st.blend == "filter":
            return []
        if st.blend_custom in (("gl_dst_color", "gl_zero"), ("gl_zero", "gl_one_minus_src_color"),
                               ("gl_dst_color", "gl_src_color")):
            return []
    stems: List[str] = []
    if decl.has_spectrum:
        for mr in decl.diffuse_refs:
            if not mr.operand.is_program and not mr.operand.bad_token and mr.operand.img:
                s = normalize_image(mr.operand.img)[0]
                if not s.startswith("_"):
                    stems.append(s)
    for st in decl.stages:
        if st.blend == "add" and st.map_op and not st.map_op.is_program and not st.map_op.bad_token and st.map_op.img:
            s = normalize_image(st.map_op.img)[0]
            if not s.startswith("_") and (s.startswith(("textures/decals/", "textures/hell/"))
                                          or decl.name.startswith(("textures/decals/", "textures/hell/"))):
                stems.append(s)
    return stems


def is_glass_repack_candidate(decl: MtrDecl) -> bool:
    """True for eligible legacy translucent glass/window materials for `--repack-glass`.

    Includes:
      * Translucent materials with `glass` keyword OR `textures/glass/*` / `textures/d3exglass/*`
      * Translucent window/glass materials (path contains `glass`/`window`) with legacy
        `texgen reflect`, `maskcolor + makealpha`, or `blend filter` + `specularmap`
    Excludes:
      * Already-marked glass-v2 decls (P1-4 idempotency)
      * Decls whose reflect stage specifies a custom art-directed cubemap other than
        `env/gen2` or `env/bland` (P2-13, e.g. `redskyglass` `env/desert2`, `techglassadd`
        `env/sk7`, `hell/crystal1` `env/reactor`, etc.)
      * Materials using `ppr` or `program refract` / `transmission`
      * Pure warp/heatHaze-only materials with NO reflection, NO maskcolor, NO filter, NO spec
      * Modern PBR/test materials, decals, GUIs, lights, characters/monsters/viewmodels, opaque frames
    """
    if decl.dtype != "material" or not decl.has_translucent:
        return False
    if decl.has_glass_marker:
        return False
    if decl.has_ppr or decl.has_refract or decl.has_decal_macro or decl.has_alphatest:
        return False
    dn = decl.name
    if is_modern_or_test_path(dn):
        return False
    if dn.startswith(("gui/", "guis/", "lights/", "textures/decals/", "textures/decals2/",
                      "models/monsters/", "models/characters/", "models/viewmodels/",
                      "textures/particles/", "models/particles/")):
        return False
    if dn in ("keypadglass",):
        return False

    # P2-13: preserve art-directed custom cubemaps (anything other than generic env/gen2 or env/bland)
    for st in decl.stages:
        if st.texgen == "reflect" and st.cubemap:
            cm = norm_key(st.cubemap)
            if cm not in GLASS_GENERIC_CUBEMAPS:
                return False

    has_reflect = any(st.texgen == "reflect" for st in decl.stages)
    has_reflect2 = any(st.texgen == "reflect2" for st in decl.stages)
    has_maskcolor = any(st.has_maskcolor for st in decl.stages)
    has_filter = any(st.blend == "filter" for st in decl.stages)
    has_spec = len(decl.spec_refs) > 0
    has_legacy_spec = any(
        not r.rmao_keyword and not r.bad_token and not r.is_program
        and r.img is not None and not is_already_rmao_stem(normalize_image(r.img)[0])
        for r in decl.spec_refs
    )
    has_heathaze = any("heathaze" in (st.program or "") for st in decl.stages)

    # Already-upgraded reflect2-only glass with no maskcolor and no legacy spec -> skip
    if has_reflect2 and not has_reflect and not has_maskcolor and not has_legacy_spec:
        return False

    # Pure distortion/heatHaze-only glass with no reflections, no grime, no spec -> skip
    if has_heathaze and not has_reflect and not has_maskcolor and not has_filter and not has_spec:
        return False

    if decl.has_glass_kw or dn.startswith(("textures/glass/", "textures/d3exglass/")):
        # Skip pure unlit additive/diffuse-only glass strips that have no reflection, no maskcolor,
        # no filter, and no specular (e.g. add_glass1..3, floorglass, bglass01/02)
        if not has_reflect and not has_maskcolor and not has_filter and not has_spec:
            return False
        return True

    # Path-named translucent glass/window materials (e.g. mc_medglass, base_door/*glass*, act1glass3_dirt)
    if "glass" in dn or "window" in dn:
        if has_reflect or has_maskcolor or (has_filter and has_spec):
            return True
    return False


def classify_ref(r: SpecRef, decl: Optional[MtrDecl] = None) -> str:
    if r.bad_token or r.img is None:
        return "bad_token"
    if r.is_program:
        return "image_program"
    if r.rmao_keyword:
        return "rmao_keyword"
    stem, _ = normalize_image(r.img)
    if stem.startswith("_"):
        if stem == "_black":
            return "intrinsic_black"
        if stem == "_white":
            return "intrinsic_white"
        if stem in INTRINSIC_KEEP:
            return "intrinsic_keep"
        return "intrinsic_unknown"
    if is_already_rmao_stem(stem):
        return "already_rmao"
    if is_translucent_same_as_diffuse_decal(decl, stem):
        return "translucent_same_as_diffuse"
    return "convert"


def assign_targets(stems: Sequence[str]) -> Tuple[Dict[str, str], List[dict]]:
    """stem -> target stem ( no extension ). Returns ( mapping, collision_report )."""
    sset = set(stems)
    mapping: Dict[str, str] = {}
    for s in sorted(sset):
        if s.endswith("_s") and len(s.rsplit("/", 1)[-1]) > 2:
            mapping[s] = s[:-2] + "_rmao"
        elif (s + "_s") in sset:
            mapping[s] = s + "_spec_rmao"  # senetemp.mtr: dm_laser vs dm_laser_s
        else:
            mapping[s] = s + "_rmao"
    resolved: List[dict] = []
    # deterministic second pass for anything that still collides ( e.g. foo, foo_s, foo_spec )
    for _ in range(8):
        by_target: Dict[str, List[str]] = {}
        for s, t in mapping.items():
            by_target.setdefault(t, []).append(s)
        clashes = {t: sorted(v) for t, v in by_target.items() if len(v) > 1}
        if not clashes:
            break
        for t, srcs in sorted(clashes.items()):
            keep = sorted(srcs, key=lambda s: (not s.endswith("_s"), s))[0]
            n = 2
            for s in srcs:
                if s == keep:
                    continue
                taken = set(mapping.values())
                while True:
                    cand = "%s_spec%d_rmao" % (s, n)
                    n += 1
                    if cand not in taken:
                        break
                resolved.append({"target": t, "kept": keep, "moved": s, "new_target": cand})
                mapping[s] = cand
    final: Dict[str, List[str]] = {}
    for s, t in mapping.items():
        final.setdefault(t, []).append(s)
    remaining = [{"target": t, "sources": v} for t, v in final.items() if len(v) > 1]
    if remaining:
        raise RuntimeError("unresolvable target collisions: %r" % remaining[:5])
    return mapping, resolved


def assign_targets_with_metal_split(
    keys: Sequence[Tuple[str, bool]],
) -> Tuple[Dict[Tuple[str, bool], str], List[dict], List[dict]]:
    """Assign target stems for `(source_stem, is_metal)` pairs.

    If a `source_stem` appears in BOTH metallic and dielectric/character decls:
      * `(stem, False)` keeps the standard dielectric target `<base>_rmao`
      * `(stem, True)`  gets `<base>_metal_rmao`
    Returns `(mapping, collision_renames, metal_splits)`.
    """
    unique_stems = sorted({s for s, _ in keys})
    base_map, collision_renames = assign_targets(unique_stems)
    modes_by_stem: Dict[str, Set[bool]] = {}
    for s, m in keys:
        modes_by_stem.setdefault(s, set()).add(bool(m))

    mapping: Dict[Tuple[str, bool], str] = {}
    metal_splits: List[dict] = []
    taken: Set[str] = set()

    # First place non-split and dielectric targets
    for s in unique_stems:
        modes = modes_by_stem[s]
        bt = base_map[s]
        if len(modes) == 1:
            m = next(iter(modes))
            mapping[(s, m)] = bt
            taken.add(bt)
        else:
            mapping[(s, False)] = bt
            taken.add(bt)

    # Now place metallic half of split stems -> <prefix>_metal_rmao
    for s in unique_stems:
        modes = modes_by_stem[s]
        if len(modes) < 2:
            continue
        bt = base_map[s]
        prefix = bt[:-5] if bt.endswith("_rmao") else bt
        cand = prefix + "_metal_rmao"
        n = 2
        while cand in taken:
            cand = "%s_metal%d_rmao" % (prefix, n)
            n += 1
        mapping[(s, True)] = cand
        taken.add(cand)
        metal_splits.append({"source_stem": s, "dielectric_target": bt + ".png", "metal_target": cand + ".png"})

    return mapping, collision_renames, metal_splits


def baked_bump_target_stem(prog_key: str) -> str:
    """Deterministic, collision-free standalone normal target stem for a prebaked bump program."""
    h = hashlib.sha1(prog_key.encode("utf-8")).hexdigest()[:8]
    # Pick a clean readable leaf name from the first path segment
    parts = [p for p in prog_key.split("/") if p and p not in ("addnormals", "heightmap", "invertcolor")]
    leaf = "bump"
    for p in parts:
        if not re.match(r"^[+-]?(?:\d+\.?\d*|\.\d+)$", p):
            leaf = p
            if leaf.endswith(("_local", "_h", "_bmp", "_b", "_d")):
                break
    leaf = re.sub(r"[^a-z0-9_]+", "_", leaf.lower()).strip("_")[:48] or "bump"
    if not leaf.endswith("_local"):
        leaf += "_local"
    return "%s/%s_%s" % (BAKED_BUMP_DIR, leaf, h)


@dataclass
class MtrDoc:
    key: str               # lower relpath ( materials/foo.mtr )
    rel: str               # relpath as on disk / in archive ( original case )
    origin: str            # display path
    raw: bytes
    text: str
    refs: List[SpecRef] = field(default_factory=list)
    warnings: List[str] = field(default_factory=list)
    packed: bool = False
    decls: List[MtrDecl] = field(default_factory=list)


def load_mtr_docs(vfs: VFS, scan_roots: Sequence[int], include_packed: bool) -> List[MtrDoc]:
    """effective materials/*.mtr set for the given roots; the first root shadows the rest"""
    docs = []
    for key in sorted(vfs.mtrs):
        entries = [e for e in vfs.mtrs[key] if e[0] in scan_roots]
        if not entries:
            continue
        entries.sort(key=lambda e: (scan_roots.index(e[0]), 0 if e[1][0] == "loose" else 1))
        ri, desc, display = entries[0]
        if desc[0] != "loose" and not include_packed:
            continue
        raw = read_source(desc)
        if desc[0] == "loose":
            rel = os.path.relpath(desc[1], vfs.roots[ri]).replace(os.sep, "/")
        else:
            rel = key  # packed names are already lowercase / forward slashes
        text = raw.decode("latin-1")
        decls, refs, warns = parse_mtr_full(text)
        docs.append(MtrDoc(
            key, rel, display if desc[0] != "loose" else desc[1], raw, text, refs, warns,
            packed=desc[0] != "loose", decls=decls,
        ))
    return docs


def find_pk4_override_mtrs(vfs: VFS, scan_roots: Sequence[int],
                           mtr_out: Sequence[Tuple[MtrDoc, bytes, int]],
                           in_place: bool = False) -> List[dict]:
    """Find higher-priority .pk4 materials/_*.mtr overrides whose decls would otherwise be
    shadowed across VFS layers by emitted .mtr files sorting after them."""
    if not mtr_out or not scan_roots:
        return []
    scan_set = set(scan_roots)
    emitted_keys = {d.key for d, _, _ in mtr_out}
    emitted_decls = [(d.key, d.rel, parse_mtr_decls(d.text)) for d, _, _ in mtr_out]
    overrides: List[dict] = []
    for key in sorted(vfs.mtrs):
        if not key.startswith("materials/_") or key in emitted_keys:
            continue
        entries = vfs.mtrs[key]
        if not any(e[0] in scan_set and e[1][0] in ("pk4", "smf") for e in entries):
            continue
        ordered = sorted(entries, key=lambda e: (e[0], 0 if e[1][0] == "loose" else 1))
        ri, desc, display = ordered[0]
        if in_place and ri == 0 and desc[0] == "loose":
            continue
        raw = read_source(desc)
        ov_decls = parse_mtr_decls(raw.decode("latin-1"))
        if not ov_decls:
            continue
        overlap_decls = set()
        conflicting_keys = []
        conflicting_rels = []
        for em_key, em_rel, em_decls in emitted_decls:
            if key < em_key:
                common = ov_decls & em_decls
                if common:
                    overlap_decls |= common
                    conflicting_keys.append(em_key)
                    conflicting_rels.append(em_rel)
        if not overlap_decls:
            continue
        if desc[0] == "loose":
            rel = os.path.relpath(desc[1], vfs.roots[ri]).replace(os.sep, "/")
            origin = desc[1]
        elif desc[0] == "pk4":
            rel = desc[2].replace("\\", "/")
            while rel.startswith("./"):
                rel = rel[2:]
            rel = rel.lstrip("/")
            origin = display
        else:
            rel = key
            origin = display
        overrides.append({
            "key": key,
            "rel": rel,
            "origin": origin,
            "raw": raw,
            "overridden_decls": sorted(
                ("%s:%s" % (dt, dn)) if dt != "material" else dn for dt, dn in overlap_decls
            ),
            "conflicting_keys": conflicting_keys,
            "conflicting_mtrs": sorted(conflicting_rels),
        })
    return overrides


# ========================================================================================
# 6. symlink-safe writer
# ========================================================================================
class RefusedError(Exception):
    pass


def _lstat(p: str):
    try:
        return os.lstat(p)
    except FileNotFoundError:
        return None


def materialize_dir_symlink(p: str, actions: List[dict], dry_run: bool) -> None:
    """replace the directory symlink p ( -> T ) with a real dir of child symlinks to T/<entry>;
    T itself is never written"""
    target = os.path.realpath(p)
    if not os.path.isdir(target):
        raise RefusedError("cannot materialize %s: link target %s is not a directory" % (p, target))
    entries = sorted(os.listdir(target))
    actions.append({"action": "materialize_dir", "path": p, "link_target": target, "children": len(entries)})
    if dry_run:
        return
    os.unlink(p)
    os.mkdir(p)
    for e in entries:
        os.symlink(os.path.join(target, e), os.path.join(p, e))


class SafeWriter:
    """every write lands under root; no path component under root and no target may be a symlink
    ( unless materialize, which turns symlinked dirs into real dirs of child links and unlinks
    symlinked targets ), so the trees an overlay links to are never mutated"""

    def __init__(self, root: str, materialize: bool, dry_run: bool):
        self.root = os.path.abspath(root)
        self.materialize = materialize
        self.dry_run = dry_run
        self.actions: List[dict] = []
        self._dir_cache: Dict[str, str] = {}
        self._planned_dirs: set = set()
        if os.path.islink(self.root):
            raise RefusedError("output root %s is itself a symlink (-> %s); refusing to write through it"
                               % (self.root, os.path.realpath(self.root)))
        if os.path.exists(self.root) and not os.path.isdir(self.root):
            raise RefusedError("output root %s is not a directory" % self.root)

    def _resolve_component(self, cur: str, comp: str) -> str:
        p = os.path.join(cur, comp)
        if _lstat(p) is None and os.path.isdir(cur):
            low = comp.lower()
            try:
                for e in sorted(os.listdir(cur)):
                    if e.lower() == low and os.path.isdir(os.path.join(cur, e)):
                        return os.path.join(cur, e)
            except OSError:
                pass
        return p

    def prepare_dir(self, rel_dir: str) -> str:
        if rel_dir in self._dir_cache:
            return self._dir_cache[rel_dir]
        cur = self.root
        if _lstat(cur) is None:
            self.actions.append({"action": "mkdir", "path": cur})
            if not self.dry_run:
                os.makedirs(cur, exist_ok=True)
        for comp in [c for c in rel_dir.split("/") if c]:
            if comp in (".", ".."):
                raise RefusedError("illegal path component in %r" % rel_dir)
            p = self._resolve_component(cur, comp)
            if p in self._planned_dirs:
                cur = p
                continue
            st = _lstat(p)
            if st is None:
                self.actions.append({"action": "mkdir", "path": p})
                if self.dry_run:
                    self._planned_dirs.add(p)
                else:
                    os.mkdir(p)
            elif stat.S_ISLNK(st.st_mode):
                if self.materialize:
                    materialize_dir_symlink(p, self.actions, self.dry_run)
                    if self.dry_run:
                        self._planned_dirs.add(p)
                else:
                    raise RefusedError("%s is a symlink (-> %s); writing through it would mutate the link target. "
                                       "Pass --materialize-overlay to replace it with a real directory of child "
                                       "symlinks." % (p, os.path.realpath(p)))
            elif not stat.S_ISDIR(st.st_mode):
                raise RefusedError("%s exists and is not a directory" % p)
            cur = p
        self._dir_cache[rel_dir] = cur
        return cur

    def prepare_file(self, rel_path: str) -> str:
        rel_dir, fn = rel_path.rsplit("/", 1) if "/" in rel_path else ("", rel_path)
        d = self.prepare_dir(rel_dir)
        p = os.path.join(d, fn)
        st = _lstat(p)
        if st is not None:
            if stat.S_ISLNK(st.st_mode):
                if self.materialize:
                    self.actions.append({"action": "unlink_symlink", "path": p, "link_target": os.path.realpath(p)})
                    if not self.dry_run:
                        os.unlink(p)
                else:
                    raise RefusedError("target %s is a symlink (-> %s); refusing to write through it. Pass "
                                       "--materialize-overlay to unlink it and write a real file."
                                       % (p, os.path.realpath(p)))
            elif not stat.S_ISREG(st.st_mode):
                raise RefusedError("target %s exists and is not a regular file" % p)
        return p


def assert_no_symlink_chain(root: str, path: str) -> None:
    root = os.path.abspath(root)
    rel = os.path.relpath(path, root)
    if rel.startswith(".."):
        raise RefusedError("%s escapes the output root %s" % (path, root))
    if os.path.islink(root):
        raise RefusedError("output root %s became a symlink" % root)
    cur = root
    for comp in rel.split(os.sep):
        cur = os.path.join(cur, comp)
        if os.path.islink(cur):
            raise RefusedError("%s is a symlink at write time" % cur)


def write_file_nofollow(root: str, path: str, data: bytes, mode: int = 0o644) -> None:
    assert_no_symlink_chain(root, os.path.dirname(path))
    st = _lstat(path)
    if st is not None and stat.S_ISLNK(st.st_mode):
        raise RefusedError("target %s is a symlink at write time" % path)
    d = os.path.dirname(path)
    tmp = os.path.join(d, ".%s.tmp.%d.%d" % (os.path.basename(path), os.getpid(), time.monotonic_ns() % 1000000007))
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_NOFOLLOW", 0) | getattr(os, "O_BINARY", 0)
    fd = os.open(tmp, flags, mode)
    try:
        with os.fdopen(fd, "wb") as fh:
            fh.write(data)
        os.replace(tmp, path)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


# ========================================================================================
# 7. image encoders & unified multiprocessing worker
# ========================================================================================
def encode_png(arr: "np.ndarray", compress_level: int = 3, tool_tag: Optional[str] = None) -> bytes:
    bio = io.BytesIO()
    mode = "RGBA" if (arr.ndim == 3 and arr.shape[2] == 4) else "RGB"
    save_kwargs: dict = {"format": "PNG", "optimize": False, "compress_level": compress_level}
    if tool_tag:
        meta = PngImagePlugin.PngInfo()
        meta.add_text(PNG_META_KEY, tool_tag)
        save_kwargs["pnginfo"] = meta
    Image.fromarray(arr, mode).save(bio, **save_kwargs)
    return bio.getvalue()


def encode_tga(arr: "np.ndarray") -> bytes:
    """Encode uncompressed 24-bit RGB or 32-bit RGBA TGA (for .tga-shadowed stems)."""
    bio = io.BytesIO()
    mode = "RGBA" if (arr.ndim == 3 and arr.shape[2] == 4) else "RGB"
    Image.fromarray(arr, mode).save(bio, format="TGA", compression=None)
    return bio.getvalue()


def _encode_image(
    arr: "np.ndarray",
    use_tga: bool,
    compress_level: int = 3,
    tool_tag: Optional[str] = None,
) -> bytes:
    return encode_tga(arr) if use_tga else encode_png(arr, compress_level=compress_level, tool_tag=tool_tag)


def _decode_job_source(desc: tuple, ext: str) -> Tuple["np.ndarray", str]:
    data = read_source(desc)
    return decode_image_bytes(data, ext)


def convert_job(job: dict) -> dict:
    """Unified worker for spec_rmao, rune_decal, glass_rmao, diffuse, normal jobs."""
    kind = job.get("kind", "spec_rmao")
    res = {"target": job["target"], "kind": kind, "ok": False}
    compress_level = int(job.get("compress_level", 3))
    use_tga = bool(job.get("use_tga", False))
    try:
        if kind == "spec_rmao":
            if job.get("solid") is not None:
                rgb = np.full((8, 8, 4), 255, np.uint8)
                rgb[..., :3] = np.array(job["solid"], np.uint8)
                desc = "solid %r" % (tuple(job["solid"]),)
            else:
                rgb, desc = _decode_job_source(job["desc"], job["ext"])
            is_metal = bool(job.get("is_metal", False))
            roughness_curve = str(job.get("roughness_curve", DEFAULT_ROUGHNESS_CURVE))
            tool_tag = ("spec_rmao:metal:" if is_metal else "spec_rmao:dielectric:") + roughness_curve
            rmao = spec_to_rmao(rgb, is_metal=is_metal, roughness_curve=roughness_curve)
            res.update(
                decoded=desc,
                width=int(rmao.shape[1]),
                height=int(rmao.shape[0]),
                is_metal=is_metal,
                roughness_curve=roughness_curve,
                tool_tag=tool_tag,
                mean_roughness=round(float(rmao[..., 0].mean()) / 255.0, 4),
                mean_metallic=round(float(rmao[..., 1].mean()) / 255.0, 4),
                metallic_fraction=round(float((rmao[..., 1] >= 128).mean()), 4),
            )
            if job["write"]:
                write_file_nofollow(
                    job["out_root"], job["out_path"],
                    _encode_image(rmao, use_tga, compress_level, tool_tag=tool_tag),
                )
                res["written"] = job["out_path"]

        elif kind == "rune_decal":
            rgba, desc = _decode_job_source(job["desc"], job["ext"])
            # Sanity guard: only apply black-floor + border taper if border is genuinely dark
            h, w = rgba.shape[:2]
            bmask = np.zeros((h, w), dtype=bool)
            bw = min(2, h, w)
            bmask[:bw, :] = True
            bmask[-bw:, :] = True
            bmask[:, :bw] = True
            bmask[:, -bw:] = True
            brgb = rgba[bmask, :3].astype(np.float64) / 255.0
            blum = 0.299 * brgb[:, 0] + 0.587 * brgb[:, 1] + 0.114 * brgb[:, 2]
            if float(np.median(blum)) <= 0.20:
                fixed = fix_rune_decal_rgba(rgba, black_floor=6, border_px=2)
                applied = True
            else:
                fixed = rgba
                applied = False
            has_alpha = bool(int(fixed[..., 3].min()) < 255)
            out_arr = fixed if has_alpha else fixed[..., :3]
            res.update(
                decoded=desc, width=w, height=h, black_floor_applied=applied,
                has_alpha=has_alpha, tool_tag="rune_decal",
            )
            if job["write"]:
                write_file_nofollow(
                    job["out_root"], job["out_path"],
                    _encode_image(out_arr, use_tga, compress_level, tool_tag="rune_decal"),
                )
                res["written"] = job["out_path"]

        elif kind == "glass_rmao":
            base_px = None
            ma_px = None
            flt_px = None
            descs = []
            if job.get("base_desc") is not None:
                base_px, d = _decode_job_source(job["base_desc"], job["base_ext"])
                descs.append("base=" + d)
            if job.get("makealpha_desc") is not None:
                ma_px, d = _decode_job_source(job["makealpha_desc"], job["makealpha_ext"])
                if job.get("makealpha_mode") == "compute_from_rgb":
                    # Image_program.cpp:724-744 makealpha: alpha = average of RGB
                    avg = np.floor((ma_px[..., 0].astype(np.float64) + ma_px[..., 1].astype(np.float64)
                                    + ma_px[..., 2].astype(np.float64)) / 3.0 + 0.5).astype(np.uint8)
                    ma_px = ma_px.copy()
                    ma_px[..., 3] = avg
                descs.append("makealpha=" + d)
            if job.get("filter_desc") is not None:
                flt_px, d = _decode_job_source(job["filter_desc"], job["filter_ext"])
                descs.append("filter=" + d)
            rmao = build_glass_rmao(
                base_spec_rgba=base_px,
                makealpha_rgba=ma_px,
                filter_rgba=flt_px,
                filter_is_alpha_grime=job.get("filter_is_alpha_grime"),
                default_base_spec=float(job.get("default_base_spec", GLASS_DEFAULT_BASE_SPEC)),
            )
            res.update(
                decoded="; ".join(descs) if descs else "clean glass default",
                width=int(rmao.shape[1]),
                height=int(rmao.shape[0]),
                tool_tag="glass_rmao",
                min_roughness=round(float(rmao[..., 0].min()) / 255.0, 4),
                mean_roughness=round(float(rmao[..., 0].mean()) / 255.0, 4),
                max_roughness=round(float(rmao[..., 0].max()) / 255.0, 4),
            )
            if job["write"]:
                write_file_nofollow(
                    job["out_root"], job["out_path"],
                    _encode_image(rmao, use_tga, compress_level, tool_tag="glass_rmao"),
                )
                res["written"] = job["out_path"]

        elif kind == "diffuse":
            rgba, desc = _decode_job_source(job["desc"], job["ext"])
            alpha_recovered = None
            if job.get("alpha_desc") is not None:
                a_px, _ = _decode_job_source(job["alpha_desc"], ".bimage")
                a_ch = a_px[..., 3]
                if job.get("alpha_kind") == "coverage_1000" or (int(a_ch.min()) < 255 and int(a_ch.max()) > 0):
                    a_ch = _resize_u8_2d(a_ch, rgba.shape[0], rgba.shape[1])
                    rgba = rgba.copy()
                    rgba[..., 3] = a_ch
                    alpha_recovered = job.get("alpha_kind")
            out_arr, has_alpha = unsharp_mask_diffuse(
                rgba,
                amount=float(job.get("usm_amount", 0.15)),
                sigma=float(job.get("sigma", 1.0)),
            )
            res.update(
                decoded=desc,
                width=int(out_arr.shape[1]),
                height=int(out_arr.shape[0]),
                has_alpha=has_alpha,
                alpha_recovered=alpha_recovered,
                use_tga=use_tga,
                tool_tag="diffuse",
            )
            if job["write"]:
                write_file_nofollow(
                    job["out_root"], job["out_path"],
                    _encode_image(out_arr, use_tga, compress_level, tool_tag="diffuse"),
                )
                res["written"] = job["out_path"]

        elif kind == "normal":
            rgba, desc = _decode_job_source(job["desc"], job["ext"])
            out_rgb = enhance_normal_map(
                rgba,
                usm_amount=float(job.get("usm_amount", 0.15)),
                depth_scale=float(job.get("depth_scale", 1.15)),
                sigma=float(job.get("sigma", 1.0)),
                min_nz=NORMAL_MIN_NZ,
            )
            res.update(
                decoded=desc,
                width=int(out_rgb.shape[1]),
                height=int(out_rgb.shape[0]),
                use_tga=use_tga,
                tool_tag="normal",
            )
            if job["write"]:
                write_file_nofollow(
                    job["out_root"], job["out_path"],
                    _encode_image(out_rgb, use_tga, compress_level, tool_tag="normal"),
                )
                res["written"] = job["out_path"]

        else:
            raise ValueError("unknown job kind %r" % (kind,))
        res["ok"] = True
    except Exception as e:  # noqa: BLE001
        res["error"] = "%s: %s" % (type(e).__name__, e)
    return res


# ========================================================================================
# 8. glass planner + surgical .mtr edit builder + driver
# ========================================================================================
def ref_location(doc: MtrDoc, r: SpecRef) -> dict:
    return {"mtr": doc.rel, "line": r.line, "form": r.form, "keyword": r.keyword, "image": r.img}


def _detect_line_ending(text: str) -> str:
    return "\r\n" if "\r\n" in text else "\n"


def _format_open_insert(text: str, open_pos: int, nl: str, lines: Sequence[str]) -> str:
    if not lines:
        return ""
    nxt = text[open_pos + 1:open_pos + 2]
    suffix = "" if nxt in ("\r", "\n") else nl
    return "".join(nl + "\t" + ln for ln in lines) + suffix


def _build_reflect2_stage(
    if_clause: Optional[str],
    nl: str,
    vertex_color_kw: Optional[str] = None,
    colored: bool = False,
) -> str:
    lines = ["{"]
    if if_clause:
        lines.append("\t\t" + if_clause)
    lines.append("\t\tblend gl_one, gl_one_minus_src_alpha")
    lines.append("\t\tmap _white")
    lines.append("\t\ttexgen reflect2")
    if vertex_color_kw:
        lines.append("\t\t" + vertex_color_kw)
    if colored:
        lines.append("\t\tcolored")
    lines.append("\t}")
    return nl.join(lines)


def _build_interaction_stage(
    blend_kw: str,
    img_path: str,
    nl: str,
    vertex_color_kw: Optional[str] = None,
) -> str:
    lines = [
        "{",
        "\t\tblend " + blend_kw,
        "\t\tmap " + img_path,
    ]
    if vertex_color_kw:
        lines.append("\t\t" + vertex_color_kw)
    lines.append("\t}")
    return nl.join(lines)


def _glass_decl_has_unresolved_spec(decl: MtrDecl, vfs: VFS) -> bool:
    """True if `decl` authors a non-intrinsic, non-RMAO specularmap whose image cannot be resolved.
    P2-13: never overwrite authored unresolved specular paths (e.g. sopanel2b_ice, crystal1_s,
    monglass1, techdoor_glass1_s, beaker_s) with glass_clean_rmao."""
    for r in decl.spec_refs:
        if not r.bad_token and not r.is_program and r.img:
            st, ext = normalize_image(r.img)
            if not st.startswith("_") and not is_already_rmao_stem(st):
                if vfs.resolve(st, ext or ".tga") is None:
                    return True
    return False


def _plan_glass_decl(
    decl: MtrDecl,
) -> Optional[dict]:
    """Plan non-destructive `glass` / `ssr` keyword additions for one eligible translucent glass decl.

    Leaves ALL retail alpha, maskcolor, makealpha, blend gl_dst_alpha/gl_one, Parm0..2, vertexColor,
    blend filter, heatHaze*, and mirror stages 100% intact, and emits zero glass RMAO images.
    """
    has_reflect = any(st.texgen == "reflect" for st in decl.stages)
    has_reflect2 = any(st.texgen == "reflect2" for st in decl.stages)
    if not has_reflect and not has_reflect2:
        return None
    kw_adds: List[str] = []
    if not decl.has_glass_kw:
        kw_adds.append("glass")
    if not decl.has_ssr and not decl.has_ppr and not decl.has_refract:
        kw_adds.append("ssr")
    if not kw_adds:
        return None
    return {
        "decl": decl,
        "has_reflect": has_reflect,
        "has_reflect2": has_reflect2,
        "kw_adds": kw_adds,
    }


def _span_with_closing_quote(text: str, span: Tuple[int, int]) -> Tuple[int, int]:
    s, e = span
    if s > 0 and text[s - 1:s] == '"' and text[e:e + 1] == '"':
        return s - 1, e + 1
    return s, e


def _collect_doc_edits(
    d: MtrDoc,
    repack_spec: bool,
    repack_glass: bool,
    repack_dn: bool,
    metallic_mode: str,
    spec_key_to_path: Dict[Tuple[str, bool], str],
    glass_plans_by_decl: Dict[int, dict],
    baked_bump_paths: Dict[str, str],
    failed_targets: Set[str],
    white_has_metal: bool,
) -> List[Tuple[int, int, str]]:
    """Build non-overlapping surgical edits for one MtrDoc across all enabled passes."""
    edits: List[Tuple[int, int, str]] = []
    removed_stage_spans: List[Tuple[int, int]] = []
    decl_open_inserts: Dict[int, List[str]] = {}
    decl_added_markers: Dict[int, Set[str]] = {}
    nl = _detect_line_ending(d.text)

    # 1. Glass edits (when --repack-glass is active): ONLY ensure top-level `glass` + `ssr`,
    # preserving ALL retail alpha, maskcolor, makealpha, blend gl_dst_alpha/gl_one, Parm0..2,
    # vertexColor, blend filter, heatHaze*, and mirror stages 100% intact.
    if repack_glass:
        for decl_idx, gplan in sorted(glass_plans_by_decl.items()):
            decl = d.decls[decl_idx]
            if decl.has_glass_marker:
                continue
            kw_adds = gplan.get("kw_adds") or []
            if kw_adds:
                decl_open_inserts.setdefault(decl_idx, []).extend(kw_adds)
            decl_added_markers.setdefault(decl_idx, set()).add(MARKER_GLASS)

    # 2. Specular -> RMAO edits (for decls not already marked spec-v2)
    if repack_spec:
        for r in d.refs:
            decl = d.decls[r.decl_index] if 0 <= r.decl_index < len(d.decls) else None
            if decl is not None and decl.has_spec_marker:
                continue
            c = classify_ref(r, decl)
            new_kw = None
            new_img = None
            if c == "convert":
                stem, _ = normalize_image(r.img)
                is_m = is_metallic_decl(decl, stem, metallic_mode)
                p = spec_key_to_path.get((stem, is_m))
                if p is None or p in failed_targets:
                    continue
                new_img = p
            elif c in ("intrinsic_black", "translucent_same_as_diffuse"):
                new_img = "_defaultRmao"
            elif c == "intrinsic_white":
                is_m = is_metallic_decl(decl, "_white", metallic_mode)
                wp = (WHITE_METAL_TARGET_STEM if (is_m and white_has_metal) else WHITE_TARGET_STEM) + ".png"
                if wp in failed_targets:
                    continue
                new_img = wp
            elif c not in ("intrinsic_keep", "already_rmao"):
                continue
            low = r.keyword.lower()
            if r.form == "stage":
                new_kw = "rmaomap" if low == BLEND_SPEC_LEGACY else None
            else:
                new_kw = LEGACY_SHORTHAND.get(low)
            did_edit = False
            if new_kw is not None:
                edits.append((r.kw_span[0], r.kw_span[1], new_kw))
                did_edit = True
            if new_img is not None and r.img_span is not None:
                edits.append((r.img_span[0], r.img_span[1], new_img))
                did_edit = True
            if did_edit and decl is not None:
                decl_added_markers.setdefault(decl.index, set()).add(MARKER_SPEC)

    # 3. Prebaked addnormals / heightmap bump program rewrites (--repack-diffuse-normals)
    if repack_dn and baked_bump_paths and not d.key.startswith("materials/_rbdoom_"):
        for decl in d.decls:
            if decl.dtype != "material" or decl.has_bump_marker:
                continue
            for mr in decl.bump_refs:
                op = mr.operand
                if not op.is_program or op.bad_token or not op.prog_key or op.span is None:
                    continue
                tgt = baked_bump_paths.get(op.prog_key)
                if tgt is None or tgt in failed_targets:
                    continue
                # Defensive: skip if inside any removed/rewritten glass stage
                if any(s <= op.span[0] and op.span[1] <= e for s, e in removed_stage_spans):
                    continue
                edits.append((op.span[0], op.span[1], tgt))
                decl_added_markers.setdefault(decl.index, set()).add(MARKER_BUMP)

    # 4. Emit per-transform decl marker comments + any top-level keyword insertions (P1-4)
    for decl_idx in sorted(set(decl_open_inserts) | set(decl_added_markers)):
        decl = d.decls[decl_idx]
        new_tags = decl_added_markers.get(decl_idx, set())
        open_lines: List[str] = []
        if new_tags:
            combined = sorted(decl.repack_markers | new_tags)
            marker_str = "%s %s" % (MTR_MARKER_PREFIX, ", ".join(combined))
            if decl.marker_span is not None:
                edits.append((decl.marker_span[0], decl.marker_span[1], marker_str))
            else:
                open_lines.append(marker_str)
        open_lines.extend(decl_open_inserts.get(decl_idx, ()))
        if open_lines:
            edits.append((decl.open_pos + 1, decl.open_pos + 1, _format_open_insert(d.text, decl.open_pos, nl, open_lines)))

    return edits


def _run_jobs_parallel(payload: List[dict], num_workers: int, label: str) -> List[dict]:
    if not payload:
        return []
    log("%s %d textures with %d workers ..." % (label, len(payload), num_workers))
    results: List[dict] = []
    if num_workers > 1:
        clear_zip_cache()
        mp_ctx = None
        if sys.platform != "win32" and "fork" in multiprocessing.get_all_start_methods():
            mp_ctx = multiprocessing.get_context("fork")
        ex_kwargs = {"max_workers": num_workers}
        if mp_ctx is not None:
            ex_kwargs["mp_context"] = mp_ctx
        with concurrent.futures.ProcessPoolExecutor(**ex_kwargs) as ex:
            for k, res in enumerate(ex.map(convert_job, payload, chunksize=8)):
                results.append(res)
                if (k + 1) % 500 == 0:
                    log("  %d / %d" % (k + 1, len(payload)))
    else:
        for k, p in enumerate(payload):
            results.append(convert_job(p))
            if (k + 1) % 500 == 0:
                log("  %d / %d" % (k + 1, len(payload)))
    return results


def _active_repack_modes(args) -> Tuple[bool, bool, bool]:
    repack_spec = bool(getattr(args, "repack_spec", False))
    repack_glass = bool(getattr(args, "repack_glass", False))
    repack_dn = bool(getattr(args, "repack_diffuse_normals", False))
    if getattr(args, "all", False):
        return True, True, True
    if not (repack_spec or repack_glass or repack_dn):
        return True, False, False
    return repack_spec, repack_glass, repack_dn


def _effective_metallic_mode(args) -> str:
    nm = getattr(args, "no_metallic", None)
    if nm is True:
        return "none"
    if nm is False:
        return "auto"
    return getattr(args, "metallic_mode", "none")


def _probe_existing_rmao_metal_mode(vfs: VFS, existing: dict) -> Optional[bool]:
    """Determine whether an existing RMAO image in VFS is metallic (`True`) or dielectric (`False`).
    Prefers exact tool tag metadata (handles pure-black metallic speculars cleanly) and falls
    back to decoding the image and inspecting max(G) > 0."""
    ri = existing.get("root_index")
    desc = existing.get("desc")
    if ri is not None and desc is not None:
        tag = vfs.get_tool_tag(ri, desc)
        if tag == "spec_rmao:metal" or (tag and tag.startswith("spec_rmao:metal:")):
            return True
        if tag == "spec_rmao:dielectric" or (tag and tag.startswith("spec_rmao:dielectric:")):
            return False
    try:
        px, _ = decode_image_bytes(read_source(desc), existing.get("ext", ".png"))
        return bool(int(px[..., 1].max()) > 0)
    except Exception:  # noqa: BLE001
        return None


def _probe_existing_rmao_curve(vfs: VFS, existing: dict) -> Optional[str]:
    """If `existing` is a tool-generated spec_rmao output, return its roughness_curve name
    (or '' for legacy tool outputs without a recorded curve). Return None for non-tool RMAOs."""
    ri = existing.get("root_index")
    desc = existing.get("desc")
    if ri is None or desc is None:
        return None
    if isinstance(desc, tuple) and len(desc) >= 2 and desc[0] == "loose":
        root_prefix = os.path.normcase(os.path.abspath(vfs.roots[ri]))
        full = os.path.normcase(os.path.abspath(desc[1]))
        if full.startswith(root_prefix + os.sep):
            rel_key = norm_key(full[len(root_prefix) + 1:])
            meta = vfs.generated_meta.get((ri, rel_key))
            if meta is not None and meta.get("kind") == "spec_rmao":
                return str(meta.get("roughness_curve") or "")
    tag = vfs.get_tool_tag(ri, desc)
    if tag and tag.startswith("spec_rmao:"):
        parts = tag.split(":")
        return parts[2] if len(parts) >= 3 else ""
    return None


def _job_loose_source_paths(job: dict) -> List[str]:
    out = []
    for k in ("desc", "alpha_desc", "base_desc", "makealpha_desc", "filter_desc"):
        d = job.get(k)
        if isinstance(d, tuple) and len(d) >= 2 and d[0] == "loose":
            out.append(d[1])
    return out


def run_convert(args) -> int:
    t0 = time.time()
    game_dir = os.path.abspath(args.game_dir)
    base_dirs = [os.path.abspath(b) for b in (args.base_dir or [])]
    write_mode = bool(args.out_dir or args.in_place)
    force = bool(getattr(args, "force", False))
    if args.in_place and args.out_dir:
        log("error: --in-place and --out-dir are mutually exclusive")
        return 2
    if not write_mode and not args.dry_run:
        log("error: give --out-dir <path> (non-destructive overlay), --in-place, or --dry-run")
        return 2
    out_root = game_dir if args.in_place else (os.path.abspath(args.out_dir) if args.out_dir else None)
    if out_root and not args.in_place:
        for r in [game_dir] + base_dirs:
            if os.path.exists(out_root) and os.path.realpath(out_root) == os.path.realpath(r):
                log("error: --out-dir %s is the same directory as the input root %s; use --in-place explicitly"
                    % (out_root, r))
                return 2
    if args.in_place and not args.dry_run:
        for b in base_dirs:
            if os.path.realpath(b) == os.path.realpath(game_dir):
                log("error: --in-place game dir equals a --base-dir")
                return 2

    repack_spec, repack_glass, repack_dn = _active_repack_modes(args)
    metallic_mode = _effective_metallic_mode(args)
    roughness_curve = str(getattr(args, "roughness_curve", DEFAULT_ROUGHNESS_CURVE))
    if roughness_curve not in _ROUGHNESS_CURVE_PARAMS:
        log("error: invalid --roughness-curve %r" % (roughness_curve,))
        return 2
    compress_level = int(getattr(args, "png_compress_level", 3))
    diffuse_usm = float(getattr(args, "diffuse_usm_amount", 0.15))
    normal_usm = float(getattr(args, "normal_usm_amount", 0.15))
    normal_depth = float(getattr(args, "normal_depth_scale", 1.15))
    usm_sigma = float(getattr(args, "usm_sigma", 1.0))

    log("modes: spec=%s glass=%s diffuse_normals=%s metallic=%s roughness_curve=%s"
        % (repack_spec, repack_glass, repack_dn, metallic_mode, roughness_curve))
    log("indexing VFS roots: %s" % ", ".join([game_dir] + base_dirs))
    vfs = VFS([game_dir] + base_dirs, skip_dirs=CLEAN_SOURCE_SKIP_DIRS)
    log("  loose images %d, pk4 %d (%d images), smf %d (%d entries), resources %d (%d entries), bimages %d, mtr entries %d"
        % (vfs.stats["loose_images"], vfs.stats["pk4"], vfs.stats["pk4_images"],
           vfs.stats["smf"], vfs.stats["smf_entries"],
           vfs.stats["resources"], vfs.stats["resources_entries"],
           vfs.stats["bimages"], vfs.stats["mtr"]))
    for e in vfs.stats["errors"]:
        warn(e)

    docs = load_mtr_docs(vfs, [0], include_packed=not args.loose_mtr_only)
    log("scanned %d .mtr files (%d loose, %d packed-only)" % (
        len(docs), sum(1 for d in docs if not d.packed), sum(1 for d in docs if d.packed),
    ))

    # Collect ALL makealpha/heightmap/makeintensity leaf stems across every .mtr ONCE up front
    # so BOTH the rune black-floor pass (P2-15) and the diffuse/normal pass protect them.
    protected_leaves: Set[str] = set()
    for d in docs:
        for decl in d.decls:
            for func_ctx, leaf in decl.all_prog_leaves:
                if func_ctx in ("makealpha", "heightmap", "makeintensity"):
                    protected_leaves.add(leaf)

    # ---- Pass A: Specular census & Def D metallic / rune decal planning ----------------
    counts = {k: 0 for k in (
        "refs_total", "refs_shorthand", "refs_stage", "refs_shorthand2", "convert",
        "already_rmao", "rmao_keyword", "intrinsic_black", "intrinsic_white", "intrinsic_keep",
        "intrinsic_unknown", "image_program", "bad_token", "translucent_same_as_diffuse",
        "glass_owned_spec", "already_marked_skip",
    )}
    convert_refs: Dict[Tuple[str, bool], List[Tuple[MtrDoc, SpecRef]]] = {}
    want_ext_spec: Dict[str, str] = {}
    by_class: Dict[str, List[dict]] = {k: [] for k in counts}
    rune_fix_stems: Set[str] = set()
    rune_protected_skipped = 0
    skipped_already_generated = 0
    self_source_refusals: List[str] = []
    white_modes: Set[bool] = set()
    metal_decl_count = 0
    dielectric_decl_count = 0
    cm_forced_dielectric_count = 0

    if repack_spec:
        for d in docs:
            for w in d.warnings:
                warn("%s: %s" % (d.rel, w))
            for decl in d.decls:
                if decl.dtype == "material":
                    for rs in is_rune_blackfloor_candidate_decl(decl):
                        rune_fix_stems.add(rs)
            for r in d.refs:
                counts["refs_total"] += 1
                counts["refs_" + r.form] += 1
                decl = d.decls[r.decl_index] if 0 <= r.decl_index < len(d.decls) else None
                if decl is not None and decl.has_spec_marker:
                    counts["already_marked_skip"] += 1
                    continue
                c = classify_ref(r, decl)
                counts[c] += 1
                if c == "convert":
                    stem, ext = normalize_image(r.img)
                    is_m = is_metallic_decl(decl, stem, metallic_mode)
                    if is_m:
                        metal_decl_count += 1
                    else:
                        dielectric_decl_count += 1
                        if decl is not None and is_character_or_monster_decl(decl.name, stem):
                            cm_forced_dielectric_count += 1
                    convert_refs.setdefault((stem, is_m), []).append((d, r))
                    want_ext_spec.setdefault(stem, ext or ".tga")
                elif c in ("image_program", "bad_token", "intrinsic_unknown"):
                    loc = ref_location(d, r)
                    if r.note:
                        loc["note"] = r.note
                    by_class[c].append(loc)
                    warn("%s:%d: %s %s -- left untouched" % (d.rel, r.line, c.replace("_", " "), r.img or r.note))
                elif c in ("already_rmao", "intrinsic_black", "intrinsic_white", "intrinsic_keep",
                           "translucent_same_as_diffuse"):
                    by_class[c].append(ref_location(d, r))
                    if c == "intrinsic_white":
                        white_modes.add(is_metallic_decl(decl, "_white", metallic_mode))

    spec_keys = sorted(convert_refs)
    spec_mapping, collision_moves, metal_splits = assign_targets_with_metal_split(spec_keys)
    used_rmao_targets: Set[str] = set(spec_mapping.values())

    # Resolve specular sources
    conversions = []
    missing = []
    reused = []
    jobs = []
    spec_key_to_path: Dict[Tuple[str, bool], str] = {}
    tier_counts: Dict[str, int] = {}
    if repack_spec:
        log("resolving %d unique (stem, metallic) specular targets (%d metal/dielectric stem splits) ..."
            % (len(spec_keys), len(metal_splits)))
        # Cache source resolution per stem (independent of is_metal)
        resolved_spec_src: Dict[str, Optional[dict]] = {}
        for s, is_m in spec_keys:
            tgt = spec_mapping[(s, is_m)]
            refs = [ref_location(d, r) for d, r in convert_refs[(s, is_m)]]
            existing = vfs.exists(tgt, include_generated=True)
            if existing is not None:
                ex_curve = _probe_existing_rmao_curve(vfs, existing)
                if ex_curve is not None and ex_curve != roughness_curve:
                    # Tool-generated spec_rmao with a different (or legacy untagged) roughness curve: regenerate!
                    existing = None
            if existing is not None:
                ex_is_metal = _probe_existing_rmao_metal_mode(vfs, existing)
                if ex_is_metal is not None and ex_is_metal != is_m:
                    # P2-15: existing <stem>_rmao disagrees on metallic vs dielectric mode!
                    if s not in resolved_spec_src:
                        resolved_spec_src[s] = vfs.resolve(s, want_ext_spec.get(s, ".tga"))
                    src_for_split = resolved_spec_src[s]
                    if src_for_split is not None:
                        warn("existing RMAO %s is %s, but %s requires %s -- allocating mode-matched target"
                             % (describe_source(existing["desc"]),
                                "metallic" if ex_is_metal else "dielectric",
                                s, "metallic" if is_m else "dielectric"))
                        prefix = tgt[:-5] if tgt.endswith("_rmao") else tgt
                        suffix_tag = "_metal" if is_m else "_diel"
                        cand = prefix + suffix_tag + "_rmao"
                        n = 2
                        while cand in used_rmao_targets:
                            cand = "%s%s%d_rmao" % (prefix, suffix_tag, n)
                            n += 1
                        used_rmao_targets.add(cand)
                        tgt = cand
                        # Reuse the mode-matched alternate target if it already exists with matching mode
                        alt_existing = vfs.exists(tgt, include_generated=True)
                        if alt_existing is not None:
                            alt_mode = _probe_existing_rmao_metal_mode(vfs, alt_existing)
                            if alt_mode is None or alt_mode == is_m:
                                ext = alt_existing["ext"] if alt_existing["ext"] != ".bimage" else ".png"
                                path = tgt + ext
                                spec_key_to_path[(s, is_m)] = path
                                reused.append({
                                    "source_stem": s, "is_metal": is_m, "existing_is_metal": alt_mode,
                                    "target": path, "existing": describe_source(alt_existing["desc"]),
                                    "refs": refs,
                                })
                                continue
                    else:
                        if not is_m and any(
                            is_character_or_monster_decl(d.decls[r.decl_index].name, s)
                            for d, r in convert_refs[(s, is_m)]
                            if 0 <= r.decl_index < len(d.decls)
                        ):
                            warn("existing RMAO %s has metallic G>0 for character/monster stem %s with no legacy source"
                                 % (describe_source(existing["desc"]), s))
                        ext = existing["ext"] if existing["ext"] != ".bimage" else ".png"
                        path = tgt + ext
                        spec_key_to_path[(s, is_m)] = path
                        reused.append({
                            "source_stem": s, "is_metal": is_m, "existing_is_metal": ex_is_metal,
                            "target": path, "existing": describe_source(existing["desc"]), "refs": refs,
                        })
                        continue
                else:
                    ext = existing["ext"] if existing["ext"] != ".bimage" else ".png"
                    path = tgt + ext
                    spec_key_to_path[(s, is_m)] = path
                    reused.append({
                        "source_stem": s, "is_metal": is_m, "existing_is_metal": ex_is_metal,
                        "target": path, "existing": describe_source(existing["desc"]), "refs": refs,
                    })
                    continue

            if s not in resolved_spec_src:
                resolved_spec_src[s] = vfs.resolve(s, want_ext_spec.get(s, ".tga"))
            src = resolved_spec_src[s]
            if src is None:
                missing.append({"stem": s, "is_metal": is_m, "target_if_found": tgt + ".png", "refs": refs})
                continue
            tier_counts[src["tier"]] = tier_counts.get(src["tier"], 0) + 1
            use_tga = vfs.has_tga(tgt)
            path = tgt + (".tga" if use_tga else ".png")
            spec_key_to_path[(s, is_m)] = path
            if vfs.is_already_generated(path, "spec_rmao", is_metal=is_m, roughness_curve=roughness_curve):
                skipped_already_generated += 1
                continue
            entry = {
                "kind": "spec_rmao", "source_stem": s, "is_metal": is_m, "target": path,
                "source": describe_source(src["desc"]), "tier": src["tier"], "refs": refs,
            }
            for k in ("usage", "format", "color_format", "bimage_version", "width", "height"):
                if k in src:
                    entry[k] = src[k]
            conversions.append(entry)
            jobs.append({
                "kind": "spec_rmao", "target": path, "desc": src["desc"], "ext": src["ext"],
                "is_metal": is_m, "roughness_curve": roughness_curve, "use_tga": use_tga, "entry": entry,
            })

        # Intrinsic _white RMAO target(s)
        white_has_metal = True in white_modes
        if counts["intrinsic_white"] > 0:
            if False in white_modes or not white_has_metal:
                w_path = WHITE_TARGET_STEM + ".png"
                if vfs.is_already_generated(w_path, "spec_rmao", is_metal=False, roughness_curve=roughness_curve):
                    skipped_already_generated += 1
                else:
                    e = {
                        "kind": "spec_rmao", "source_stem": "_white", "is_metal": False, "target": w_path,
                        "source": "solid (255,255,255)", "tier": "intrinsic", "refs": by_class["intrinsic_white"],
                    }
                    conversions.append(e)
                    jobs.append({"kind": "spec_rmao", "target": w_path, "solid": (255, 255, 255),
                                 "ext": "", "is_metal": False, "roughness_curve": roughness_curve, "use_tga": False, "entry": e})
            if white_has_metal:
                wm_path = WHITE_METAL_TARGET_STEM + ".png"
                if vfs.is_already_generated(wm_path, "spec_rmao", is_metal=True, roughness_curve=roughness_curve):
                    skipped_already_generated += 1
                else:
                    e = {
                        "kind": "spec_rmao", "source_stem": "_white", "is_metal": True, "target": wm_path,
                        "source": "solid (255,255,255)", "tier": "intrinsic", "refs": by_class["intrinsic_white"],
                    }
                    conversions.append(e)
                    jobs.append({"kind": "spec_rmao", "target": wm_path, "solid": (255, 255, 255),
                                 "ext": "", "is_metal": True, "roughness_curve": roughness_curve, "use_tga": False, "entry": e})

        # Rune / spectrum decal black-floor & 2px border taper jobs (P2-15: honor protected_leaves!)
        rune_entries = []
        active_rune_stems: Set[str] = set()
        for rs in sorted(rune_fix_stems):
            if rs in protected_leaves:
                rune_protected_skipped += 1
                continue
            active_rune_stems.add(rs)
            use_tga = vfs.has_tga(rs)
            rpath = rs + (".tga" if use_tga else ".png")
            if vfs.is_already_generated(rpath, "rune_decal"):
                skipped_already_generated += 1
                continue
            excl = {os.path.realpath(os.path.join(out_root, *rpath.split("/")))} if out_root else None
            rsrc = vfs.resolve(
                rs, ".tga", probe=True, usage_pref=RUNE_DIFFUSE_USAGE_PREFERENCE,
                allowed_cfm={CFM_DEFAULT, CFM_YCOCG_DXT5}, prefer_non_ycocg=True,
                skip_generated=True, exclude_realpaths=excl,
            )
            if rsrc is None:
                if excl:
                    raw_self = vfs.resolve(
                        rs, ".tga", probe=True, usage_pref=RUNE_DIFFUSE_USAGE_PREFERENCE,
                        allowed_cfm={CFM_DEFAULT, CFM_YCOCG_DXT5}, prefer_non_ycocg=True,
                        skip_generated=True, exclude_realpaths=None,
                    )
                    if raw_self is not None and raw_self["desc"][0] == "loose":
                        self_source_refusals.append(
                            "target %s equals its own sole source %s" % (rpath, raw_self["desc"][1])
                        )
                continue
            rentry = {
                "kind": "rune_decal", "source_stem": rs, "target": rpath,
                "source": describe_source(rsrc["desc"]), "tier": rsrc["tier"],
                "usage": rsrc.get("usage"), "color_format": rsrc.get("color_format"),
                "use_tga": use_tga,
            }
            rune_entries.append(rentry)
            conversions.append(rentry)
            jobs.append({
                "kind": "rune_decal", "target": rpath, "desc": rsrc["desc"], "ext": rsrc["ext"],
                "use_tga": use_tga, "entry": rentry,
            })
        rune_fix_stems = active_rune_stems
    else:
        white_has_metal = False
        rune_entries = []

    # ---- Pass B: Non-destructive Glass `glass` + `ssr` tagging (retail alphas intact) ---
    glass_plans_by_doc: Dict[str, Dict[int, dict]] = {}
    if repack_glass:
        for d in docs:
            doc_plans: Dict[int, dict] = {}
            for decl in d.decls:
                if not is_glass_repack_candidate(decl) or _glass_decl_has_unresolved_spec(decl, vfs):
                    continue
                gplan = _plan_glass_decl(decl)
                if gplan is None:
                    continue
                doc_plans[decl.index] = gplan
            if doc_plans:
                glass_plans_by_doc[d.key] = doc_plans
        log("planned %d non-destructive glass SSR decl edits (retail alpha/reflect/filter stages preserved)"
            % sum(len(v) for v in glass_plans_by_doc.values()))

    # ---- Pass C: Diffuse (+15% USM) & Normal (+15% USM +15% depth + prebaked programs) -
    baked_bump_paths: Dict[str, str] = {}
    dn_stats = {
        "diffuse_resolved": 0, "diffuse_missing": 0, "diffuse_tga_shadowed": 0,
        "diffuse_alpha_coverage": 0, "diffuse_alpha_default0200": 0,
        "normal_direct_resolved": 0, "normal_direct_missing": 0, "normal_direct_tga_shadowed": 0,
        "normal_prog_resolved": 0, "normal_prog_missing": 0,
        "excluded_leaves": 0, "excluded_modern_or_non_world": 0, "excluded_diff_bump_collisions": 0,
    }
    if repack_dn:
        diffuse_want: Dict[str, str] = {}
        normal_direct_want: Dict[str, str] = {}
        bump_progs: Dict[str, Tuple[str, str]] = {}  # prog_key -> (prog_func, sample_decl)

        for d in docs:
            if d.key.startswith("materials/_rbdoom_"):
                continue  # keep RBDOOM .pk4 override .mtrs verbatim (preserved via find_pk4_override_mtrs)
            for decl in d.decls:
                if decl.dtype != "material":
                    continue
                if decl.top_keywords & LIGHT_MATERIAL_KEYWORDS:
                    continue
                if is_modern_or_test_path(decl.name):
                    continue
                for mr in decl.diffuse_refs:
                    op = mr.operand
                    if op.is_program or op.bad_token or not op.img:
                        continue
                    stem, ext = normalize_image(op.img)
                    if stem.startswith("_"):
                        continue
                    if is_modern_or_test_path(stem) or stem.startswith(NON_DIFFUSE_NORMAL_PREFIXES):
                        dn_stats["excluded_modern_or_non_world"] += 1
                        continue
                    if stem in protected_leaves:
                        dn_stats["excluded_leaves"] += 1
                        continue
                    if stem in rune_fix_stems:
                        continue  # already handled by rune black-floor fix (no USM on rune quads!)
                    diffuse_want.setdefault(stem, ext or ".tga")

                for mr in decl.bump_refs:
                    op = mr.operand
                    if op.bad_token or not op.img:
                        continue
                    if op.is_program:
                        if not decl.has_bump_marker and op.prog_func in ("addnormals", "heightmap") and op.prog_key:
                            # If heightmap leaf exists loose/in .pk4 (e.g. _rbdoom_blood.pk4), leave live
                            hm_leaves = [lf for fc, lf in op.leaves if fc == "heightmap"]
                            if hm_leaves and all(lf in vfs.images for lf in hm_leaves):
                                continue
                            bump_progs.setdefault(op.prog_key, (op.prog_func, decl.name))
                        continue
                    stem, ext = normalize_image(op.img)
                    if stem.startswith("_"):
                        continue
                    if is_modern_or_test_path(stem) or stem.startswith(NON_DIFFUSE_NORMAL_PREFIXES):
                        dn_stats["excluded_modern_or_non_world"] += 1
                        continue
                    normal_direct_want.setdefault(stem, ext or ".tga")

        # Resolve prebaked addnormals/heightmap #__0300 bimages FIRST
        unresolved_heightmap_leaves: Set[str] = set()
        for prog_key in sorted(bump_progs):
            hit = vfs.resolve_bump_program(prog_key)
            if hit is None:
                dn_stats["normal_prog_missing"] += 1
                # Track leaves of un-rewritten heightmap programs so direct normal pass protects them
                for d in docs:
                    for decl in d.decls:
                        for mr in decl.bump_refs:
                            if mr.operand.is_program and mr.operand.prog_key == prog_key:
                                for fc, lf in mr.operand.leaves:
                                    if fc == "heightmap":
                                        unresolved_heightmap_leaves.add(lf)
                continue
            tgt_stem = baked_bump_target_stem(prog_key)
            tgt_path = tgt_stem + ".png"
            baked_bump_paths[prog_key] = tgt_path
            if vfs.is_already_generated(tgt_path, "normal"):
                skipped_already_generated += 1
                continue
            dn_stats["normal_prog_resolved"] += 1
            entry = {
                "kind": "normal", "source_stem": prog_key, "prebaked_program": True,
                "target": tgt_path, "source": describe_source(hit["desc"]), "tier": hit["tier"],
            }
            conversions.append(entry)
            jobs.append({
                "kind": "normal", "target": tgt_path, "desc": hit["desc"], "ext": hit["ext"],
                "use_tga": False, "usm_amount": normal_usm, "depth_scale": normal_depth,
                "sigma": usm_sigma, "entry": entry,
            })

        # Rule 7: Exclude diffuse/bump stem collisions from BOTH
        diff_bump_collisions = set(diffuse_want) & set(normal_direct_want)
        if diff_bump_collisions:
            dn_stats["excluded_diff_bump_collisions"] = len(diff_bump_collisions)
            for c_stem in sorted(diff_bump_collisions):
                warn("diffuse/bump stem collision %s -- excluded from diffuse/normal repack" % c_stem)
                diffuse_want.pop(c_stem, None)
                normal_direct_want.pop(c_stem, None)

        # Protect leaves of any un-rewritten heightmap(...) from direct normal overwrite
        for lf in unresolved_heightmap_leaves:
            if lf in normal_direct_want:
                dn_stats["excluded_leaves"] += 1
                normal_direct_want.pop(lf, None)

        # Also avoid overwriting any target already claimed by spec/glass/rune jobs
        existing_job_targets = {j["target"] for j in jobs}

        # Resolve diffuse targets
        for stem in sorted(diffuse_want):
            use_tga = vfs.has_tga(stem)
            tgt_path = stem + (".tga" if use_tga else ".png")
            if tgt_path in existing_job_targets:
                continue
            if vfs.is_already_generated(tgt_path, "diffuse"):
                skipped_already_generated += 1
                continue
            excl = {os.path.realpath(os.path.join(out_root, *tgt_path.split("/")))} if out_root else None
            src = vfs.resolve_diffuse_with_alpha(stem, want_ext=diffuse_want[stem], exclude_realpaths=excl)
            if src is None:
                if excl:
                    raw_self = vfs.resolve_diffuse_with_alpha(stem, want_ext=diffuse_want[stem], exclude_realpaths=None)
                    if raw_self is not None and raw_self["desc"][0] == "loose":
                        self_source_refusals.append(
                            "target %s equals its own sole source %s" % (tgt_path, raw_self["desc"][1])
                        )
                        continue
                dn_stats["diffuse_missing"] += 1
                continue
            existing_job_targets.add(tgt_path)
            dn_stats["diffuse_resolved"] += 1
            if use_tga:
                dn_stats["diffuse_tga_shadowed"] += 1
            if src.get("alpha_kind") == "coverage_1000":
                dn_stats["diffuse_alpha_coverage"] += 1
            elif src.get("alpha_kind") == "default_0200":
                dn_stats["diffuse_alpha_default0200"] += 1
            entry = {
                "kind": "diffuse", "source_stem": stem, "target": tgt_path,
                "source": describe_source(src["desc"]), "tier": src["tier"],
                "use_tga": use_tga, "alpha_kind": src.get("alpha_kind"),
            }
            conversions.append(entry)
            jobs.append({
                "kind": "diffuse", "target": tgt_path, "desc": src["desc"], "ext": src["ext"],
                "alpha_desc": src.get("alpha_desc"), "alpha_kind": src.get("alpha_kind"),
                "use_tga": use_tga, "usm_amount": diffuse_usm, "sigma": usm_sigma, "entry": entry,
            })

        # Resolve direct normal targets
        for stem in sorted(normal_direct_want):
            use_tga = vfs.has_tga(stem)
            tgt_path = stem + (".tga" if use_tga else ".png")
            if tgt_path in existing_job_targets:
                continue
            if vfs.is_already_generated(tgt_path, "normal"):
                skipped_already_generated += 1
                continue
            excl = {os.path.realpath(os.path.join(out_root, *tgt_path.split("/")))} if out_root else None
            src = vfs.resolve_normal(stem, want_ext=normal_direct_want[stem], exclude_realpaths=excl)
            if src is None:
                if excl:
                    raw_self = vfs.resolve_normal(stem, want_ext=normal_direct_want[stem], exclude_realpaths=None)
                    if raw_self is not None and raw_self["desc"][0] == "loose":
                        self_source_refusals.append(
                            "target %s equals its own sole source %s" % (tgt_path, raw_self["desc"][1])
                        )
                        continue
                dn_stats["normal_direct_missing"] += 1
                continue
            existing_job_targets.add(tgt_path)
            dn_stats["normal_direct_resolved"] += 1
            if use_tga:
                dn_stats["normal_direct_tga_shadowed"] += 1
            entry = {
                "kind": "normal", "source_stem": stem, "prebaked_program": False,
                "target": tgt_path, "source": describe_source(src["desc"]), "tier": src["tier"],
                "use_tga": use_tga,
            }
            conversions.append(entry)
            jobs.append({
                "kind": "normal", "target": tgt_path, "desc": src["desc"], "ext": src["ext"],
                "use_tga": use_tga, "usm_amount": normal_usm, "depth_scale": normal_depth,
                "sigma": usm_sigma, "entry": entry,
            })

        log("planned diffuse/normal repack: %d diffuse (%d .tga, %d #__1000 alpha, %d #__0200 alpha), "
            "%d direct normals (%d .tga), %d prebaked bump programs" % (
                dn_stats["diffuse_resolved"], dn_stats["diffuse_tga_shadowed"],
                dn_stats["diffuse_alpha_coverage"], dn_stats["diffuse_alpha_default0200"],
                dn_stats["normal_direct_resolved"], dn_stats["normal_direct_tga_shadowed"],
                dn_stats["normal_prog_resolved"],
            ))

    # ---- target collision & shadowing audit across ALL emitted passes (P2-15) ----------
    all_targets: Dict[str, List[str]] = {}
    for e in conversions:
        all_targets.setdefault(e["target"], []).append(e.get("source_stem", e.get("decl", "?")))
    target_collisions = [{"target": t, "sources": v} for t, v in all_targets.items() if len(v) > 1]
    source_overwrites: List[str] = []
    shadowing_by_kind: Dict[str, int] = {}
    shadowing_loose_or_pk4: List[str] = []
    for e in conversions:
        tgt_stem = strip_image_ext(e["target"])[0]
        if vfs.exists(tgt_stem, include_generated=False) is not None:
            source_overwrites.append(e["target"])
            k_name = str(e.get("kind", "unknown"))
            shadowing_by_kind[k_name] = shadowing_by_kind.get(k_name, 0) + 1
            if any(
                not (tier == TIER_LOOSE and vfs.is_generated_source(ri, desc))
                for (ri, tier, _, desc) in vfs.images.get(tgt_stem, ())
            ):
                shadowing_loose_or_pk4.append(e["target"])

    # ---- .mtr rewriting plan -----------------------------------------------------------
    mtr_out: List[Tuple[MtrDoc, bytes, int]] = []
    for d in docs:
        edits = _collect_doc_edits(
            d, repack_spec, repack_glass, repack_dn, metallic_mode,
            spec_key_to_path, glass_plans_by_doc.get(d.key, {}),
            baked_bump_paths, set(), white_has_metal,
        )
        if edits:
            new_text = apply_edits(d.text, edits)
            if new_text != d.text:
                mtr_out.append((d, new_text.encode("latin-1"), len(edits)))

    if not args.emit_mtr:
        if repack_spec and metal_splits:
            warn("--repack-spec planned %d metallic/dielectric stem splits (*_metal_rmao.png) without --emit-mtr: "
                 "the engine's _s -> _rmao redirect will NOT pick up *_metal_rmao.png without rewritten .mtr files; "
                 "pass --emit-mtr to apply them" % len(metal_splits))
        if mtr_out:
            warn("%d .mtr files have pending edits (spec/glass/bump) -- pass --emit-mtr to write them" % len(mtr_out))

    preserved_overrides: List[dict] = []
    if args.emit_mtr:
        override_roots = list(range(1, len(vfs.roots))) if args.in_place else list(range(len(vfs.roots)))
        preserved_overrides = find_pk4_override_mtrs(vfs, override_roots, mtr_out, in_place=args.in_place)
        if preserved_overrides:
            log("preserving %d higher-priority .pk4 override .mtr file(s): %s"
                % (len(preserved_overrides),
                   ", ".join("%s (%d decls)" % (o["rel"], len(o["overridden_decls"])) for o in preserved_overrides)))

    # ---- writes preflight --------------------------------------------------------------
    refusals = list(self_source_refusals)
    actions = []
    failures = []
    written_mtr = []
    written_overrides = []
    mtr_paths = []
    override_paths = []
    writer = None
    if write_mode or args.dry_run:
        if out_root:
            try:
                writer = SafeWriter(out_root, args.materialize_overlay, dry_run=args.dry_run)
            except RefusedError as e:
                refusals.append(str(e))
        if writer is not None:
            planned = [j["target"] for j in jobs]
            if args.emit_mtr:
                planned += [d.rel for d, _, _ in mtr_out]
                planned += [o["rel"] for o in preserved_overrides]
            pre = SafeWriter(out_root, args.materialize_overlay, dry_run=True)
            planned_out_paths: Dict[str, str] = {}
            for rel in planned:
                try:
                    planned_out_paths[rel] = pre.prepare_file(rel)
                except RefusedError as e:
                    if str(e) not in refusals:
                        refusals.append(str(e))
            # P1-4 strict safety checks:
            # 1) NEVER let a target image equal its own source
            # 2) Under --in-place, refuse overwriting existing non-manifest .tga/.png unless --force
            for j in jobs:
                out_p = planned_out_paths.get(j["target"])
                if out_p is None:
                    continue
                out_real = os.path.realpath(out_p)
                for sp in _job_loose_source_paths(j):
                    if os.path.realpath(sp) == out_real:
                        msg = "target %s equals its own source %s" % (j["target"], sp)
                        if msg not in refusals:
                            refusals.append(msg)
                if args.in_place and not force:
                    st_ex = _lstat(out_p)
                    if st_ex is not None and stat.S_ISREG(st_ex.st_mode) and out_p.lower().endswith(IMAGE_EXTS):
                        if not vfs.is_generated_path(0, j["target"]):
                            msg = (
                                "refusing to overwrite existing non-manifest image %s under --in-place; "
                                "pass --force to allow" % out_p
                            )
                            if msg not in refusals:
                                refusals.append(msg)
            if refusals:
                log("REFUSED: %d planned writes are unsafe; nothing was written" % len(refusals))
                for r_ in refusals[:20]:
                    log("  " + r_)
            else:
                for j in jobs:
                    j["out_path"] = writer.prepare_file(j["target"])
                if args.emit_mtr:
                    mtr_paths = [(d, writer.prepare_file(d.rel), data, n) for d, data, n in mtr_out]
                    override_paths = [(o, writer.prepare_file(o["rel"])) for o in preserved_overrides]
                actions = writer.actions

    # ---- execute texture jobs ----------------------------------------------------------
    run_jobs = (write_mode and not args.dry_run and not refusals) or args.probe_decode
    results = []
    if run_jobs and jobs:
        do_write = bool(write_mode and not args.dry_run and not refusals)
        payload = []
        for j in jobs:
            p = {k: v for k, v in j.items() if k != "entry"}
            p["out_root"] = out_root
            p["write"] = do_write
            p["compress_level"] = compress_level
            if j["kind"] == "spec_rmao":
                p["roughness_curve"] = roughness_curve
            payload.append(p)
        results = _run_jobs_parallel(payload, args.jobs, "repacking")
        for j, res in zip(jobs, results):
            j["entry"].update({k: v for k, v in res.items() if k not in ("target", "ok", "written", "kind")})
            if not res["ok"]:
                failures.append({"target": j["target"], "kind": j["kind"], "error": res.get("error")})
                warn("conversion failed for %s: %s" % (j["target"], res.get("error")))

    failed_targets = {f["target"] for f in failures}
    if args.emit_mtr and write_mode and not args.dry_run and not refusals:
        written_mtr_keys = set()
        for d, path, data, n in mtr_paths:
            if failed_targets:
                edits2 = _collect_doc_edits(
                    d, repack_spec, repack_glass, repack_dn, metallic_mode,
                    spec_key_to_path, glass_plans_by_doc.get(d.key, {}),
                    baked_bump_paths, failed_targets, white_has_metal,
                )
                data = apply_edits(d.text, edits2).encode("latin-1")
                if data == d.raw:
                    continue
            mode = 0o644
            st = _lstat(path)
            if st is not None and stat.S_ISREG(st.st_mode):
                mode = stat.S_IMODE(st.st_mode)
            write_file_nofollow(out_root, path, data, mode)
            written_mtr.append({"mtr": d.rel, "written": path, "edits": n})
            written_mtr_keys.add(d.key)
        for o, path in override_paths:
            if not any(k in written_mtr_keys for k in o["conflicting_keys"]):
                continue
            mode = 0o644
            st = _lstat(path)
            if st is not None and stat.S_ISREG(st.st_mode):
                mode = stat.S_IMODE(st.st_mode)
            write_file_nofollow(out_root, path, o["raw"], mode)
            written_overrides.append({
                "mtr": o["rel"], "origin": o["origin"], "written": path,
                "overridden_decls": o["overridden_decls"], "conflicting_mtrs": o["conflicting_mtrs"],
            })

    # P1-4: persist/merge tiny marker manifest in output root so re-runs never re-ingest outputs
    if write_mode and not args.dry_run and not refusals and writer is not None:
        written_outputs: Dict[str, dict] = {}
        for j, res in zip(jobs, results):
            if res.get("ok") and res.get("written"):
                meta_out = {
                    "kind": j["kind"],
                    "tool_tag": res.get("tool_tag") or j["kind"],
                    "source_stem": j["entry"].get("source_stem", j["entry"].get("decl", "")),
                }
                if j["kind"] == "spec_rmao":
                    meta_out["is_metal"] = bool(j.get("is_metal", False))
                    meta_out["roughness_curve"] = str(res.get("roughness_curve") or j.get("roughness_curve") or roughness_curve)
                written_outputs[norm_key(j["target"])] = meta_out
        written_mtr_rels = [m["mtr"] for m in written_mtr] + [o["mtr"] for o in written_overrides]
        if written_outputs or written_mtr_rels:
            save_overlay_manifest(out_root, writer, written_outputs, written_mtr_rels)

    # ---- report ------------------------------------------------------------------------
    by_kind_ok: Dict[str, int] = {}
    for r in results:
        if r["ok"]:
            by_kind_ok[r["kind"]] = by_kind_ok.get(r["kind"], 0) + 1

    summary = {
        "modes": {
            "spec": repack_spec, "glass": repack_glass, "diffuse_normals": repack_dn,
            "metallic": metallic_mode, "roughness_curve": roughness_curve,
        },
        "mtr_files_scanned": len(docs),
        "mtr_files_with_changes": len(mtr_out),
        "mtr_files_written": len(written_mtr),
        "mtr_overrides_preserved": len(preserved_overrides),
        "mtr_overrides_written": len(written_overrides),
        "spec_refs": counts,
        "spec_metal_refs": metal_decl_count,
        "spec_dielectric_refs": dielectric_decl_count,
        "spec_char_monster_forced_dielectric": cm_forced_dielectric_count,
        "unique_spec_targets": len(spec_keys),
        "metal_dielectric_stem_splits": len(metal_splits),
        "resolved_spec_sources": len([e for e in conversions if e.get("kind") == "spec_rmao" and e.get("source_stem") != "_white"]),
        "resolved_by_tier": tier_counts,
        "reused_existing_rmao": len(reused),
        "missing_spec_sources": len(missing),
        "missing_spec_refs": sum(len(m["refs"]) for m in missing),
        "rune_decals_default_rmao": counts["translucent_same_as_diffuse"],
        "rune_decals_blackfloor_planned": len(rune_entries),
        "rune_decals_protected_skipped": rune_protected_skipped,
        "glass_decls_rewritten": sum(len(v) for v in glass_plans_by_doc.values()),
        "glass_textures_planned": 0,
        "diffuse_normal_stats": dn_stats,
        "skipped_already_generated": skipped_already_generated,
        "collision_renames": len(collision_moves),
        "target_collisions": len(target_collisions),
        "targets_shadowing_existing_files": len(source_overwrites),
        "targets_shadowing_existing_by_kind": shadowing_by_kind,
        "targets_shadowing_loose_or_pk4_images": len(shadowing_loose_or_pk4),
        "total_jobs_planned": len(jobs),
        "textures_converted": sum(1 for r in results if r["ok"]),
        "textures_converted_by_kind": by_kind_ok,
        "conversion_failures": len(failures),
        "refusals": len(refusals),
        "elapsed_s": round(time.time() - t0, 2),
    }
    log("")
    log("=== summary%s ===" % (" (dry run)" if args.dry_run else ""))
    for k, v in summary.items():
        if isinstance(v, dict):
            log("  %-36s %s" % (k, ", ".join("%s=%s" % kv for kv in v.items())))
        else:
            log("  %-36s %s" % (k, v))
    if missing:
        log("  (first missing spec: %s)" % ", ".join(m["stem"] for m in missing[:5]))

    manifest = {
        "tool": "convert_legacy_spec_to_rmao.py",
        "version": TOOL_VERSION,
        "created": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "args": {k: v for k, v in vars(args).items()},
        "roots": [game_dir] + base_dirs,
        "out_root": out_root,
        "dry_run": bool(args.dry_run),
        "math": {
            "spec_formula": (
                "cal_pbr: s=clamp(1.6*lum,0,1); R=clamp(0.92-0.64*s^0.85,0.28,0.96); "
                "G=round(clamp(2*lum,0,1)*0.85*255) if metal else 0; B=255"
                if roughness_curve == "cal_pbr" else
                "gain=%s power=%s R_range=[%s,%s]; G=round(clamp(2*lum,0,1)*0.85*255) if metal else 0; B=255"
                % _spec_roughness_params(roughness_curve)
            ),
            "roughness_curve": roughness_curve,
            "metallic_mode": metallic_mode,
            "glass_default_base_spec": GLASS_DEFAULT_BASE_SPEC,
            "diffuse_usm_amount": diffuse_usm,
            "normal_usm_amount": normal_usm,
            "normal_depth_scale": normal_depth,
            "normal_min_nz": NORMAL_MIN_NZ,
            "usm_sigma": usm_sigma,
        },
        "summary": summary,
        "conversions": conversions,
        "metal_dielectric_stem_splits": metal_splits,
        "reused_existing_rmao": reused,
        "missing_sources": missing,
        "collision_renames": collision_moves,
        "target_collisions": target_collisions,
        "already_rmao_refs": by_class["already_rmao"],
        "translucent_same_as_diffuse_refs": by_class["translucent_same_as_diffuse"],
        "intrinsic_rewrites": {
            "_black->_defaultRmao": by_class["intrinsic_black"],
            "_white->" + WHITE_TARGET_STEM: by_class["intrinsic_white"],
            "keep": by_class["intrinsic_keep"],
        },
        "unhandled_intrinsics": by_class["intrinsic_unknown"],
        "image_programs_skipped": by_class["image_program"],
        "bad_tokens": by_class["bad_token"],
        "mtr_changes": [{"mtr": d.rel, "origin": d.origin, "edits": n} for d, _, n in mtr_out],
        "mtr_written": written_mtr,
        "mtr_overrides_preserved": [
            {"mtr": o["rel"], "origin": o["origin"], "overridden_decls": o["overridden_decls"],
             "conflicting_mtrs": o["conflicting_mtrs"]}
            for o in preserved_overrides
        ],
        "mtr_overrides_written": written_overrides,
        "fs_actions": actions,
        "refusals": refusals,
        "failures": failures,
    }
    if args.manifest:
        _write_manifest(args.manifest, manifest, out_root, args)
    if refusals:
        return 3
    if failures or target_collisions:
        return 1
    return 0


def _write_manifest(path: str, manifest: dict, out_root: Optional[str], args) -> None:
    path = os.path.abspath(path)
    data = (json.dumps(manifest, indent=1, sort_keys=False, default=str) + "\n").encode("utf-8")
    if args.dry_run and out_root and os.path.commonpath([path, out_root]) == out_root:
        log("dry run: manifest would be written to %s (printing location only)" % path)
        return
    if out_root and os.path.commonpath([path, os.path.abspath(out_root)]) == os.path.abspath(out_root):
        w = SafeWriter(out_root, args.materialize_overlay, dry_run=False)
        p = w.prepare_file(os.path.relpath(path, out_root).replace(os.sep, "/"))
        write_file_nofollow(out_root, p, data)
    else:
        d = os.path.dirname(path)
        os.makedirs(d, exist_ok=True)
        st = _lstat(path)
        if st is not None and stat.S_ISLNK(st.st_mode):
            raise RefusedError("manifest path %s is a symlink" % path)
        write_file_nofollow(d, path, data)
    log("manifest written: %s" % path)


# ----------------------------------------------------------------------------------------
# --verify
# ----------------------------------------------------------------------------------------
def run_verify(args) -> int:
    roots = []
    if args.out_dir:
        roots.append(os.path.abspath(args.out_dir))
    roots.append(os.path.abspath(args.game_dir))
    roots += [os.path.abspath(b) for b in (args.base_dir or [])]
    log("verify: indexing %s" % ", ".join(roots))
    vfs = VFS(roots, skip_dirs=CLEAN_SOURCE_SKIP_DIRS)
    scan = [0, 1] if args.out_dir else [0]
    docs = load_mtr_docs(vfs, scan, include_packed=not args.loose_mtr_only)
    fails, allowed_missing, warnings_ = [], [], []
    ok = 0
    exist_cache: Dict[str, bool] = {}

    def exists(stem):
        if stem not in exist_cache:
            exist_cache[stem] = vfs.exists(stem) is not None
        return exist_cache[stem]

    for d in docs:
        for r in d.refs:
            decl = d.decls[r.decl_index] if 0 <= r.decl_index < len(d.decls) else None
            loc = ref_location(d, r)
            if r.bad_token or r.img is None:
                fails.append(dict(loc, reason="unparseable specular stage/token" + (": " + r.note if r.note else "")))
                continue
            if r.is_program:
                fails.append(dict(loc, reason="image program in a specular stage (not convertible)"))
                continue
            stem, _ = normalize_image(r.img)
            legacy_kw = not r.rmao_keyword
            if stem.startswith("_"):
                if stem in VERIFY_OK_INTRINSICS:
                    ok += 1
                    if legacy_kw:
                        warnings_.append(dict(loc, reason="legacy keyword on an RMAO intrinsic"))
                else:
                    fails.append(dict(loc, reason="intrinsic %s is not an RMAO image" % r.img))
                continue
            rmao_name = is_already_rmao_stem(stem)
            if decl is not None and is_character_or_monster_decl(decl.name, stem) and "_metal_rmao" in stem:
                fails.append(dict(loc, reason="character/monster decl points to _metal_rmao (must be dielectric)"))
                continue
            if legacy_kw and not rmao_name:
                if exists(stem):
                    fails.append(dict(loc, reason="legacy specular image (not _rmao/_rmaod)"))
                elif args.allow_missing:
                    allowed_missing.append(loc)
                else:
                    fails.append(dict(loc, reason="legacy specular image is missing (unshipped)"))
                continue
            if not exists(stem):
                if args.allow_missing:
                    allowed_missing.append(loc)
                else:
                    fails.append(dict(loc, reason="RMAO image missing"))
                continue
            ok += 1
            if legacy_kw:
                warnings_.append(dict(loc, reason="legacy keyword with an _rmao image"))
    log("verify: %d .mtr files, %d specular refs OK, %d failures, %d allowed-missing, %d warnings"
        % (len(docs), ok, len(fails), len(allowed_missing), len(warnings_)))
    show = fails if _VERBOSE else fails[:40]
    for f in show:
        log("  FAIL %s:%d [%s %s] %s" % (f["mtr"], f["line"], f["keyword"], f["image"], f["reason"]))
    if len(show) < len(fails):
        log("  ... %d more (use --verbose)" % (len(fails) - len(show)))
    if allowed_missing:
        uniq = sorted(set(normalize_image(m["image"])[0] for m in allowed_missing))
        log("  allowed missing (unshipped) images: %d refs, %d unique stems" % (len(allowed_missing), len(uniq)))
    if args.manifest:
        rep = {"tool": "convert_legacy_spec_to_rmao.py --verify", "roots": roots, "ok": ok, "failures": fails,
               "allowed_missing": allowed_missing, "warnings": warnings_}
        p = os.path.abspath(args.manifest)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        write_file_nofollow(os.path.dirname(p), p, (json.dumps(rep, indent=1) + "\n").encode())
        log("verify report written: %s" % p)
    return 1 if fails else 0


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
            if _VERBOSE:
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


# ========================================================================================
# main
# ========================================================================================
def build_arg_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        description="Doom 3 / RBDOOM-3-BFG PBR Asset Repacker (2x spec->RMAO, glass SSR, diffuse+normal).",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__.split("Typical use")[0],
    )
    ap.add_argument("--game-dir", help="primary asset tree to scan (materials/*.mtr + images)")
    ap.add_argument("--base-dir", action="append", default=[],
                    help="additional VFS image search root, searched after --game-dir (repeatable)")
    ap.add_argument("--out-dir", help="non-destructive overlay output dir (textures/, models/, materials/)")
    ap.add_argument("--in-place", action="store_true", help="write into --game-dir itself (explicit opt-in)")
    ap.add_argument("--force", action="store_true",
                    help="with --in-place: allow overwriting existing non-manifest .tga/.png files "
                         "(still refuses target == source)")
    ap.add_argument("--materialize-overlay", action="store_true",
                    help="replace symlinked dirs under the output root with real dirs of child symlinks and "
                         "unlink symlinked targets before writing (link targets are never mutated)")
    ap.add_argument("--emit-mtr", action="store_true",
                    help="write rewritten .mtr files (and preserve higher-priority .pk4 materials/_*.mtr overrides)")

    # Repack stage selectors
    ap.add_argument("--all", action="store_true",
                    help="enable --repack-spec, --repack-glass, and --repack-diffuse-normals")
    ap.add_argument("--repack-spec", action="store_true",
                    help="repack legacy specular maps to RMAO (direct 2x + Def D metal + rune decal fix)")
    ap.add_argument("--repack-glass", action="store_true",
                    help="mark eligible generic-cubemap translucent glass materials with 'glass' and 'ssr' (preserving retail alpha/reflect/filter stages)")
    ap.add_argument("--repack-diffuse-normals", action="store_true",
                    help="repack legacy diffuse (+15%% alpha-safe USM) & normal maps (+15%% USM +15%% depth + prebaked programs)")

    # Metallic & roughness curve control
    metal_grp = ap.add_mutually_exclusive_group()
    metal_grp.add_argument("--no-metallic", dest="no_metallic", action="store_true", default=None,
                           help="force G = 0 dielectric everywhere (default)")
    metal_grp.add_argument("--with-metallic", dest="no_metallic", action="store_false", default=argparse.SUPPRESS,
                           help="enable Def D metallic classification + strict char/monster dielectric override")
    ap.add_argument("--metallic-mode", choices=("auto", "none"), default="none",
                    help="metallic classification mode: none (pure dielectric PBR, default) or auto (Def D + char/monster override)")
    ap.add_argument("--roughness-curve", choices=SPEC_ROUGHNESS_CURVES, default=DEFAULT_ROUGHNESS_CURVE,
                    help="specular luminance -> RMAO.r roughness preset (default cal_pbr): "
                         "linear_2x=(1-2s), sq_2x=(1-2s)^2, linear_35x=(1-3.5s), sq_25x=(1-2.5s)^2, sq_3x=(1-3s)^2, "
                         "cal_pbr=clamp(0.92-0.64*(1.6*lum)^0.85,0.28,0.96)")
    ap.add_argument("--metal-ramp", type=float, default=0.3,
                    help="deprecated compatibility flag (ignored by direct 2x spec->RMAO formula)")

    # Diffuse / Normal DSP knobs
    ap.add_argument("--diffuse-usm-amount", type=float, default=0.15, help="diffuse unsharp mask strength (default 0.15)")
    ap.add_argument("--normal-usm-amount", type=float, default=0.15, help="normal map unsharp mask strength (default 0.15)")
    ap.add_argument("--normal-depth-scale", type=float, default=1.15, help="normal map XY slope scale (default 1.15)")
    ap.add_argument("--usm-sigma", type=float, default=1.0, help="Gaussian sigma for unsharp mask (default 1.0)")
    ap.add_argument("--png-compress-level", type=int, default=3, help="zlib PNG compression level 0..9 (default 3)")

    ap.add_argument("--manifest", help="write a JSON manifest / verify report here")
    ap.add_argument("--verify", action="store_true", help="verify-only mode: check every active specular ref")
    ap.add_argument("--allow-missing", action="store_true", help="--verify: report but do not fail on missing images")
    ap.add_argument("--dry-run", action="store_true", help="plan and report, write nothing")
    ap.add_argument("--probe-decode", action="store_true",
                    help="with --dry-run: also decode + convert every source in memory (no writes)")
    ap.add_argument("--loose-mtr-only", action="store_true",
                    help="ignore materials/*.mtr that exist only inside .pk4 / .resources of --game-dir")
    ap.add_argument("--workers", "--jobs", dest="jobs", type=int, default=max(1, min(16, os.cpu_count() or 1)),
                    help="worker processes for parallel repacking (default min(16, cpu_count))")
    ap.add_argument("--self-test", action="store_true", help="run the built-in test-suite")
    ap.add_argument("--verbose", "-v", action="store_true")
    return ap


def main(argv: Optional[Sequence[str]] = None) -> int:
    global _VERBOSE
    ap = build_arg_parser()
    args = ap.parse_args(argv)
    _VERBOSE = args.verbose
    if args.self_test:
        return run_self_test()
    if not args.game_dir:
        ap.error("--game-dir is required")
    if args.verify:
        return run_verify(args)
    try:
        return run_convert(args)
    except RefusedError as e:
        log("REFUSED: %s" % e)
        return 3


if __name__ == "__main__":
    sys.dont_write_bytecode = True
    try:
        sys.exit(main())
    except BrokenPipeError:  # e.g. piped into head
        try:
            sys.stdout = open(os.devnull, "w")
        except OSError:
            pass
        sys.exit(141)
