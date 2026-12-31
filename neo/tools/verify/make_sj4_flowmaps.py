#!/usr/bin/env python3
"""Deterministic WP-RR10 flowmap, phase-noise, and volcanic lava sludge texture generator.

Generates three seamless 256x256 RGBA8 textures in base/textures/sj4_showcase/:
  1. fluid_curl_flow.png  -- C^inf periodic divergence-free 2D curl velocity field
                             (zero global mean, soft-compressed magnitudes).
  2. fluid_flow_noise.png -- Seamless periodic multi-octave phase-decorrelation texture,
                             rank-mapped (histogram-equalized) uniformly onto [0..255].
  3. lava_sludge.png      -- Seamless volcanic basalt crust + incandescent orange-gold
                             magma cracks with alpha >= 196 (floating == 1.0 in WP-RR10).

Deterministic seed = 1443. Never modifies any directory outside base/textures/sj4_showcase/.
"""

from __future__ import annotations

import argparse
import math
from pathlib import Path
from typing import Tuple

import numpy as np
from PIL import Image

SEED = 1443
TEX_SIZE = 256
READONLY_LAVASCROLL_PATH = Path(
    "/home/scythe/claudespace/work/unified-v2/smffarm/base/textures/hell/lavascroll.tga"
)


def _repo_root() -> Path:
    # neo/tools/verify/make_sj4_flowmaps.py -> repo root is 3 parents up
    return Path(__file__).resolve().parents[3]


def _smoothstep(edge0: np.ndarray | float, edge1: np.ndarray | float, x: np.ndarray) -> np.ndarray:
    t = np.clip((x - edge0) / (edge1 - edge0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def _helmholtz_project_div_free(
    vx: np.ndarray, vy: np.ndarray, max_k: float | None = None
) -> Tuple[np.ndarray, np.ndarray]:
    """Project a periodic 2D vector field onto exact divergence-free, zero-mean space via FFT."""
    n = vx.shape[0]
    fx = np.fft.rfft2(vx)
    fy = np.fft.rfft2(vy)

    ky = np.fft.fftfreq(n) * n
    kx = np.fft.rfftfreq(n) * n
    KX, KY = np.meshgrid(kx, ky)
    K2 = KX * KX + KY * KY

    # Zero DC mode -> exact zero global mean
    fx[0, 0] = 0.0
    fy[0, 0] = 0.0

    nonzero = K2 > 0.0
    k_dot_v = np.zeros_like(fx)
    k_dot_v[nonzero] = (KX[nonzero] * fx[nonzero] + KY[nonzero] * fy[nonzero]) / K2[nonzero]
    fx = fx - KX * k_dot_v
    fy = fy - KY * k_dot_v

    if max_k is not None:
        # Smooth spectral roll-off near max_k to preserve C^inf smoothness without ringing
        kmag = np.sqrt(K2)
        taper = 1.0 - _smoothstep(max_k * 0.75, max_k, kmag)
        fx *= taper
        fy *= taper

    out_x = np.fft.irfft2(fx, s=(n, n))
    out_y = np.fft.irfft2(fy, s=(n, n))
    return out_x, out_y


def _periodic_fourier_field(
    rng: np.random.Generator,
    size: int,
    k_min: float,
    k_max: float,
    power: float,
) -> np.ndarray:
    """Synthesize a real, 100% periodic 2D isotropic Fourier noise field with zero mean and unit std."""
    ky = np.fft.fftfreq(size) * size
    kx = np.fft.rfftfreq(size) * size
    KX, KY = np.meshgrid(kx, ky)
    K = np.sqrt(KX * KX + KY * KY)

    mask = (K >= k_min) & (K <= k_max)
    # Complex Gaussian amplitudes in half-spectrum
    re = rng.standard_normal(K.shape)
    im = rng.standard_normal(K.shape)
    spec = np.zeros(K.shape, dtype=np.complex128)
    amp = np.zeros(K.shape, dtype=np.float64)
    amp[mask] = np.power(K[mask], -power)
    spec[mask] = (re[mask] + 1j * im[mask]) * amp[mask]

    # Enforce Hermitian symmetry on kx == 0 and Nyquist columns so irfft2 is exact
    spec[0, 0] = 0.0
    spec[size // 2, 0] = np.real(spec[size // 2, 0])
    spec[0, size // 2] = np.real(spec[0, size // 2])
    spec[size // 2, size // 2] = np.real(spec[size // 2, size // 2])
    for j in (0, size // 2):
        for i in range(1, size // 2):
            spec[size - i, j] = np.conj(spec[i, j])

    field = np.fft.irfft2(spec, s=(size, size))
    field -= field.mean()
    std = field.std()
    if std > 1e-12:
        field /= std
    return field


def _periodic_voronoi_edges(
    u: np.ndarray,
    v: np.ndarray,
    seeds: np.ndarray,
) -> Tuple[np.ndarray, np.ndarray]:
    """Compute toroidal nearest-seed distance d1 and F2 - F1 crack distance on [0, 1)^2."""
    # Vectorized over seeds: shape (M, H, W)
    du = np.abs(u[None, :, :] - seeds[:, 0, None, None])
    du = np.minimum(du, 1.0 - du)
    dv = np.abs(v[None, :, :] - seeds[:, 1, None, None])
    dv = np.minimum(dv, 1.0 - dv)
    dist = np.sqrt(du * du + dv * dv)
    part = np.partition(dist, 1, axis=0)
    d1 = part[0]
    d2 = part[1]
    return d1, d2 - d1


def generate_curl_flow(rng: np.random.Generator, size: int = TEX_SIZE) -> Tuple[np.ndarray, dict]:
    """Generate 256x256 RGBA8 divergence-free curl velocity texture with zero global mean."""
    coords = np.arange(size, dtype=np.float64) / float(size)
    X, Y = np.meshgrid(coords, coords)

    # Half-plane integer wavevectors with 1 <= sqrt(kx^2 + ky^2) <= 6 -> 56 distinct isotropic modes
    modes = []
    for kx in range(0, 7):
        ky_start = 1 if kx == 0 else -6
        for ky in range(ky_start, 7):
            k2 = kx * kx + ky * ky
            if 1 <= k2 <= 36:
                modes.append((kx, ky, k2))

    vx = np.zeros((size, size), dtype=np.float64)
    vy = np.zeros((size, size), dtype=np.float64)

    for kx, ky, k2 in modes:
        phase = rng.uniform(0.0, 2.0 * math.pi)
        gain = rng.uniform(0.80, 1.20)
        amp = (float(k2) ** -1.1) * gain
        arg = 2.0 * math.pi * (kx * X + ky * Y) + phase
        s = np.sin(arg)
        # Exact analytical curl of psi = A * cos(2*pi*(kx*x + ky*y) + phi):
        # vx = d(psi)/dy = -2*pi*ky*A*sin(...), vy = -d(psi)/dx = +2*pi*kx*A*sin(...)
        vx += (-2.0 * math.pi * ky * amp) * s
        vy += (2.0 * math.pi * kx * amp) * s

    # Normalize raw divergence-free curl to unit RMS, soft-compress magnitudes,
    # re-project onto exact divergence-free zero-mean space, and apply a gentle C^inf
    # L6 soft-cap so 90%+ of the field stays untouched incompressible curl with
    # magnitudes smoothly spanning [~0.35..0.95] and mean |v|^2 ~ 0.54.
    rms = math.sqrt(float(np.mean(vx * vx + vy * vy)))
    vx /= rms
    vy /= rms

    s_knee = 0.55
    mag0 = np.sqrt(vx * vx + vy * vy)
    scale0 = 1.0 / np.sqrt(s_knee * s_knee + mag0 * mag0)
    vx, vy = _helmholtz_project_div_free(vx * scale0, vy * scale0, max_k=24.0)

    rmax = 0.98
    p_cap = 6.0
    mag1 = np.sqrt(vx * vx + vy * vy)
    cap = np.power(1.0 + np.power(mag1 / rmax, p_cap), -1.0 / p_cap)
    vx = vx * cap
    vy = vy * cap
    # Remove any sub-1e-3 DC offset induced by peak capping so global mean is exact (0, 0)
    vx -= vx.mean()
    vy -= vy.mean()

    # Check spectral divergence vs vorticity on the continuous field
    ky_f = np.fft.fftfreq(size) * size
    kx_f = np.fft.rfftfreq(size) * size
    KX, KY = np.meshgrid(kx_f, ky_f)
    FX = np.fft.rfft2(vx)
    FY = np.fft.rfft2(vy)
    div_field = np.fft.irfft2(1j * 2.0 * math.pi * (KX * FX + KY * FY), s=(size, size))
    curl_field = np.fft.irfft2(1j * 2.0 * math.pi * (KX * FY - KY * FX), s=(size, size))
    div_ratio = float(np.sqrt(np.mean(div_field ** 2)) / max(np.sqrt(np.mean(curl_field ** 2)), 1e-12))

    # Encode to RGBA8: R = clip(round(128 + 127*vx), 1, 255), G = clip(round(128 + 127*vy), 1, 255)
    R = np.clip(np.rint(128.0 + 127.0 * vx), 1, 255).astype(np.uint8)
    G = np.clip(np.rint(128.0 + 127.0 * vy), 1, 255).astype(np.uint8)
    B = np.full((size, size), 128, dtype=np.uint8)
    A = np.full((size, size), 255, dtype=np.uint8)
    rgba = np.stack([R, G, B, A], axis=-1)

    # Evaluate shader-decoded statistics (flowRaw * 2 - 1)
    vx_q = (R.astype(np.float64) - 128.0) / 127.0
    vy_q = (G.astype(np.float64) - 128.0) / 127.0
    mag_q = np.sqrt(vx_q * vx_q + vy_q * vy_q)
    stats = {
        "num_modes": len(modes),
        "mean_R": float(R.mean()),
        "mean_G": float(G.mean()),
        "mean_v2": float(np.mean(mag_q * mag_q)),
        "p05_mag": float(np.percentile(mag_q, 5)),
        "p10_mag": float(np.percentile(mag_q, 10)),
        "p50_mag": float(np.percentile(mag_q, 50)),
        "p95_mag": float(np.percentile(mag_q, 95)),
        "max_mag": float(mag_q.max()),
        "div_to_curl_ratio": div_ratio,
    }
    return rgba, stats


def generate_flow_noise(rng: np.random.Generator, size: int = TEX_SIZE) -> Tuple[np.ndarray, dict]:
    """Generate 256x256 RGBA8 seamless rank-mapped phase-decorrelation texture."""
    # ~75% smooth low/mid-frequency periodic variation + ~25% fine periodic band-limited detail
    low_mid = _periodic_fourier_field(rng, size, k_min=1.0, k_max=8.0, power=0.95)
    fine_band = _periodic_fourier_field(rng, size, k_min=9.0, k_max=32.0, power=0.55)
    micro_dither = _periodic_fourier_field(rng, size, k_min=33.0, k_max=72.0, power=0.35)
    fine = 0.85 * fine_band + 0.15 * micro_dither
    fine /= max(fine.std(), 1e-12)

    combined = 0.75 * low_mid + 0.25 * fine

    # Exact rank-mapping (histogram equalization) uniformly onto [0..255]:
    # 256*256 = 65536 pixels -> exactly 256 pixels per uint8 value!
    flat = combined.ravel()
    order = np.argsort(flat, kind="mergesort")
    ranks = np.empty_like(order)
    ranks[order] = np.arange(flat.size)
    val = ((ranks * 256) // flat.size).astype(np.uint8).reshape(size, size)

    A = np.full((size, size), 255, dtype=np.uint8)
    rgba = np.stack([val, val, val, A], axis=-1)

    hist = np.bincount(val.ravel(), minlength=256)
    stats = {
        "min": int(val.min()),
        "max": int(val.max()),
        "mean": float(val.mean()),
        "hist_min_count": int(hist.min()),
        "hist_max_count": int(hist.max()),
    }
    return rgba, stats


def _synthesize_lava_sludge(rng: np.random.Generator, size: int = TEX_SIZE) -> np.ndarray:
    """Synthesize a seamless Doom 3 volcanic basalt crust + incandescent magma crack texture."""
    coords = np.arange(size, dtype=np.float64) / float(size)
    U, V = np.meshgrid(coords, coords)

    # Smooth periodic domain warp so basalt plates fracture organically (zero straight edges)
    warp_x_lo = _periodic_fourier_field(rng, size, k_min=1.0, k_max=5.0, power=1.15)
    warp_y_lo = _periodic_fourier_field(rng, size, k_min=1.0, k_max=5.0, power=1.15)
    warp_x_hi = _periodic_fourier_field(rng, size, k_min=6.0, k_max=14.0, power=0.85)
    warp_y_hi = _periodic_fourier_field(rng, size, k_min=6.0, k_max=14.0, power=0.85)

    u_w = (U + 0.042 * warp_x_lo + 0.011 * warp_x_hi) % 1.0
    v_w = (V + 0.042 * warp_y_lo + 0.011 * warp_y_hi) % 1.0

    # Primary tectonic basalt plates (stratified 5x5 jittered periodic Voronoi seeds = 25 plates)
    gx1, gy1 = np.meshgrid(np.arange(5), np.arange(5))
    seeds1 = np.stack(
        [
            (gx1.ravel() + 0.5 + rng.uniform(-0.36, 0.36, 25)) / 5.0,
            (gy1.ravel() + 0.5 + rng.uniform(-0.36, 0.36, 25)) / 5.0,
        ],
        axis=-1,
    ) % 1.0
    _, edge1 = _periodic_voronoi_edges(u_w, v_w, seeds1)

    # Secondary smaller basalt fracture network (stratified 8x8 jittered seeds = 64 sub-plates)
    gx2, gy2 = np.meshgrid(np.arange(8), np.arange(8))
    seeds2 = np.stack(
        [
            (gx2.ravel() + 0.5 + rng.uniform(-0.38, 0.38, 64)) / 8.0,
            (gy2.ravel() + 0.5 + rng.uniform(-0.38, 0.38, 64)) / 8.0,
        ],
        axis=-1,
    ) % 1.0
    _, edge2 = _periodic_voronoi_edges(u_w, v_w, seeds2)

    # Periodic crack-width & porous basalt roughness modulation
    width_n1 = _periodic_fourier_field(rng, size, k_min=1.0, k_max=6.0, power=1.0)
    width_n2 = _periodic_fourier_field(rng, size, k_min=2.0, k_max=9.0, power=0.9)
    basalt_coarse = _periodic_fourier_field(rng, size, k_min=2.0, k_max=16.0, power=0.9)
    basalt_fine = _periodic_fourier_field(rng, size, k_min=17.0, k_max=64.0, power=0.65)

    w1 = np.clip(0.056 * (1.0 + 0.32 * width_n1), 0.028, 0.092)
    w2 = np.clip(0.022 * (1.0 + 0.35 * width_n2), 0.010, 0.038)

    # Primary molten channels, secondary bright fissures, and scorching crimson ember rims
    magma_primary = _smoothstep(w1, 0.0, edge1)
    magma_core = _smoothstep(w1 * 0.48, w1 * 0.06, edge1)
    magma_secondary = _smoothstep(w2 * 1.15, w2 * 0.10, edge2) * np.clip(0.50 + 0.35 * width_n2, 0.18, 0.85)
    ember_halo = _smoothstep(w1 * 1.85, w1 * 0.25, edge1) * 0.36

    # Combine heat with turbulent molten convection modulation inside channels
    convection = np.clip(0.86 + 0.16 * basalt_coarse, 0.65, 1.08)
    heat = np.maximum.reduce(
        [
            magma_primary * 0.86 * convection,
            magma_core * 0.98 * convection,
            magma_secondary * 0.68 * convection,
            ember_halo,
        ]
    )
    heat = np.clip(heat, 0.0, 1.0)

    # Dark charred volcanic basalt crust with crisp rocky relief (non-black for Forward+ lighting)
    basalt_relief = np.clip(0.42 + 0.32 * basalt_coarse + 0.22 * basalt_fine, 0.0, 1.0)
    crust_r = 14.0 + 30.0 * basalt_relief + 14.0 * (basalt_relief ** 2)
    crust_g = 9.0 + 18.0 * basalt_relief + 7.0 * (basalt_relief ** 2)
    crust_b = 8.0 + 14.0 * basalt_relief + 5.0 * (basalt_relief ** 2)

    # Piecewise volcanic blackbody ramp (dark crimson -> fiery red-orange -> golden-yellow core)
    t_stops = np.array([0.0, 0.18, 0.42, 0.72, 0.90, 1.0], dtype=np.float64)
    r_stops = np.array([0.0, 118.0, 212.0, 250.0, 255.0, 255.0], dtype=np.float64)
    g_stops = np.array([0.0, 18.0, 56.0, 128.0, 188.0, 232.0], dtype=np.float64)
    b_stops = np.array([0.0, 6.0, 8.0, 16.0, 48.0, 112.0], dtype=np.float64)

    lava_r = np.interp(heat, t_stops, r_stops)
    lava_g = np.interp(heat, t_stops, g_stops)
    lava_b = np.interp(heat, t_stops, b_stops)

    blend = _smoothstep(0.06, 0.34, heat)
    R = np.clip(np.rint(crust_r * (1.0 - blend) + lava_r * blend), 0, 255).astype(np.uint8)
    G = np.clip(np.rint(crust_g * (1.0 - blend) + lava_g * blend), 0, 255).astype(np.uint8)
    B = np.clip(np.rint(crust_b * (1.0 - blend) + lava_b * blend), 0, 255).astype(np.uint8)

    # Alpha in [200..255]: everywhere >= 0.784 > 0.70 so WP-RR10 floating == 1.0,
    # with incandescent magma cracks carrying slightly higher alpha density.
    lum = (0.2126 * R + 0.7152 * G + 0.0722 * B) / 255.0
    A = np.clip(np.rint(200.0 + 55.0 * lum), 200, 255).astype(np.uint8)
    return np.stack([R, G, B, A], axis=-1)


def generate_lava_sludge(rng: np.random.Generator, size: int = TEX_SIZE) -> Tuple[np.ndarray, dict]:
    """Load read-only lavascroll.tga if available; otherwise synthesize seamless volcanic basalt+magma."""
    source = "synthesized"
    rgba = None

    if READONLY_LAVASCROLL_PATH.is_file():
        try:
            with Image.open(READONLY_LAVASCROLL_PATH) as src_img:
                rgb_img = src_img.convert("RGB")
                if rgb_img.size != (size, size):
                    rgb_img = rgb_img.resize((size, size), Image.Resampling.LANCZOS)
                rgb = np.asarray(rgb_img, dtype=np.uint8)
            lum = (0.2126 * rgb[:, :, 0] + 0.7152 * rgb[:, :, 1] + 0.0722 * rgb[:, :, 2]) / 255.0
            A = np.clip(np.rint(196.0 + 59.0 * lum), 196, 255).astype(np.uint8)
            rgba = np.dstack([rgb, A])
            source = str(READONLY_LAVASCROLL_PATH)
        except Exception:
            rgba = None

    if rgba is None:
        rgba = _synthesize_lava_sludge(rng, size=size)

    stats = {
        "source": source,
        "alpha_min": int(rgba[:, :, 3].min()),
        "alpha_max": int(rgba[:, :, 3].max()),
        "rgb_mean": [round(float(rgba[:, :, c].mean()), 2) for c in range(3)],
    }
    return rgba, stats


def _edge_wrap_metrics(rgba: np.ndarray) -> dict:
    """Compare wrap-around edge pixel deltas against interior adjacent-pixel deltas."""
    arr = rgba[:, :, :3].astype(np.float64)
    wrap_lr = np.abs(arr[:, 0, :] - arr[:, -1, :])
    wrap_tb = np.abs(arr[0, :, :] - arr[-1, :, :])
    int_lr = np.abs(arr[:, 1:, :] - arr[:, :-1, :])
    int_tb = np.abs(arr[1:, :, :] - arr[:-1, :, :])
    return {
        "wrap_lr_mean": round(float(wrap_lr.mean()), 3),
        "int_lr_mean": round(float(int_lr.mean()), 3),
        "wrap_tb_mean": round(float(wrap_tb.mean()), 3),
        "int_tb_mean": round(float(int_tb.mean()), 3),
        "wrap_lr_max": round(float(wrap_lr.max()), 3),
        "wrap_tb_max": round(float(wrap_tb.max()), 3),
    }


def _verify_and_save(path: Path, rgba: np.ndarray, label: str) -> dict:
    assert rgba.shape == (TEX_SIZE, TEX_SIZE, 4), f"{label}: bad shape {rgba.shape}"
    assert rgba.dtype == np.uint8, f"{label}: bad dtype {rgba.dtype}"
    path.parent.mkdir(parents=True, exist_ok=True)
    Image.fromarray(rgba, mode="RGBA").save(path, format="PNG")
    # Reload from disk to verify lossless PNG round-trip
    with Image.open(path) as img:
        assert img.mode == "RGBA", f"{label}: saved mode {img.mode}"
        assert img.size == (TEX_SIZE, TEX_SIZE), f"{label}: saved size {img.size}"
        reloaded = np.asarray(img)
        assert np.array_equal(reloaded, rgba), f"{label}: PNG round-trip mismatch"
    return _edge_wrap_metrics(rgba)


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate SJ4 WP-RR10 flowmap showcase textures.")
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=_repo_root() / "base" / "textures" / "sj4_showcase",
        help="Output directory (defaults to base/textures/sj4_showcase).",
    )
    args = parser.parse_args()
    out_dir: Path = args.out_dir.resolve()

    # Deterministic independent RNG streams derived from SEED = 1443
    ss = np.random.SeedSequence(SEED)
    rng_curl, rng_noise, rng_lava = [np.random.default_rng(child) for child in ss.spawn(3)]

    curl_rgba, curl_stats = generate_curl_flow(rng_curl, TEX_SIZE)
    assert abs(curl_stats["mean_R"] - 128.0) <= 0.1, f"mean_R drift: {curl_stats['mean_R']}"
    assert abs(curl_stats["mean_G"] - 128.0) <= 0.1, f"mean_G drift: {curl_stats['mean_G']}"
    assert 0.50 <= curl_stats["mean_v2"] <= 0.60, f"mean_v2 out of target [0.50..0.60]: {curl_stats['mean_v2']}"
    assert curl_stats["div_to_curl_ratio"] < 0.08, f"divergence too large: {curl_stats['div_to_curl_ratio']}"
    assert int(curl_rgba[:, :, 0].min()) >= 1 and int(curl_rgba[:, :, 1].min()) >= 1
    assert np.all(curl_rgba[:, :, 2] == 128) and np.all(curl_rgba[:, :, 3] == 255)
    curl_wrap = _verify_and_save(out_dir / "fluid_curl_flow.png", curl_rgba, "fluid_curl_flow")

    noise_rgba, noise_stats = generate_flow_noise(rng_noise, TEX_SIZE)
    assert noise_stats["hist_min_count"] == 256 and noise_stats["hist_max_count"] == 256
    assert np.array_equal(noise_rgba[:, :, 0], noise_rgba[:, :, 1])
    assert np.array_equal(noise_rgba[:, :, 0], noise_rgba[:, :, 2])
    assert np.all(noise_rgba[:, :, 3] == 255)
    noise_wrap = _verify_and_save(out_dir / "fluid_flow_noise.png", noise_rgba, "fluid_flow_noise")

    lava_rgba, lava_stats = generate_lava_sludge(rng_lava, TEX_SIZE)
    assert lava_stats["alpha_min"] >= 196 and lava_stats["alpha_max"] <= 255
    lava_wrap = _verify_and_save(out_dir / "lava_sludge.png", lava_rgba, "lava_sludge")

    print(f"Generated WP-RR10 SJ4 textures in {out_dir} (seed={SEED}):")
    print(f"  fluid_curl_flow.png : {curl_stats} | wrap={curl_wrap}")
    print(f"  fluid_flow_noise.png: {noise_stats} | wrap={noise_wrap}")
    print(f"  lava_sludge.png     : {lava_stats} | wrap={lava_wrap}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
