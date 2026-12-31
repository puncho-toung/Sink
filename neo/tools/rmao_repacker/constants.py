from __future__ import annotations

import re
import sys
from typing import Optional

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
_CLI_DOC = ""


def is_verbose() -> bool:
    return _VERBOSE


def set_verbose(val: bool) -> None:
    global _VERBOSE
    _VERBOSE = bool(val)


def get_cli_doc() -> str:
    return _CLI_DOC


def set_cli_doc(doc: Optional[str]) -> None:
    global _CLI_DOC
    _CLI_DOC = doc or ""


def log(msg: str) -> None:
    sys.stdout.write(msg + "\n")
    sys.stdout.flush()


def vlog(msg: str) -> None:
    if _VERBOSE:
        log(msg)


def warn(msg: str) -> None:
    sys.stderr.write("WARNING: " + msg + "\n")


