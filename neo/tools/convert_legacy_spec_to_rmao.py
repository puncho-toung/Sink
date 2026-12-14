#!/usr/bin/env python3
"""
convert_legacy_spec_to_rmao.py  --  WP-DROP-LEGACY-PBR offline converter
========================================================================

Standalone (Python 3 stdlib + PIL + numpy, ZERO dependency on the compiled engine)
converter that turns legacy Doom 3 / BFG gamma-space specular maps into real PBR
`_rmao` textures (R = roughness, G = metallic, B = AO, A = 255) and surgically
rewrites `.mtr` decls to point at them, so legacy maps stay playable once the
runtime renderer becomes PBR-only.

The pixel math is an exact, vectorized port of `PBRFromSpecmap` in
`neo/shaders/BRDF.inc.hlsl` (the MS_LIVE / metal-ramp arm), so a converted map looks
like the legacy map did under the old `USE_PBR=0` KENNY_PBR interaction path.

Typical use
-----------
  # read-only census / sanity check
  convert_legacy_spec_to_rmao.py --game-dir NecroGameBuild/base --dry-run

  # non-destructive overlay (textures/, models/, materials/ + manifest)
  convert_legacy_spec_to_rmao.py --game-dir NecroGameBuild/base --out-dir /path/overlay \
      --emit-mtr --manifest /path/overlay/rmao_manifest.json --jobs 16

  # a mod tree on top of the stock tree; the mod dir symlinks into the stock tree
  convert_legacy_spec_to_rmao.py --game-dir owedfarm/base --base-dir NecroGameBuild/base \
      --in-place --materialize-overlay --emit-mtr

  # check the result (an --out-dir overlay shadows the game dir when given)
  convert_legacy_spec_to_rmao.py --game-dir NecroGameBuild/base --out-dir /path/overlay --verify --allow-missing

  convert_legacy_spec_to_rmao.py --self-test

Rules (see the plan, briefs/pbr-bc7-slots-plan.md §0.1)
-------------------------------------------------------
* Recognized legacy forms: `specularmap <img>`, `{ ... blend specularmap ... map <img> ... }`,
  `specularmap2 <img>`. Already-PBR forms (`rmaomap`, `pbrmap`, `reflectionmap`, `rmaomap2`,
  `pbrmap2`, `blend rmaomap`) are recognized and left alone.
* Only the keyword token and the image token are rewritten; every other byte (comments,
  CRLF, tabs, modifiers such as `vertexColor`, `scroll`, `if (...)`) is preserved.
  Tokens inside `//` / `/* */` comments and `"..."` strings are never touched.
* `_black` -> `_defaultRmao`; `_white` -> generated `textures/converted/white_spec_rmao.png`;
  `_chromeSpec` / `_plasticSpec` / `_defaultRmao` keep their name (keyword upgraded only).
  Stems that already carry `_rmao` / `_rmaod` (the engine's own `FindText( "_rmao" )`
  classification in Material.cpp) are never pixel-converted; only the keyword is upgraded.
* Image programs (`makeintensity( ... )` etc.) are skipped with a warning.
* Target naming: `<x>_s` -> `<x>_rmao.png`, other stems `<y>` -> `<y>_rmao.png`, unless
  `<y>_s` is also a referenced specular stem, then `<y>` -> `<y>_spec_rmao.png`
  (senetemp.mtr: `dm_laser` vs `dm_laser_s`). Remaining collisions get numbered
  `_spec<N>_rmao`. All keys are lowercase with `/` separators.
* If the target stem already exists in the VFS (an authored companion `_rmao`, which the
  engine's `Image_files.cpp` `_s -> _rmao` hack was already picking up), it is reused.
* Unshipped (missing) sources are reported in the manifest and their refs left untouched.

NOTE on enum values: they are taken from the engine headers (Image.h `textureFormat_t`,
`textureColor_t`, `textureUsage_t`, `textureType_t`), not from any prose:
FMT_RGBA8 = 1, FMT_XRGB8 = 2, FMT_ALPHA = 3, FMT_L8A8 = 4, FMT_LUM8 = 5, FMT_INT8 = 6,
FMT_DXT1 = 7, FMT_DXT5 = 8, FMT_RGB565 = 12; CFM_YCOCG_DXT5 = 2.
"""

from __future__ import annotations

import argparse
import bisect
import concurrent.futures
import io
import json
import math
import os
import re
import stat
import struct
import sys
import tempfile
import time
import zipfile
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Sequence, Tuple

try:
    import numpy as np
except ImportError:  # pragma: no cover
    sys.stderr.write("convert_legacy_spec_to_rmao.py: numpy is required (pip install numpy)\n")
    raise
try:
    from PIL import Image
except ImportError:  # pragma: no cover
    sys.stderr.write("convert_legacy_spec_to_rmao.py: Pillow is required (pip install pillow)\n")
    raise

TOOL_VERSION = "1.0"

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
FMT_NAMES = {0: "FMT_NONE", 1: "FMT_RGBA8", 2: "FMT_XRGB8", 3: "FMT_ALPHA", 4: "FMT_L8A8", 5: "FMT_LUM8",
             6: "FMT_INT8", 7: "FMT_DXT1", 8: "FMT_DXT5", 9: "FMT_DEPTH", 10: "FMT_X16", 11: "FMT_Y16_X16",
             12: "FMT_RGB565", 20: "FMT_BC6H", 21: "FMT_BC7", 25: "FMT_BC7_SRGB"}
SUPPORTED_BIMAGE_FORMATS = {FMT_RGBA8, FMT_XRGB8, FMT_ALPHA, FMT_L8A8, FMT_LUM8, FMT_INT8, FMT_DXT1, FMT_DXT5,
                            FMT_RGB565}

CFM_DEFAULT, CFM_NORMAL_DXT5, CFM_YCOCG_DXT5, CFM_GREEN_ALPHA = 0, 1, 2, 3

DTT_CUBIC = 2  # textureType_t: DTT_DISABLED, DTT_2D, DTT_CUBIC, DTT_2D_ARRAY

# textureUsage_t indices used in generated .bimage names ( "#__%02d%02d" usage, cube )
TD_SPECULAR, TD_DIFFUSE, TD_DEFAULT, TD_BUMP, TD_FONT, TD_LIGHT = 0, 1, 2, 3, 4, 5
TD_LOOKUP_TABLE_MONO, TD_LOOKUP_TABLE_ALPHA, TD_LOOKUP_TABLE_RGB1, TD_LOOKUP_TABLE_RGBA = 6, 7, 8, 9
TD_SPECULAR_PBR_RMAO, TD_SPECULAR_PBR_RMAOD = 12, 13
# preference when falling back across usages for a *legacy specular* source. TD_BUMP (normal
# encodings), TD_COVERAGE (alpha only), TD_LOOKUP_TABLE_ALPHA and RT usages are never used.
BIMAGE_USAGE_PREFERENCE = [TD_SPECULAR, TD_DIFFUSE, TD_DEFAULT, TD_LIGHT, TD_LOOKUP_TABLE_RGBA,
                           TD_LOOKUP_TABLE_RGB1, TD_LOOKUP_TABLE_MONO]

IMAGE_EXTS = (".png", ".tga", ".jpg", ".jpeg", ".dds", ".bmp")
STRIPPABLE_EXTS = IMAGE_EXTS + (".exr", ".hdr")
# engine loader order when the named extension is missing ( Image_files.cpp imageLoaders[] ),
# then the extras only this tool can read
EXT_FALLBACK_ORDER = [".png", ".tga", ".jpg", ".jpeg", ".dds", ".bmp"]

# ----------------------------------------------------------------------------------------
# material keyword tables
# ----------------------------------------------------------------------------------------
LEGACY_SHORTHAND = {"specularmap": "rmaomap", "specularmap2": "rmaomap2"}
RMAO_SHORTHAND = {"rmaomap", "pbrmap", "reflectionmap", "rmaomap2", "pbrmap2"}
SHORTHAND2 = {"specularmap2", "rmaomap2", "pbrmap2"}
BLEND_SPEC_LEGACY = "specularmap"
BLEND_SPEC_RMAO = {"rmaomap"}  # Material.cpp ParseBlend accepts only specularmap / rmaomap

INTRINSIC_KEEP = {"_chromespec": "_chromeSpec", "_plasticspec": "_plasticSpec", "_defaultrmao": "_defaultRmao"}
WHITE_TARGET_STEM = "textures/converted/white_spec_rmao"
VERIFY_OK_INTRINSICS = set(INTRINSIC_KEEP)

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
# 1. PBRFromSpecmap ( BRDF.inc.hlsl ) -- vectorized
# ========================================================================================
def smoothstep(e0: float, e1: float, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def pbr_from_specmap(rgb_u8: "np.ndarray", metal_ramp: float = 0.3, no_metallic: bool = False) -> "np.ndarray":
    """(..., 3+) uint8 gamma-space specular -> (..., 4) uint8 RMAO ( R roughness, G metallic, B 255, A 255 )."""
    spec = rgb_u8[..., :3].astype(np.float64) / 255.0
    spec_lum = 0.2125 * spec[..., 0] + 0.7154 * spec[..., 1] + 0.0721 * spec[..., 2]  # LUMINANCE_SRGB
    contrast_mid = 0.214
    contrast_amount = 2.0
    contrast = np.clip((spec_lum - contrast_mid) / (1.0 - contrast_mid), 0.0, 1.0) \
        + np.clip(spec_lum / contrast_mid, 0.0, 1.0) - 1.0
    f0y = 0.04 * np.exp2(contrast_amount * contrast)
    c = 2.0 * spec_lum
    linear_brightness = np.where(c <= 0.04045, c / 12.92, np.power((c + 0.055) / 1.055, 2.4))  # Linear1
    spec_pow = np.maximum(0.0, (8.0 * linear_brightness) / f0y - 2.0)
    roughness_bl = np.sqrt(2.0 / (spec_pow + 2.0))
    glossiness = np.clip(1.0 - roughness_bl, 0.0, 1.0)
    if no_metallic:
        metallic = np.zeros_like(glossiness)
    else:
        metal_w = min(max(float(metal_ramp), 0.0), 0.3)
        if metal_w > 0.0:
            metallic = smoothstep(0.7 - metal_w, 0.7 + metal_w, glossiness)
        else:
            metallic = (glossiness >= 0.7).astype(np.float64)  # step( 0.7, glossiness )
    roughness = np.clip(np.sqrt(roughness_bl), 0.045, 1.0)
    out = np.empty(spec.shape[:-1] + (4,), dtype=np.uint8)
    out[..., 0] = np.floor(roughness * 255.0 + 0.5).astype(np.uint8)
    out[..., 1] = np.floor(np.clip(metallic, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)
    out[..., 2] = 255
    out[..., 3] = 255
    return out


def pbr_from_specmap_scalar(r: int, g: int, b: int, metal_ramp: float = 0.3, no_metallic: bool = False):
    """line-by-line scalar port of the HLSL, used by --self-test as the reference"""
    sr, sg, sb = r / 255.0, g / 255.0, b / 255.0
    spec_lum = 0.2125 * sr + 0.7154 * sg + 0.0721 * sb
    sat = lambda v: min(max(v, 0.0), 1.0)  # noqa: E731
    contrast = sat((spec_lum - 0.214) / (1 - 0.214))
    contrast += sat(spec_lum / 0.214) - 1.0
    f0y = 0.04 * (2.0 ** (2.0 * contrast))
    c = 2.0 * spec_lum
    lin = c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4
    spec_pow = max(0.0, ((8 * lin) / f0y) - 2.0)
    rough = math.sqrt(2.0 / (spec_pow + 2.0))
    gloss = sat(1.0 - rough)
    if no_metallic:
        metal = 0.0
    else:
        w = min(max(metal_ramp, 0.0), 0.3)
        if w > 0.0:
            t = sat((gloss - (0.7 - w)) / ((0.7 + w) - (0.7 - w)))
            metal = t * t * (3.0 - 2.0 * t)
        else:
            metal = 1.0 if gloss >= 0.7 else 0.0
    rough = min(max(math.sqrt(rough), 0.045), 1.0)
    return int(math.floor(rough * 255.0 + 0.5)), int(math.floor(metal * 255.0 + 0.5)), 255, 255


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


def decode_bimage(data: bytes) -> Tuple["np.ndarray", BImageInfo]:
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
        px, info = decode_bimage(data)
        return px, "bimage v%d %s%s %dx%d" % (info.version, FMT_NAMES.get(info.fmt, str(info.fmt)),
                                             " YCoCg" if info.color_fmt == CFM_YCOCG_DXT5 else "",
                                             px.shape[1], px.shape[0])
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


# a source descriptor is a plain tuple ( picklable for worker processes ):
#   ( "loose", abs_path )   ( "pk4", zip_path, member )   ( "res", res_path, offset, length, name )
_ZIP_CACHE: Dict[str, zipfile.ZipFile] = {}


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
    if desc[0] == "loose":
        with open(desc[1], "rb") as fh:
            return fh.read(n)
    return read_source(desc)[:n]


def describe_source(desc: tuple) -> str:
    if desc[0] == "loose":
        return desc[1]
    if desc[0] == "pk4":
        return "%s:%s" % (desc[1], desc[2])
    return "%s:%s" % (desc[1], desc[4])


def desc_ext(desc: tuple) -> str:
    name = desc[1] if desc[0] == "loose" else (desc[2] if desc[0] == "pk4" else desc[4])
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


class VFS:
    """case-insensitive multi-root virtual file system over loose files, .pk4 and .resources"""

    def __init__(self, roots: Sequence[str], skip_dirs: Sequence[str] = ()):
        self.roots = [os.path.abspath(r) for r in roots]
        self.skip_dirs = set(d.lower() for d in skip_dirs)
        # stem -> [ ( root_index, tier, ext, desc ) ] in insertion ( = priority ) order
        self.images: Dict[str, List[tuple]] = {}
        # stem -> [ ( root_index, usage, cube, suffix, desc ) ]
        self.bimages: Dict[str, List[tuple]] = {}
        # lower relpath -> [ ( root_index, desc, display_relpath ) ] for materials/*.mtr
        self.mtrs: Dict[str, List[tuple]] = {}
        self.stats = {"loose_images": 0, "pk4": 0, "pk4_images": 0, "resources": 0, "resources_entries": 0,
                      "bimages": 0, "mtr": 0, "errors": []}
        for i, r in enumerate(self.roots):
            self._index_root(i, r)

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
        self.bimages.setdefault(stem, []).append((ri, int(m.group("usage")), int(m.group("cube")),
                                                  m.group("suffix"), desc))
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
        pk4s, resources, seen = [], [], set()
        for dirpath, dirnames, filenames in os.walk(root, followlinks=True):
            real = os.path.realpath(dirpath)
            if real in seen:
                dirnames[:] = []
                continue
            seen.add(real)
            rel_dir = os.path.relpath(dirpath, root)
            rel_dir = "" if rel_dir == "." else rel_dir.replace(os.sep, "/")
            if rel_dir == "":
                dirnames[:] = [d for d in dirnames if d.lower() not in self.skip_dirs
                               and not d.lower().startswith("renderprogs")]
            dirnames.sort()
            for fn in sorted(filenames):
                rel = (rel_dir + "/" + fn) if rel_dir else fn
                low = norm_key(rel)
                full = os.path.join(dirpath, fn)
                if low.endswith(".pk4"):
                    pk4s.append(full)
                elif low.endswith(".resources"):
                    resources.append((low, full))
                elif low.endswith(IMAGE_EXTS) or low.endswith(".bimage") or low.endswith(".mtr"):
                    self._add_entry(low, ri, TIER_LOOSE, ("loose", full), rel)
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
    def bimage_candidates(self, stem: str, ri: int) -> List[tuple]:
        out = []
        for (r, usage, cube, suffix, desc) in self.bimages.get(stem, ()):
            if r != ri or cube != 0 or usage not in BIMAGE_USAGE_PREFERENCE:
                continue
            # prefer the plain name, then the MS mip-filter variants ( _m1 ... )
            rank = (BIMAGE_USAGE_PREFERENCE.index(usage), 0 if suffix == "" else 1 if suffix.startswith("_m") else 2)
            out.append((rank, usage, suffix, desc))
        out.sort(key=lambda t: t[0])
        return out

    def resolve(self, stem: str, want_ext: str = ".tga", probe: bool = True) -> Optional[dict]:
        """VFS order: for each root ( game dir, then base dirs ): loose -> pk4/resources images -> bimage"""
        order = [want_ext or ".tga"] + [e for e in EXT_FALLBACK_ORDER if e != want_ext] + [".dds_legacy"]
        cands = self.images.get(stem, ())
        for ri in range(len(self.roots)):
            for tier in (TIER_LOOSE, TIER_PK4):
                hits = [c for c in cands if c[0] == ri and c[1] == tier]
                if hits:
                    hits.sort(key=lambda c: order.index(c[2]) if c[2] in order else 99)
                    c = hits[0]
                    return {"desc": c[3], "root": self.roots[ri], "tier": TIER_NAMES[tier],
                            "ext": ".dds" if c[2] == ".dds_legacy" else c[2]}
            for rank, usage, suffix, desc in self.bimage_candidates(stem, ri):
                if probe:
                    try:
                        info = parse_bimage_header(read_source_head(desc, BIMAGE_HEADER.size))
                    except Exception:  # noqa: BLE001
                        continue
                    if info.fmt not in SUPPORTED_BIMAGE_FORMATS:
                        continue
                    if info.color_fmt not in (CFM_DEFAULT, CFM_YCOCG_DXT5):
                        continue
                    if info.color_fmt == CFM_YCOCG_DXT5 and info.fmt != FMT_DXT5:
                        continue
                    return {"desc": desc, "root": self.roots[ri], "tier": "bimage", "ext": ".bimage",
                            "usage": usage, "suffix": suffix, "format": FMT_NAMES.get(info.fmt, info.fmt),
                            "color_format": info.color_fmt, "bimage_version": info.version,
                            "width": info.width, "height": info.height}
                return {"desc": desc, "root": self.roots[ri], "tier": "bimage", "ext": ".bimage",
                        "usage": usage, "suffix": suffix}
        return None

    def exists(self, stem: str) -> Optional[dict]:
        """any image or any .bimage ( any usage ) for the stem: what the engine could load"""
        r = self.resolve(stem, probe=False)
        if r is not None:
            return r
        for (ri, usage, cube, suffix, desc) in self.bimages.get(stem, ()):
            return {"desc": desc, "root": self.roots[ri], "tier": "bimage", "ext": ".bimage", "usage": usage}
        return None


# ========================================================================================
# 4. comment / quote faithful .mtr lexer + surgical rewriter
# ========================================================================================
TOKEN_RE = re.compile(
    r"""(?P<ws>[ \t\r\n\v\f]+)
      | (?P<lc>//[^\n]*)
      | (?P<bc>/\*.*?(?:\*/|\Z))
      | (?P<str>"[^"\n]*(?:"|(?=\n)|\Z))
      | (?P<punct>[{}(),;])
      | (?P<word>(?:[^ \t\r\n\v\f{}(),;"/]|/(?![/*]))+)
    """, re.S | re.X)
LEXER_NAME_RE = re.compile(r"^[A-Za-z_/\\.][A-Za-z0-9_/\\:.]*$")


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


def _image_operand(toks: List[Tok], j: int):
    """-> ( tok | None, is_program, bad )"""
    if j >= len(toks) or toks[j].kind == "punct":
        return None, False, True
    t = toks[j]
    if j + 1 < len(toks) and toks[j + 1].kind == "punct" and toks[j + 1].text == "(":
        return t, True, False
    if "(" in t.value or ")" in t.value:
        return t, True, False
    if t.kind == "word" and not LEXER_NAME_RE.match(t.value):
        return t, False, True
    if t.kind == "str" and (t.value.strip() == "" or any(ch.isspace() for ch in t.value)):
        return t, False, True
    return t, False, False


def parse_mtr(text: str) -> Tuple[List[SpecRef], List[str]]:
    toks = tokenize(text)
    refs: List[SpecRef] = []
    warnings: List[str] = []
    depth = 0
    stage: Optional[List[int]] = None
    stage_open_line = 0
    i = 0
    n = len(toks)
    while i < n:
        t = toks[i]
        if t.kind == "punct" and t.text == "{":
            depth += 1
            if depth == 2:
                stage = []
                stage_open_line = t.line
            i += 1
            continue
        if t.kind == "punct" and t.text == "}":
            if depth == 2 and stage is not None:
                _process_stage(toks, stage, stage_open_line, refs, warnings)
                stage = None
            depth = max(0, depth - 1)
            i += 1
            continue
        if depth >= 2:
            if stage is not None:
                stage.append(i)
            i += 1
            continue
        if depth == 1 and t.kind == "word":
            low = t.text.lower()
            if low in LEGACY_SHORTHAND or low in RMAO_SHORTHAND:
                op, prog, bad = _image_operand(toks, i + 1)
                r = SpecRef(form="shorthand2" if low in SHORTHAND2 else "shorthand", keyword=t.text,
                            kw_span=(t.start, t.end), line=t.line, rmao_keyword=low in RMAO_SHORTHAND)
                if op is not None:
                    r.img, r.img_span, r.img_line = op.value, op.value_span, op.line
                r.is_program, r.bad_token = prog, bad
                refs.append(r)
                i += 2 if op is not None else 1
                continue
        i += 1
    if depth != 0:
        warnings.append("unbalanced braces at EOF (depth %d)" % depth)
    return refs, warnings


def _process_stage(toks: List[Tok], idxs: List[int], open_line: int, refs: List[SpecRef], warnings: List[str]) -> None:
    blend_tok = None
    maps = []
    for k, ti in enumerate(idxs):
        t = toks[ti]
        if t.kind != "word":
            continue
        low = t.text.lower()
        if low == "blend" and k + 1 < len(idxs):
            nt = toks[idxs[k + 1]]
            if nt.kind == "word" and nt.text.lower() in ({BLEND_SPEC_LEGACY} | BLEND_SPEC_RMAO):
                blend_tok = nt
        elif low == "map" and k + 1 < len(idxs):
            maps.append(k)
    if blend_tok is None:
        return
    r = SpecRef(form="stage", keyword=blend_tok.text, kw_span=(blend_tok.start, blend_tok.end), line=blend_tok.line,
                rmao_keyword=blend_tok.text.lower() in BLEND_SPEC_RMAO, stage_line=open_line)
    if not maps:
        r.bad_token = True
        r.note = "specular stage without a map"
    else:
        if len(maps) > 1:
            warnings.append("line %d: specular stage with %d 'map' keywords, the last one wins" % (open_line, len(maps)))
        k = maps[-1]
        # the operand may run past the stage token list only for an image program; use the full stream
        ti = idxs[k + 1]
        op, prog, bad = _image_operand(toks, ti)
        if op is not None:
            r.img, r.img_span, r.img_line = op.value, op.value_span, op.line
        r.is_program, r.bad_token = prog, bad
    refs.append(r)


def apply_edits(text: str, edits: List[Tuple[int, int, str]]) -> str:
    edits = sorted(edits, key=lambda e: e[0])
    for a, b in zip(edits, edits[1:]):
        if a[1] > b[0]:
            raise ValueError("overlapping edits %r %r" % (a, b))
    out = []
    pos = 0
    for s, e, rep in edits:
        out.append(text[pos:s])
        out.append(rep)
        pos = e
    out.append(text[pos:])
    return "".join(out)


# ========================================================================================
# 5. classification + planning
# ========================================================================================
def normalize_image(img: str) -> Tuple[str, str]:
    """-> ( lowercase stem key, lowercase ext or '' )"""
    return strip_image_ext(norm_key(img.strip()))


def is_already_rmao_stem(stem: str) -> bool:
    base = stem.rsplit("/", 1)[-1]
    # engine classification: Material.cpp FindText( imageName, "_rmao" ) ( covers _rmao, _rmaod, _rmaomap )
    return base.endswith("_rmao") or base.endswith("_rmaod") or "_rmao" in base


def classify_ref(r: SpecRef) -> str:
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
    final = {}
    for s, t in mapping.items():
        final.setdefault(t, []).append(s)
    remaining = [{"target": t, "sources": v} for t, v in final.items() if len(v) > 1]
    if remaining:
        raise RuntimeError("unresolvable target collisions: %r" % remaining[:5])
    return mapping, resolved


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
        refs, warns = parse_mtr(text)
        docs.append(MtrDoc(key, rel, display if desc[0] != "loose" else desc[1], raw, text, refs, warns,
                           packed=desc[0] != "loose"))
    return docs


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
        self._planned_dirs: set = set()  # dry run: dirs that would have been created / materialized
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
                        return os.path.join(cur, e)  # reuse an existing mixed-case directory
            except OSError:
                pass
        return p

    def prepare_dir(self, rel_dir: str) -> str:
        """walks / creates rel_dir under root; returns the absolute directory"""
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
        """checks / prepares the target ( after prepare_dir ); returns its absolute path"""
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
    """write-time re-check: no component between root and path may be a symlink"""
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
    """tmp file via O_CREAT | O_EXCL | O_NOFOLLOW in the target dir, then an atomic rename over the target
    ( rename replaces a directory entry, it never follows a link )"""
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
# 7. conversion worker
# ========================================================================================
def encode_png(rgba: "np.ndarray") -> bytes:
    bio = io.BytesIO()
    Image.fromarray(rgba, "RGBA").save(bio, format="PNG", optimize=False, compress_level=6)
    return bio.getvalue()


def convert_job(job: dict) -> dict:
    """runs in a worker; job = { desc | solid, ext, out_root, out_path, write, metal_ramp, no_metallic }"""
    res = {"target": job["target"], "ok": False}
    try:
        if job.get("solid") is not None:
            rgb = np.full((8, 8, 4), 255, np.uint8)
            rgb[..., :3] = np.array(job["solid"], np.uint8)
            desc = "solid %r" % (tuple(job["solid"]),)
        else:
            data = read_source(job["desc"])
            rgb, desc = decode_image_bytes(data, job["ext"])
        rmao = pbr_from_specmap(rgb, job["metal_ramp"], job["no_metallic"])
        res.update(decoded=desc, width=int(rmao.shape[1]), height=int(rmao.shape[0]),
                   mean_roughness=round(float(rmao[..., 0].mean()) / 255.0, 4),
                   metallic_fraction=round(float((rmao[..., 1] >= 128).mean()), 4))
        if job["write"]:
            write_file_nofollow(job["out_root"], job["out_path"], encode_png(rmao))
            res["written"] = job["out_path"]
        res["ok"] = True
    except Exception as e:  # noqa: BLE001
        res["error"] = "%s: %s" % (type(e).__name__, e)
    return res


# ========================================================================================
# 8. driver
# ========================================================================================
def ref_location(doc: MtrDoc, r: SpecRef) -> dict:
    return {"mtr": doc.rel, "line": r.line, "form": r.form, "keyword": r.keyword, "image": r.img}


def run_convert(args) -> int:
    t0 = time.time()
    game_dir = os.path.abspath(args.game_dir)
    base_dirs = [os.path.abspath(b) for b in (args.base_dir or [])]
    write_mode = bool(args.out_dir or args.in_place)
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

    log("indexing VFS roots: %s" % ", ".join([game_dir] + base_dirs))
    vfs = VFS([game_dir] + base_dirs)
    log("  loose images %d, pk4 %d (%d images), resources %d (%d entries), bimages %d, mtr entries %d"
        % (vfs.stats["loose_images"], vfs.stats["pk4"], vfs.stats["pk4_images"], vfs.stats["resources"],
           vfs.stats["resources_entries"], vfs.stats["bimages"], vfs.stats["mtr"]))
    for e in vfs.stats["errors"]:
        warn(e)

    docs = load_mtr_docs(vfs, [0], include_packed=not args.loose_mtr_only)
    log("scanned %d .mtr files (%d loose, %d packed-only)" % (len(docs), sum(1 for d in docs if not d.packed),
                                                              sum(1 for d in docs if d.packed)))

    # ---- census ------------------------------------------------------------------------
    counts = {k: 0 for k in ("refs_total", "refs_shorthand", "refs_stage", "refs_shorthand2", "convert",
                             "already_rmao", "rmao_keyword", "intrinsic_black", "intrinsic_white", "intrinsic_keep",
                             "intrinsic_unknown", "image_program", "bad_token")}
    convert_refs: Dict[str, List[Tuple[MtrDoc, SpecRef]]] = {}
    want_ext: Dict[str, str] = {}
    by_class: Dict[str, List[dict]] = {k: [] for k in counts}
    for d in docs:
        for w in d.warnings:
            warn("%s: %s" % (d.rel, w))
        for r in d.refs:
            counts["refs_total"] += 1
            counts["refs_" + r.form] += 1
            c = classify_ref(r)
            counts[c] += 1
            if c == "convert":
                stem, ext = normalize_image(r.img)
                convert_refs.setdefault(stem, []).append((d, r))
                want_ext.setdefault(stem, ext or ".tga")
            elif c in ("image_program", "bad_token", "intrinsic_unknown"):
                loc = ref_location(d, r)
                if r.note:
                    loc["note"] = r.note
                by_class[c].append(loc)
                warn("%s:%d: %s %s -- left untouched" % (d.rel, r.line, c.replace("_", " "), r.img or r.note))
            elif c in ("already_rmao", "intrinsic_black", "intrinsic_white", "intrinsic_keep"):
                by_class[c].append(ref_location(d, r))

    stems = sorted(convert_refs)
    mapping, collision_moves = assign_targets(stems)

    # ---- resolution --------------------------------------------------------------------
    log("resolving %d unique legacy specular source stems ..." % len(stems))
    conversions = []
    missing = []
    reused = []
    jobs = []
    stem_new_path: Dict[str, str] = {}
    tier_counts: Dict[str, int] = {}
    for s in stems:
        tgt = mapping[s]
        refs = [ref_location(d, r) for d, r in convert_refs[s]]
        existing = vfs.exists(tgt)
        if existing is not None:
            ext = existing["ext"] if existing["ext"] != ".bimage" else ".png"
            path = tgt + ext
            stem_new_path[s] = path
            reused.append({"source_stem": s, "target": path, "existing": describe_source(existing["desc"]),
                           "refs": refs})
            continue
        src = vfs.resolve(s, want_ext.get(s, ".tga"))
        if src is None:
            missing.append({"stem": s, "target_if_found": tgt + ".png", "refs": refs})
            continue
        tier_counts[src["tier"]] = tier_counts.get(src["tier"], 0) + 1
        path = tgt + ".png"
        stem_new_path[s] = path
        entry = {"source_stem": s, "target": path, "source": describe_source(src["desc"]), "tier": src["tier"],
                 "refs": refs}
        for k in ("usage", "format", "color_format", "bimage_version", "width", "height"):
            if k in src:
                entry[k] = src[k]
        conversions.append(entry)
        jobs.append({"target": path, "desc": src["desc"], "ext": src["ext"], "entry": entry})

    white_needed = counts["intrinsic_white"] > 0
    if white_needed:
        w_path = WHITE_TARGET_STEM + ".png"
        conversions.append({"source_stem": "_white", "target": w_path, "source": "solid (255,255,255)",
                            "tier": "intrinsic", "refs": by_class["intrinsic_white"]})
        jobs.append({"target": w_path, "solid": (255, 255, 255), "ext": "", "entry": conversions[-1]})

    # ---- target collision audit --------------------------------------------------------
    all_targets: Dict[str, List[str]] = {}
    for e in conversions:
        all_targets.setdefault(e["target"], []).append(e["source_stem"])
    target_collisions = [{"target": t, "sources": v} for t, v in all_targets.items() if len(v) > 1]
    source_overwrites = [e["target"] for e in conversions if vfs.exists(strip_image_ext(e["target"])[0])]

    # ---- .mtr rewriting plan -----------------------------------------------------------
    mtr_out: List[Tuple[MtrDoc, bytes, int]] = []
    for d in docs:
        edits = []
        for r in d.refs:
            c = classify_ref(r)
            new_kw = None
            new_img = None
            if c == "convert":
                stem, _ = normalize_image(r.img)
                if stem not in stem_new_path:
                    continue  # missing source: untouched
                new_img = stem_new_path[stem]
            elif c == "intrinsic_black":
                new_img = "_defaultRmao"
            elif c == "intrinsic_white":
                new_img = WHITE_TARGET_STEM + ".png"
            elif c not in ("intrinsic_keep", "already_rmao"):
                continue
            low = r.keyword.lower()
            if r.form == "stage":
                new_kw = "rmaomap" if low == BLEND_SPEC_LEGACY else None
            else:
                new_kw = LEGACY_SHORTHAND.get(low)
            if new_kw is not None:
                edits.append((r.kw_span[0], r.kw_span[1], new_kw))
            if new_img is not None and r.img_span is not None:
                edits.append((r.img_span[0], r.img_span[1], new_img))
        if edits:
            new_text = apply_edits(d.text, edits)
            mtr_out.append((d, new_text.encode("latin-1"), len(edits)))

    # ---- writes ------------------------------------------------------------------------
    refusals = []
    actions = []
    failures = []
    written_mtr = []
    if write_mode or args.dry_run:
        writer = None
        if out_root:
            try:
                writer = SafeWriter(out_root, args.materialize_overlay, dry_run=args.dry_run)
            except RefusedError as e:
                refusals.append(str(e))
        if writer is not None:
            # preflight every planned path before writing a single pixel
            planned = [j["target"] for j in jobs]
            if args.emit_mtr:
                planned += [d.rel for d, _, _ in mtr_out]
            pre = SafeWriter(out_root, args.materialize_overlay, dry_run=True)
            for rel in planned:
                try:
                    pre.prepare_file(rel)
                except RefusedError as e:
                    if str(e) not in refusals:
                        refusals.append(str(e))
            if refusals:
                log("REFUSED: %d planned writes are unsafe; nothing was written" % len(refusals))
                for r_ in refusals[:20]:
                    log("  " + r_)
            else:
                for j in jobs:
                    j["out_path"] = writer.prepare_file(j["target"])
                if args.emit_mtr:
                    mtr_paths = [(d, writer.prepare_file(d.rel), data, n) for d, data, n in mtr_out]
                actions = writer.actions
    run_jobs = (write_mode and not args.dry_run and not refusals) or args.probe_decode
    results = []
    if run_jobs and jobs:
        log("converting %d textures with %d jobs ..." % (len(jobs), args.jobs))
        payload = [{"target": j["target"], "desc": j.get("desc"), "solid": j.get("solid"), "ext": j["ext"],
                    "out_root": out_root, "out_path": j.get("out_path"),
                    "write": bool(write_mode and not args.dry_run and not refusals),
                    "metal_ramp": args.metal_ramp, "no_metallic": args.no_metallic} for j in jobs]
        if args.jobs > 1:
            with concurrent.futures.ProcessPoolExecutor(max_workers=args.jobs) as ex:
                for k, res in enumerate(ex.map(convert_job, payload, chunksize=4)):
                    results.append(res)
                    if (k + 1) % 250 == 0:
                        log("  %d / %d" % (k + 1, len(payload)))
        else:
            for k, p in enumerate(payload):
                results.append(convert_job(p))
                if (k + 1) % 250 == 0:
                    log("  %d / %d" % (k + 1, len(payload)))
        for j, res in zip(jobs, results):
            j["entry"].update({k: v for k, v in res.items() if k not in ("target", "ok", "written")})
            if not res["ok"]:
                failures.append({"target": j["target"], "error": res.get("error")})
                warn("conversion failed for %s: %s" % (j["target"], res.get("error")))
    failed_targets = {f["target"] for f in failures}
    if args.emit_mtr and write_mode and not args.dry_run and not refusals:
        for d, path, data, n in mtr_paths:
            if failed_targets:
                # a failed texture must not be referenced: re-run the edit plan without it
                data = _rewrite_without(d, stem_new_path, failed_targets).encode("latin-1")
                if data == d.raw:
                    continue
            mode = 0o644
            st = _lstat(path)
            if st is not None and stat.S_ISREG(st.st_mode):
                mode = stat.S_IMODE(st.st_mode)
            write_file_nofollow(out_root, path, data, mode)
            written_mtr.append({"mtr": d.rel, "written": path, "edits": n})

    # ---- report ------------------------------------------------------------------------
    summary = {
        "mtr_files_scanned": len(docs),
        "mtr_files_with_changes": len(mtr_out),
        "mtr_files_written": len(written_mtr),
        "spec_refs": counts,
        "unique_source_stems": len(stems),
        "resolved_sources": len([e for e in conversions if e["source_stem"] != "_white"]),
        "resolved_by_tier": tier_counts,
        "reused_existing_rmao": len(reused),
        "missing_sources": len(missing),
        "missing_refs": sum(len(m["refs"]) for m in missing),
        "collision_renames": len(collision_moves),
        "spec_rmao_disambiguations": sum(1 for s in stems if mapping[s].endswith("_spec_rmao")),
        "target_collisions": len(target_collisions),
        "targets_shadowing_existing_files": len(source_overwrites),
        "textures_converted": sum(1 for r in results if r["ok"]),
        "conversion_failures": len(failures),
        "refusals": len(refusals),
        "elapsed_s": round(time.time() - t0, 2),
    }
    log("")
    log("=== summary%s ===" % (" (dry run)" if args.dry_run else ""))
    for k, v in summary.items():
        if isinstance(v, dict):
            log("  %-34s %s" % (k, ", ".join("%s=%s" % kv for kv in v.items())))
        else:
            log("  %-34s %s" % (k, v))
    if missing:
        log("  (first missing: %s)" % ", ".join(m["stem"] for m in missing[:5]))
    manifest = {
        "tool": "convert_legacy_spec_to_rmao.py", "version": TOOL_VERSION,
        "created": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "args": {k: v for k, v in vars(args).items()},
        "roots": [game_dir] + base_dirs, "out_root": out_root, "dry_run": bool(args.dry_run),
        "math": {"metal_ramp": args.metal_ramp, "no_metallic": bool(args.no_metallic),
                 "reference": "neo/shaders/BRDF.inc.hlsl PBRFromSpecmap"},
        "summary": summary,
        "conversions": conversions,
        "reused_existing_rmao": reused,
        "missing_sources": missing,
        "collision_renames": collision_moves,
        "target_collisions": target_collisions,
        "already_rmao_refs": by_class["already_rmao"],
        "intrinsic_rewrites": {"_black->_defaultRmao": by_class["intrinsic_black"],
                               "_white->" + WHITE_TARGET_STEM: by_class["intrinsic_white"],
                               "keep": by_class["intrinsic_keep"]},
        "unhandled_intrinsics": by_class["intrinsic_unknown"],
        "image_programs_skipped": by_class["image_program"],
        "bad_tokens": by_class["bad_token"],
        "mtr_changes": [{"mtr": d.rel, "origin": d.origin, "edits": n} for d, _, n in mtr_out],
        "mtr_written": written_mtr,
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


def _rewrite_without(d: MtrDoc, stem_new_path: Dict[str, str], failed_targets: set) -> str:
    edits = []
    for r in d.refs:
        c = classify_ref(r)
        new_img = None
        if c == "convert":
            stem, _ = normalize_image(r.img)
            p = stem_new_path.get(stem)
            if p is None or p in failed_targets:
                continue
            new_img = p
        elif c == "intrinsic_black":
            new_img = "_defaultRmao"
        elif c == "intrinsic_white":
            if WHITE_TARGET_STEM + ".png" in failed_targets:
                continue
            new_img = WHITE_TARGET_STEM + ".png"
        elif c not in ("intrinsic_keep", "already_rmao"):
            continue
        low = r.keyword.lower()
        new_kw = ("rmaomap" if low == BLEND_SPEC_LEGACY else None) if r.form == "stage" else LEGACY_SHORTHAND.get(low)
        if new_kw:
            edits.append((r.kw_span[0], r.kw_span[1], new_kw))
        if new_img is not None and r.img_span is not None:
            edits.append((r.img_span[0], r.img_span[1], new_img))
    return apply_edits(d.text, edits)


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
    vfs = VFS(roots)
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
    "\tdiffusemap\tmodels/test/dm_laser\r\n"
    "\trmaomap\tmodels/test/dm_laser_spec_rmao.png\r\n"
    "}\r\n"
    "models/test/dm_laser\r\n"
    "{\r\n"
    "\trmaomap\tmodels/test/dm_laser_rmao.png\r\n"
    "\trmaomap2\tmodels/test/layer_b_rmao.png\r\n"
    "}\r\n"
    "textures/test/intrinsics\r\n"
    "{\r\n"
    "\trmaomap _defaultRmao\r\n"
    "}\r\n"
    "textures/test/intrinsics2\r\n"
    "{\r\n"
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

    # -- math ---------------------------------------------------------------------------
    def t_math_scalar_anchors():
        assert pbr_from_specmap_scalar(0, 0, 0) == (255, 0, 255, 255), pbr_from_specmap_scalar(0, 0, 0)
        # white: specLum 1 -> contrast 1 -> F0y 0.16; Linear1( 2 ) = ( 2.055 / 1.055 ) ^ 2.4
        lin = (2.055 / 1.055) ** 2.4
        rbl = math.sqrt(2.0 / (8.0 * lin / 0.16 - 2.0 + 2.0))
        gloss = 1.0 - rbl
        t = (gloss - 0.4) / 0.6
        exp = (int(math.floor(math.sqrt(rbl) * 255 + 0.5)), int(math.floor(t * t * (3 - 2 * t) * 255 + 0.5)), 255, 255)
        assert pbr_from_specmap_scalar(255, 255, 255) == exp, (pbr_from_specmap_scalar(255, 255, 255), exp)
        assert pbr_from_specmap_scalar(255, 255, 255, 0.0)[1] == 255  # step( 0.7, 0.91 )
        assert pbr_from_specmap_scalar(255, 255, 255, no_metallic=True)[1] == 0
        assert pbr_from_specmap_scalar(255, 255, 255, 5.0) == pbr_from_specmap_scalar(255, 255, 255, 0.3)  # clamp

    def t_math_vector_matches_scalar():
        rng = np.random.default_rng(1234)
        grays = np.repeat(np.arange(256, dtype=np.uint8)[:, None], 3, axis=1)
        rnd = rng.integers(0, 256, size=(4000, 3), dtype=np.uint8)
        px = np.concatenate([grays, rnd], axis=0)
        for ramp, nm in ((0.3, False), (0.15, False), (0.0, False), (0.3, True)):
            v = pbr_from_specmap(px[None], ramp, nm)[0]
            for k in range(px.shape[0]):
                s = pbr_from_specmap_scalar(int(px[k, 0]), int(px[k, 1]), int(px[k, 2]), ramp, nm)
                assert tuple(int(x) for x in v[k]) == s, (px[k], ramp, nm, v[k], s)
        v = pbr_from_specmap(grays[None])[0]
        assert np.all(np.diff(v[:, 0].astype(int)) <= 0), "roughness must fall monotonically with spec"
        assert v[:, 0].min() >= 11  # clamp 0.045 * 255 = 11.5

    # -- decoders -----------------------------------------------------------------------
    def t_dxt1():
        red, blue = _enc565(255, 0, 0), _enc565(0, 0, 255)
        idx = [0, 1, 2, 3] * 4
        px = decode_dxt1(_dxt1_block(red, blue, idx), 4, 4)
        assert tuple(px[0, 0]) == (255, 0, 0, 255) and tuple(px[0, 1]) == (0, 0, 255, 255)
        assert tuple(px[0, 2]) == (170, 0, 85, 255) and tuple(px[0, 3]) == (85, 0, 170, 255)
        # 3-colour mode ( c0 <= c1 ): idx 2 = average, idx 3 = transparent black
        px = decode_dxt1(_dxt1_block(blue, red, idx), 4, 4)
        assert tuple(px[1, 2]) == (127, 0, 127, 255) and tuple(px[1, 3]) == (0, 0, 0, 0), (px[1, 2], px[1, 3])
        # 6x5 image = 2x2 blocks, cropped; block order is row-major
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
        assert [int(px[0, i, 3]) for i in range(4)] == alphas[:4], px[0, :, 3]
        assert [int(px[1, i, 3]) for i in range(4)] == alphas[4:], px[1, :, 3]
        # DXT5 colour is always 4-colour, even when c0 <= c1
        assert tuple(px[0, 3, :3]) == (170, 0, 85), px[0, 3]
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
        # through a YCoCg DXT5 .bimage ( TD_DIFFUSE #__0100 fallback path )
        c = _enc565(192, 64, 8)
        blk = _alpha_block(100, 100, [0] * 16) + _dxt1_block(c, c, [0] * 16)
        px, info = decode_bimage(build_bimage(FMT_DXT5, 4, 4, [(0, 4, 4, blk)], color_fmt=CFM_YCOCG_DXT5))
        raw = decode_dxt5(blk, 4, 4)[0, 0]
        assert tuple(int(v) for v in px[0, 0, :3]) == ref(*[int(v) for v in raw]), (px[0, 0], raw)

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
        assert tuple(px[0, 0]) == ((31 * 527 + 23) >> 6, (32 * 259 + 33) >> 6, 0, 255), px[0, 0]
        blk = _dxt1_block(_enc565(255, 255, 255), 0, [0] * 16)
        px, _ = decode_bimage(build_bimage(FMT_DXT1, 3, 3, [(0, 3, 3, blk)], version=10))
        assert px.shape == (3, 3, 4) and int(px[2, 2, 0]) == 255
        info_v12 = parse_bimage_header(build_bimage(FMT_BC7_SRGB, 4, 4, [(0, 4, 4, b"\0" * 16)], version=12))
        assert info_v12.version == 12 and info_v12.fmt == FMT_BC7_SRGB
        try:
            decode_bimage(BIMAGE_HEADER.pack(0, 0x0D4D4942, 1, FMT_DXT1, CFM_DEFAULT, 4, 4, 1))
            raise AssertionError("bad magic accepted")
        except ValueError:
            pass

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
        px = decode_dds(bytes(hdr2) + bytes([10, 20, 30, 40]) * 16)  # BGRA in memory
        assert tuple(px[0, 0]) == (30, 20, 10, 40), px[0, 0]

    def t_resources_container():
        bim = build_bimage(FMT_LUM8, 2, 2, [(0, 2, 2, bytes([0, 64, 128, 255]))], version=10)
        blob = build_resources([("Generated\\Images\\Textures\\Foo\\Bar_S#__0000.bimage", bim),
                                ("materials/x.mtr", b"m { }")])
        assert struct.unpack(">I", blob[:4])[0] == RESOURCE_FILE_MAGIC
        to, tl = struct.unpack(">II", blob[4:12])
        ents = parse_resources_table(blob[to:to + tl])
        assert ents[0][0] == "generated/images/textures/foo/bar_s#__0000.bimage", ents[0]
        assert blob[ents[0][1]:ents[0][1] + ents[0][2]] == bim
        # strLen must be little endian, offset/length big endian
        assert blob[to + 4:to + 8] == struct.pack("<i", len(ents[0][0]))

    # -- mtr lexer / rewriter -----------------------------------------------------------
    def t_mtr_rewrite_and_collisions():
        refs, warns = parse_mtr(SELFTEST_MTR)
        assert not warns, warns
        kinds = [(r.form, classify_ref(r)) for r in refs]
        assert ("stage", "convert") in kinds and ("shorthand2", "convert") in kinds
        stems = sorted({normalize_image(r.img)[0] for r in refs if classify_ref(r) == "convert"})
        assert "textures/commented/never" not in " ".join(stems) and "notthis" not in " ".join(stems)
        assert "fake" not in " ".join(stems), stems
        mapping, moves = assign_targets(stems)
        assert mapping["models/test/dm_laser"] == "models/test/dm_laser_spec_rmao", mapping
        assert mapping["models/test/dm_laser_s"] == "models/test/dm_laser_rmao"
        assert mapping["textures/test/mat1_s"] == "textures/test/mat1_rmao"
        assert mapping["textures/test/stage_spec"] == "textures/test/stage_spec_rmao"
        doc = MtrDoc("materials/t.mtr", "materials/t.mtr", "t", SELFTEST_MTR.encode(), SELFTEST_MTR, refs, warns)
        paths = {s: t + ".png" for s, t in mapping.items() if "unshipped" not in s}
        out = _rewrite_without(doc, paths, set())
        if out != SELFTEST_MTR_EXPECTED:
            import difflib
            raise AssertionError("rewrite mismatch:\n" + "".join(difflib.unified_diff(
                SELFTEST_MTR_EXPECTED.splitlines(True), out.splitlines(True), "expected", "got")))
        # idempotent: a second pass over the rewritten text changes nothing
        refs2, _ = parse_mtr(out)
        doc2 = MtrDoc("m", "m", "t", out.encode(), out, refs2, [])
        stems2 = {normalize_image(r.img)[0] for r in refs2 if classify_ref(r) == "convert"}
        assert stems2 == {"textures/test/unshipped_s"}, stems2
        assert _rewrite_without(doc2, {}, set()) == out

    def t_collision_triples():
        mapping, moves = assign_targets(["a/foo", "a/foo_s", "a/foo_spec", "a/foo_spec_s", "b/x_s", "b/x_S".lower()])
        assert len(set(mapping.values())) == len(mapping), mapping
        # foo -> foo_spec_rmao clashes with foo_spec_s -> foo_spec_rmao; the _s source keeps the plain name
        assert mapping["a/foo_s"] == "a/foo_rmao" and mapping["a/foo_spec_s"] == "a/foo_spec_rmao", mapping
        assert mapping["a/foo"] == "a/foo_spec2_rmao", mapping
        assert mapping["a/foo_spec"] == "a/foo_spec_spec_rmao", mapping
        assert moves and moves[0]["moved"] == "a/foo", moves
        m2, mv2 = assign_targets(["m/dm_laser", "m/dm_laser_s", "m/other"])
        assert m2 == {"m/dm_laser": "m/dm_laser_spec_rmao", "m/dm_laser_s": "m/dm_laser_rmao",
                      "m/other": "m/other_rmao"} and not mv2, m2
        assert assign_targets(["c/_s"])[0]["c/_s"] == "c/_s_rmao"

    # -- symlink safety ----------------------------------------------------------------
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
            # root itself a symlink -> refused even with materialize
            os.symlink(mod, os.path.join(td, "mod_link"))
            try:
                SafeWriter(os.path.join(td, "mod_link"), materialize=True, dry_run=False)
                raise AssertionError("symlinked root accepted")
            except RefusedError:
                pass
            # dry run materialize does not touch anything
            wd = SafeWriter(mod, materialize=True, dry_run=True)
            wd.prepare_file("textures/wall/a_rmao.png")
            assert os.path.islink(os.path.join(mod, "textures"))
            w = SafeWriter(mod, materialize=True, dry_run=False)
            p = w.prepare_file("textures/wall/a_rmao.png")
            write_file_nofollow(mod, p, b"rmao")
            assert not os.path.islink(os.path.join(mod, "textures"))
            assert not os.path.islink(os.path.join(mod, "textures", "wall"))
            assert os.path.islink(os.path.join(mod, "textures", "wall", "a_d.tga"))
            assert not os.path.exists(os.path.join(base, "textures", "wall", "a_rmao.png")), "stock tree mutated"
            p = w.prepare_file("materials/m.mtr")
            write_file_nofollow(mod, p, b"converted mtr")
            with open(os.path.join(base, "materials", "m.mtr"), "rb") as fh:
                assert fh.read() == b"stock mtr", "stock mtr mutated through a symlink"
            with open(os.path.join(mod, "materials", "m.mtr"), "rb") as fh:
                assert fh.read() == b"converted mtr"
            # write-time re-check catches a symlink swapped in after preparation
            os.makedirs(os.path.join(mod, "late"))
            os.rmdir(os.path.join(mod, "late"))
            os.symlink(base, os.path.join(mod, "late"))
            try:
                write_file_nofollow(mod, os.path.join(mod, "late", "x.png"), b"x")
                raise AssertionError("late symlink not caught")
            except RefusedError:
                pass
            assert not os.path.exists(os.path.join(base, "x.png"))

    # -- end-to-end on a synthetic tree ---------------------------------------------------
    def t_end_to_end():
        old_err = sys.stderr
        sys.stderr = io.StringIO()  # the expected 'image program' warnings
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
            os.makedirs(os.path.join(stock, "maps"))
            with open(os.path.join(game, "materials", "t.mtr"), "w", newline="") as fh:
                fh.write(SELFTEST_MTR)
            # loose TGA source ( mixed case on disk, lowercase in the decl key )
            Image.fromarray(np.full((4, 4, 3), 255, np.uint8)).save(os.path.join(game, "textures", "test", "Mat1_S.tga"))
            Image.fromarray(np.full((4, 4, 3), 60, np.uint8)).save(os.path.join(game, "textures", "test", "stage_spec.png"))
            Image.fromarray(np.full((4, 4, 3), 30, np.uint8)).save(os.path.join(game, "textures", "test", "quoted_s.jpg"))
            # an authored companion: reused, not regenerated
            os.makedirs(os.path.join(game, "models", "test"))
            Image.fromarray(np.full((4, 4, 4), 7, np.uint8)).save(os.path.join(game, "models", "test", "layer_b_rmao.png"))
            # sources only in a base dir's maps/*.resources as DXT1 / LUM8 TD_SPECULAR bimages
            c = _enc565(128, 128, 128)
            b1 = build_bimage(FMT_DXT1, 4, 4, [(0, 4, 4, _dxt1_block(c, c, [0] * 16))], version=10)
            b2 = build_bimage(FMT_LUM8, 2, 2, [(0, 2, 2, bytes([200] * 4))], version=11)
            b3 = build_bimage(FMT_DXT5, 4, 4, [(0, 4, 4, bytes(16))], color_fmt=CFM_NORMAL_DXT5, version=10)
            with open(os.path.join(stock, "maps", "m1.resources"), "wb") as fh:
                fh.write(build_resources([("generated/images/models/test/dm_laser#__0000.bimage", b1),
                                          ("generated/images/models/test/dm_laser_s#__0000_m1.bimage", b2),
                                          ("generated/images/models/test/dm_laser_s#__0300.bimage", b3)]))
            ns = argparse.Namespace(game_dir=game, base_dir=[stock], out_dir=out, in_place=False,
                                    materialize_overlay=False, emit_mtr=True, metal_ramp=0.3, no_metallic=False,
                                    manifest=os.path.join(out, "manifest.json"), verify=False, allow_missing=False,
                                    dry_run=False, jobs=1, loose_mtr_only=False, probe_decode=False)
            quiet = io.StringIO()
            old = sys.stdout
            sys.stdout = quiet
            try:
                rc = run_convert(ns)
            finally:
                sys.stdout = old
            assert rc == 0, quiet.getvalue()[-2000:]
            with open(os.path.join(out, "manifest.json")) as fh:
                man = json.load(fh)
            s = man["summary"]
            assert s["missing_sources"] == 1 and man["missing_sources"][0]["stem"] == "textures/test/unshipped_s", s
            assert s["reused_existing_rmao"] == 1 and s["target_collisions"] == 0, s
            with open(os.path.join(out, "materials", "t.mtr"), newline="") as fh:
                got = fh.read()
            assert got == SELFTEST_MTR_EXPECTED, got
            assert man["reused_existing_rmao"][0]["target"] == "models/test/layer_b_rmao.png", man["reused_existing_rmao"]
            assert not os.path.exists(os.path.join(out, "models", "test", "layer_b_rmao.png")), "reuse regenerated"
            px = np.asarray(Image.open(os.path.join(out, "textures", "test", "mat1_rmao.png")))
            assert px.shape == (4, 4, 4) and tuple(px[0, 0]) == pbr_from_specmap_scalar(255, 255, 255)
            px = np.asarray(Image.open(os.path.join(out, "models", "test", "dm_laser_rmao.png")))
            assert tuple(px[0, 0]) == pbr_from_specmap_scalar(200, 200, 200), px[0, 0]
            g = (16 << 3) | (16 >> 2)
            gg = (32 << 2) | (32 >> 4)
            px = np.asarray(Image.open(os.path.join(out, "models", "test", "dm_laser_spec_rmao.png")))
            assert tuple(px[0, 0]) == pbr_from_specmap_scalar(g, gg, g), px[0, 0]
            px = np.asarray(Image.open(os.path.join(out, "textures", "converted", "white_spec_rmao.png")))
            assert tuple(px[0, 0]) == pbr_from_specmap_scalar(255, 255, 255)
            assert not os.path.exists(os.path.join(game, "textures", "test", "mat1_rmao.png")), "game dir mutated"
            with open(os.path.join(game, "materials", "t.mtr"), newline="") as fh:
                assert fh.read() == SELFTEST_MTR
            # verify: overlay passes with --allow-missing ( unshipped + image program fail otherwise )
            vns = argparse.Namespace(game_dir=game, base_dir=[stock], out_dir=out, allow_missing=True,
                                     manifest=None, loose_mtr_only=False)
            sys.stdout = quiet
            try:
                rc_overlay = run_verify(vns)
                vns.out_dir = None
                rc_raw = run_verify(vns)
            finally:
                sys.stdout = old
            assert rc_raw == 1, "unconverted tree must fail verify"
            assert rc_overlay == 1, "image program stage must still fail verify"  # makeintensity( ... )
            # without the image program line the overlay verifies cleanly
            with open(os.path.join(out, "materials", "t.mtr"), "r+", newline="") as fh:
                txt = fh.read().replace("\tspecularmap\tmakeintensity( textures/test/prog_s.tga )\r\n", "")
                fh.seek(0)
                fh.truncate()
                fh.write(txt)
            vns.out_dir = out
            sys.stdout = quiet
            try:
                rc_clean = run_verify(vns)
                vns.allow_missing = False
                rc_strict = run_verify(vns)
            finally:
                sys.stdout = old
            assert rc_clean == 0, quiet.getvalue()[-1500:]
            assert rc_strict == 1, "missing image must fail without --allow-missing"
            # --in-place over a symlinked mtr is refused and nothing is written
            mod = os.path.join(td, "mod")
            os.makedirs(os.path.join(mod, "materials"))
            os.symlink(os.path.join(game, "materials", "t.mtr"), os.path.join(mod, "materials", "t.mtr"))
            os.symlink(os.path.join(game, "textures"), os.path.join(mod, "textures"))
            ns2 = argparse.Namespace(**dict(vars(ns), game_dir=mod, base_dir=[stock], out_dir=None, in_place=True,
                                           manifest=None))
            sys.stdout = quiet
            try:
                rc = run_convert(ns2)
            finally:
                sys.stdout = old
            assert rc == 3, "in-place through symlinks must be refused (rc %r)" % rc
            assert os.path.islink(os.path.join(mod, "textures"))
            assert not os.path.exists(os.path.join(game, "textures", "test", "mat1_rmao.png"))
            with open(os.path.join(game, "materials", "t.mtr"), newline="") as fh:
                assert fh.read() == SELFTEST_MTR
            ns2.materialize_overlay = True
            sys.stdout = quiet
            try:
                rc = run_convert(ns2)
            finally:
                sys.stdout = old
            assert rc == 0, quiet.getvalue()[-1500:]
            assert not os.path.islink(os.path.join(mod, "materials", "t.mtr"))
            assert os.path.isfile(os.path.join(mod, "textures", "test", "mat1_rmao.png"))
            assert not os.path.exists(os.path.join(game, "textures", "test", "mat1_rmao.png")), "link target mutated"
            with open(os.path.join(game, "materials", "t.mtr"), newline="") as fh:
                assert fh.read() == SELFTEST_MTR, "link target mtr mutated"

    check("PBRFromSpecmap scalar anchors (black / white / ramp / no-metallic)", t_math_scalar_anchors)
    check("PBRFromSpecmap vectorized == scalar HLSL port (4256 colours x 4 settings)", t_math_vector_matches_scalar)
    check("DXT1 decode (4-colour, 3-colour + punch-through, crop 6x5)", t_dxt1)
    check("DXT5 decode (8- and 6-step alpha, forced 4-colour)", t_dxt5)
    check("YCoCg-DXT5 ConvertYCoCgToRGB (500 random texels + bimage path)", t_ycocg)
    check(".bimage v10/v11 headers + RGBA8/LUM8/INT8/ALPHA/L8A8/RGB565/DXT1", t_bimage_v10_v11_formats)
    check(".dds header parser (DXT1, BGRA8)", t_dds)
    check(".resources container (<i strLen, >II offset/length, \\ -> /, lowercase)", t_resources_container)
    check(".mtr comment/quote-faithful rewrite, CRLF, idempotence, dm_laser vs dm_laser_s",
          t_mtr_rewrite_and_collisions)
    check("target collision disambiguation (foo / foo_s / foo_spec / foo_spec_s)", t_collision_triples)
    check("symlink refusal + --materialize-overlay never mutates link targets", t_symlink_refusal_and_materialize)
    check("end-to-end: loose + .resources bimage sources, reuse, overlay, --verify, --in-place refusal",
          t_end_to_end)
    nfail = sum(1 for r in results if not r[1])
    log("self-test: %d passed, %d failed" % (len(results) - nfail, nfail))
    return 1 if nfail else 0


# ========================================================================================
# main
# ========================================================================================
def main(argv: Optional[Sequence[str]] = None) -> int:
    global _VERBOSE
    ap = argparse.ArgumentParser(
        description="Convert legacy Doom 3 specular maps + .mtr decls to PBR _rmao (exact PBRFromSpecmap math).",
        formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__.split("Rules")[0])
    ap.add_argument("--game-dir", help="primary asset tree to scan (materials/*.mtr + images)")
    ap.add_argument("--base-dir", action="append", default=[],
                    help="additional VFS image search root, searched after --game-dir (repeatable)")
    ap.add_argument("--out-dir", help="non-destructive overlay output dir (textures/, models/, materials/)")
    ap.add_argument("--in-place", action="store_true", help="write into --game-dir itself (explicit opt-in)")
    ap.add_argument("--materialize-overlay", action="store_true",
                    help="replace symlinked dirs under the output root with real dirs of child symlinks and "
                         "unlink symlinked targets before writing (link targets are never mutated)")
    ap.add_argument("--emit-mtr", action="store_true", help="write rewritten .mtr files")
    ap.add_argument("--metal-ramp", type=float, default=0.3, help="smoothstep half-width 0..0.3 (0 = hard step)")
    ap.add_argument("--no-metallic", action="store_true", help="force G = 0 (A/B testing)")
    ap.add_argument("--manifest", help="write a JSON manifest / verify report here")
    ap.add_argument("--verify", action="store_true", help="verify-only mode: check every active specular ref")
    ap.add_argument("--allow-missing", action="store_true", help="--verify: report but do not fail on missing images")
    ap.add_argument("--dry-run", action="store_true", help="plan and report, write nothing")
    ap.add_argument("--probe-decode", action="store_true",
                    help="with --dry-run: also decode + convert every source in memory (no writes)")
    ap.add_argument("--loose-mtr-only", action="store_true",
                    help="ignore materials/*.mtr that exist only inside .pk4 / .resources of --game-dir")
    ap.add_argument("--jobs", type=int, default=max(1, min(16, os.cpu_count() or 1)))
    ap.add_argument("--self-test", action="store_true", help="run the built-in test-suite")
    ap.add_argument("--verbose", "-v", action="store_true")
    args = ap.parse_args(argv)
    _VERBOSE = args.verbose
    if not (0.0 <= args.metal_ramp <= 0.3):
        warn("--metal-ramp %.3f clamped to 0..0.3 (the shader clamps too)" % args.metal_ramp)
        args.metal_ramp = min(max(args.metal_ramp, 0.0), 0.3)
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
