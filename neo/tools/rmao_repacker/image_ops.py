from __future__ import annotations

import io
import math
import struct
from dataclasses import dataclass
from typing import List, Optional, Tuple

import numpy as np
from PIL import Image, PngImagePlugin

from .constants import *
from .constants import _ROUGHNESS_CURVE_PARAMS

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

