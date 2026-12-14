"""
Synthesize stock-anchored 512x512 remastered Ice (ice.dml) terrain tiles — ALL 102 unique
tiles used across IceRidge, Snowblind, BloodRunsCold, Valhalla, ADishBestServedCold,
SeekAndDestroy, 4_Commander_TargetLaser, and 8_Destroy — PLUS matched 512x512
Normal/Roughness/Micro-AO maps (<stem>_nrm.png) and seamless snow/ice world-space detail maps.

Balanced Direct-Albedo Remaster Design (per Terrain-remaster-plan.md):
1. All physical surface regions render directly from crisp generated high-res seamless
   albedo masters (ZERO 1998 blurry stock paint smears underneath).
2. Preserves exact physical material boundaries and iconic Tribes Ice landmarks:
   - D: Wind-sculpted alpine drift snow (Snow, fType=8)
   - F: Smooth wind-packed alpine snowfield (Snow, fType=8)
   - I: Frosted glacial blue-white ice sheets with stock-aligned deep cyan-teal fissures (Ice, fType=9)
   - Y: Dark weathered charcoal-brown alpine bedrock & frozen scree (Stone, fType=12)
   - X: Patchy wind-blown snow over exposed alpine rock/scree (PackedEarth, fType=14)
   - ipath1..3: Groomed wind-swept snow trails (Snow, fType=8)
   - ipath4..5, ipathcurve1*: Exposed rocky scree mountain trails cutting through snow
3. Reads stock 128x128 tiles directly from C:\\realstocktribe\\base\\iceDML.zip + iceTerrain.zip
   and master albedos from assets\\ice_masters\\ (100% self-contained & reproducible).
"""

import hashlib
import io
import os
import re
import zipfile
import numpy as np
from PIL import Image, ImageDraw, ImageFilter


def make_seamless_master(img_rgb: np.ndarray, target_size: int = 512, blend_frac: float = 0.14) -> np.ndarray:
    """Convert a uniform top-down RGB master into a strictly periodic target_size^2 tile."""
    im = Image.fromarray(np.clip(img_rgb * 255.0, 0, 255).astype(np.uint8), mode="RGB")
    im = im.resize((target_size, target_size), Image.Resampling.LANCZOS)
    a = np.asarray(im, dtype=np.float32) / 255.0

    shifted = np.roll(np.roll(a, target_size // 2, axis=0), target_size // 2, axis=1)
    y = np.linspace(-1.0, 1.0, target_size, dtype=np.float32)[:, None]
    x = np.linspace(-1.0, 1.0, target_size, dtype=np.float32)[None, :]
    ax = np.abs(x)
    ay = np.abs(y)
    band = blend_frac
    wx = np.clip((ax - (1.0 - band)) / band, 0.0, 1.0)
    wy = np.clip((ay - (1.0 - band)) / band, 0.0, 1.0)
    wx = wx * wx * (3.0 - 2.0 * wx)
    wy = wy * wy * (3.0 - 2.0 * wy)
    w_seam = np.maximum(wx, wy)[:, :, None]
    return a * (1.0 - w_seam) + shifted * w_seam


def gaussian_blur_periodic(arr: np.ndarray, radius: float) -> np.ndarray:
    pad = max(8, int(radius * 3.2))
    if arr.ndim == 2:
        padded = np.pad(arr, ((pad, pad), (pad, pad)), mode="wrap")
        im = Image.fromarray(np.clip(padded * 255.0, 0, 255).astype(np.uint8), mode="L")
        blurred = np.asarray(im.filter(ImageFilter.GaussianBlur(radius=radius)), dtype=np.float32) / 255.0
        return blurred[pad:-pad, pad:-pad]
    padded = np.pad(arr, ((pad, pad), (pad, pad), (0, 0)), mode="wrap")
    im = Image.fromarray(np.clip(padded * 255.0, 0, 255).astype(np.uint8), mode="RGB")
    blurred = np.asarray(im.filter(ImageFilter.GaussianBlur(radius=radius)), dtype=np.float32) / 255.0
    return blurred[pad:-pad, pad:-pad, :]


def gaussian_blur_edge(arr: np.ndarray, radius: float) -> np.ndarray:
    pad = max(8, int(radius * 3.2))
    padded = np.pad(arr, ((pad, pad), (pad, pad), (0, 0)), mode="edge")
    im = Image.fromarray(np.clip(padded * 255.0, 0, 255).astype(np.uint8), mode="RGB")
    blurred = np.asarray(im.filter(ImageFilter.GaussianBlur(radius=radius)), dtype=np.float32) / 255.0
    return blurred[pad:-pad, pad:-pad, :]


def gaussian_blur_mask(mask: np.ndarray, radius: float) -> np.ndarray:
    pad = max(6, int(radius * 3.2))
    padded = np.pad(mask, ((pad, pad), (pad, pad)), mode="edge")
    im = Image.fromarray(np.clip(padded * 255.0, 0, 255).astype(np.uint8), mode="L")
    blurred = np.asarray(im.filter(ImageFilter.GaussianBlur(radius=radius)), dtype=np.float32) / 255.0
    return blurred[pad:-pad, pad:-pad]


def smoothstep(e0: float, e1: float, x: np.ndarray) -> np.ndarray:
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def sobel_periodic(h: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    p = np.pad(h, ((1, 1), (1, 1)), mode="wrap")
    gx = (
        -p[:-2, :-2] + p[:-2, 2:]
        - 2.0 * p[1:-1, :-2] + 2.0 * p[1:-1, 2:]
        - p[2:, :-2] + p[2:, 2:]
    ) * 0.125
    gy = (
        -p[:-2, :-2] - 2.0 * p[:-2, 1:-1] - p[:-2, 2:]
        + p[2:, :-2] + 2.0 * p[2:, 1:-1] + p[2:, 2:]
    ) * 0.125
    return gx, gy


def sobel_edge(h: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    p = np.pad(h, ((1, 1), (1, 1)), mode="edge")
    gx = (
        -p[:-2, :-2] + p[:-2, 2:]
        - 2.0 * p[1:-1, :-2] + 2.0 * p[1:-1, 2:]
        - p[2:, :-2] + p[2:, 2:]
    ) * 0.125
    gy = (
        -p[:-2, :-2] - 2.0 * p[:-2, 1:-1] - p[:-2, 2:]
        + p[2:, :-2] + 2.0 * p[2:, 1:-1] + p[2:, 2:]
    ) * 0.125
    return gx, gy


ALL_KEYS = ("snow_drift", "snow_packed", "glacial_ice", "alpine_rock")


def build_master_surface_maps(master_rgb: np.ndarray, mat_key: str) -> dict:
    """Build periodic normal (nx, ny), roughness, micro-AO, and world-space micro-detail maps."""
    lum = (
        0.299 * master_rgb[:, :, 0]
        + 0.587 * master_rgb[:, :, 1]
        + 0.114 * master_rgb[:, :, 2]
    )
    h_norm = (lum - lum.mean()) / (lum.std() + 1e-4)
    h_01 = np.clip(h_norm * 0.22 + 0.5, 0.0, 1.0)

    h_fine = gaussian_blur_periodic(h_01, 0.7)
    h_mid = gaussian_blur_periodic(h_01, 2.4)
    gx_f, gy_f = sobel_periodic(h_fine)
    gx_m, gy_m = sobel_periodic(h_mid)

    profiles = {
        # (fine_w, mid_w, nrm_gain, rough_base, rough_var, ao_strength)
        "snow_drift":  (0.46, 0.54, 2.9, 0.68, 0.08, 0.14),
        "snow_packed": (0.60, 0.40, 2.3, 0.64, 0.08, 0.12),
        "glacial_ice": (0.64, 0.36, 2.4, 0.34, 0.09, 0.12),
        "alpine_rock": (0.56, 0.44, 4.6, 0.80, 0.11, 0.26),
    }
    fw, mw, gain, r_base, r_var, ao_str = profiles[mat_key]
    gx = (gx_f * fw + gx_m * mw) * gain
    gy = (gy_f * fw + gy_m * mw) * gain

    inv_len = 1.0 / np.sqrt(gx * gx + gy * gy + 1.0)
    nx = -gx * inv_len
    ny = -gy * inv_len

    rough = np.clip(r_base - (h_01 - 0.5) * r_var * 2.0, 0.25, 0.98)

    h_local = gaussian_blur_periodic(h_01, 6.0)
    cavity = np.clip((h_01 - h_local) * 2.5, -1.0, 0.5)
    ao = np.clip(1.0 + cavity * ao_str, 0.72, 1.0)
    ao = np.clip(ao * (0.94 / max(float(ao.mean()), 0.5)), 0.72, 1.0)

    lum_low = gaussian_blur_periodic(lum, 8.0)
    albedo_hp = (lum / np.maximum(lum_low, 0.08)) - 1.0
    det_r = np.clip(0.5 + albedo_hp * 0.68, 0.0, 1.0)
    gx_d, gy_d = sobel_periodic(gaussian_blur_periodic(h_01, 0.6))
    det_nx = np.clip(0.5 - gx_d * gain * 0.80, 0.0, 1.0)
    det_ny = np.clip(0.5 - gy_d * gain * 0.80, 0.0, 1.0)
    det_a = np.clip(0.5 + (h_01 - h_local) * 1.3, 0.0, 1.0)
    detail_rgba = np.stack([det_r, det_nx, det_ny, det_a], axis=2)

    return {
        "nx": nx,
        "ny": ny,
        "rough": rough,
        "ao": ao,
        "detail_rgba": detail_rgba,
    }


def color_calibrate_master(master: np.ndarray, target_mean_rgb: np.ndarray, target_std_scale: float = 1.0) -> np.ndarray:
    m_mean = master.mean(axis=(0, 1))
    gain = target_mean_rgb / np.maximum(m_mean, 1e-4)
    cal = master * gain[None, None, :]
    if abs(target_std_scale - 1.0) > 1e-3:
        c_mean = cal.mean(axis=(0, 1), keepdims=True)
        cal = c_mean + (cal - c_mean) * target_std_scale
    return np.clip(cal, 0.01, 0.99)


def parse_ice_corners(stem: str) -> str | None:
    """Return 4-char corner code (TL, TR, BR, BL) in uppercase for standard iXXXX[digits] tiles."""
    s = stem.lower()
    if s.startswith("ipath"):
        return None
    base = s.rstrip("0123456789")
    if len(base) == 5 and base[0] == "i":
        if all(ch in "dfixy" for ch in base[1:5]):
            return base[1:5].upper()
    return None


def corner_bilinear_mask(corners: str, letter_set: str, size: int) -> np.ndarray:
    """
    Smooth bilinear spatial prior from Tribes' verified image-space corner layout:
    c0=TL, c1=TR, c2=BR, c3=BL (matches idyyy, iyddd, iyydd, idxyy, iydxx, iixyy).
    """
    c_tl = 1.0 if corners[0] in letter_set else 0.0
    c_tr = 1.0 if corners[1] in letter_set else 0.0
    c_br = 1.0 if corners[2] in letter_set else 0.0
    c_bl = 1.0 if corners[3] in letter_set else 0.0
    u = np.linspace(0.0, 1.0, size, dtype=np.float32)[None, :]
    v = np.linspace(0.0, 1.0, size, dtype=np.float32)[:, None]
    # Smoothstep u and v slightly so corners stay clean while mid-tile transitions remain organic
    us = u * u * (3.0 - 2.0 * u)
    vs = v * v * (3.0 - 2.0 * v)
    top = c_tl * (1.0 - us) + c_tr * us
    bot = c_bl * (1.0 - us) + c_br * us
    return top * (1.0 - vs) + bot * vs


def extract_ice_fissure_depth(stock_rgb: np.ndarray, ice_grain_h: np.ndarray) -> np.ndarray:
    """
    Extract crisp stock-aligned glacial cyan-teal ice fissures (iiiii* and *I* transitions).
    Stock ice cracks uniquely have strongly positive teal chroma (min(g,b) - r up to +0.30)
    combined with local darkness (lum < 0.80), while snow is bright white and alpine rock is
    warm brown (teal <= 0).
    """
    r = stock_rgb[:, :, 0]
    g = stock_rgb[:, :, 1]
    b = stock_rgb[:, :, 2]
    lum = 0.299 * r + 0.587 * g + 0.114 * b
    teal = np.minimum(g, b) - r

    # Combine teal chroma and darkness so both deep dark-teal cores and turquoise fracture rims register
    dark = np.clip((0.83 - lum) / 0.52, 0.0, 1.0)
    teal_gate = smoothstep(0.032, 0.115, teal)
    raw = dark * (0.35 + 0.65 * teal_gate)

    # Crisp fracture edge modulation using high-res glacial ice micro-vein height (zero border shift!)
    vein_mod = (ice_grain_h - 0.5) * 0.14
    depth = smoothstep(0.09, 0.72, raw - vein_mod * smoothstep(0.05, 0.25, raw) * (1.0 - smoothstep(0.55, 0.85, raw)))
    return gaussian_blur_mask(depth, 0.65)


def synthesize_tile(
    stock_128: Image.Image,
    stem: str,
    masters_cal: dict,
    surf_maps: dict,
    out_size: int = 512,
) -> tuple[Image.Image, Image.Image, dict]:
    s128 = np.asarray(stock_128.convert("RGB"), dtype=np.float32) / 255.0
    pad128 = np.pad(s128, ((8, 8), (8, 8), (0, 0)), mode="edge")
    im_pad = Image.fromarray(np.clip(pad128 * 255.0, 0, 255).astype(np.uint8), mode="RGB")
    scale = out_size // 128
    up_pad = np.asarray(
        im_pad.resize((im_pad.width * scale, im_pad.height * scale), Image.Resampling.LANCZOS),
        dtype=np.float32,
    ) / 255.0
    m = 8 * scale
    s_up = up_pad[m:-m, m:-m, :]

    digest = hashlib.md5(stem.lower().encode("ascii")).digest()
    sx = int.from_bytes(digest[0:2], "little") % out_size
    sy = int.from_bytes(digest[2:4], "little") % out_size
    rot_k = digest[4] & 3

    def xform_map(arr: np.ndarray) -> np.ndarray:
        r = np.roll(np.roll(arr, sy, axis=0), sx, axis=1)
        if rot_k:
            r = np.rot90(r, rot_k)
        return r

    def xform_normal(nx: np.ndarray, ny: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
        rx = np.roll(np.roll(nx, sy, axis=0), sx, axis=1)
        ry = np.roll(np.roll(ny, sy, axis=0), sx, axis=1)
        for _ in range(rot_k):
            rx = np.rot90(rx, 1)
            ry = np.rot90(ry, 1)
            rx, ry = ry, -rx
        return rx, ry

    rolled_m = {}
    rolled_surf = {}
    for k in ALL_KEYS:
        rolled_m[k] = xform_map(masters_cal[k])
        rnx, rny = xform_normal(surf_maps[k]["nx"], surf_maps[k]["ny"])
        rolled_surf[k] = {
            "nx": rnx,
            "ny": rny,
            "rough": xform_map(surf_maps[k]["rough"]),
            "ao": xform_map(surf_maps[k]["ao"]),
        }

    # High-res rock & ice height fields for natural crisp boundary breakup
    rock_lum = (
        0.299 * rolled_m["alpine_rock"][:, :, 0]
        + 0.587 * rolled_m["alpine_rock"][:, :, 1]
        + 0.114 * rolled_m["alpine_rock"][:, :, 2]
    )
    rock_h = np.clip((rock_lum - rock_lum.mean()) / (rock_lum.std() * 2.5 + 1e-4) + 0.5, 0.0, 1.0)

    ice_lum = (
        0.299 * rolled_m["glacial_ice"][:, :, 0]
        + 0.587 * rolled_m["glacial_ice"][:, :, 1]
        + 0.114 * rolled_m["glacial_ice"][:, :, 2]
    )
    ice_h = np.clip((ice_lum - ice_lum.mean()) / (ice_lum.std() * 2.5 + 1e-4) + 0.5, 0.0, 1.0)

    corners = parse_ice_corners(stem)
    low = stem.lower()
    is_ipath = low.startswith("ipath")

    zeros = np.zeros((out_size, out_size), dtype=np.float32)
    ones = np.ones((out_size, out_size), dtype=np.float32)

    s_clean = gaussian_blur_edge(s_up, 1.8)
    r, g, b = s_clean[:, :, 0], s_clean[:, :, 1], s_clean[:, :, 2]
    lum = 0.299 * r + 0.587 * g + 0.114 * b
    warm = r - b
    teal = np.minimum(g, b) - r

    # Determine which materials can appear on this tile
    if corners is not None:
        has_d = "D" in corners
        has_f = "F" in corners
        has_i = "I" in corners
        has_x = "X" in corners
        has_y = "Y" in corners
        has_rock = has_x or has_y
        has_snow = has_d or has_f or has_x
    else:
        # ipath* tiles: snow trails (ipath1..3) vs rocky snow trails (ipath4..5, ipathcurve1*)
        has_d = False
        has_f = True
        has_i = False
        has_x = False
        has_y = False
        has_rock = True
        has_snow = True

    # 1) Rock mask (Y, exposed scree in X, and rocky paths in ipath4..5 / ipathcurve1*)
    # Rock is uniquely dark AND warm-brown (r >= b, teal <= 0.01), never cyan-teal!
    if corners is not None and set(corners) == {"Y"}:
        w_rock = ones.copy()
    elif has_rock:
        rock_score = (0.72 - lum) * 2.2 + (warm + 0.015) * 4.5 - np.maximum(teal, 0.0) * 6.0
        # Natural wind-blown snow-over-scree transition: crisp pebble breakup + frosted feather rim
        h_mod = (rock_h - 0.5) * 0.24
        w_rock = smoothstep(0.10, 0.66, rock_score + h_mod)
        # Gate out pure white snow highlights (lum > 0.80 & warm < 0)
        w_rock = w_rock * (1.0 - smoothstep(0.75, 0.86, lum))
        w_rock = gaussian_blur_mask(w_rock, 1.35)
        # If no rock pixels detected at all on ipath1..3, keep strictly 0
        if is_ipath and float(w_rock.mean()) < 0.004:
            w_rock = zeros.copy()
    else:
        w_rock = zeros.copy()

    w_nonrock = np.clip(1.0 - w_rock, 0.0, 1.0)

    # 2) Glacial Ice vs Snow split inside non-rock pixels
    fissure_depth = zeros.copy()
    if has_i:
        fissure_depth = extract_ice_fissure_depth(s_up, ice_h) * w_nonrock
        if corners is not None and set(corners) == {"I"}:
            w_ice_rel = ones.copy()
        else:
            # Combine bilinear corner prior with fissure proximity aura so ice plates wrap their cracks cleanly
            prior_i = corner_bilinear_mask(corners, "I", out_size) if corners else zeros
            crack_aura = smoothstep(0.03, 0.24, gaussian_blur_mask(fissure_depth, 18.0))
            w_ice_rel = np.clip(np.maximum(prior_i, crack_aura * 0.92), 0.0, 1.0)
            w_ice_rel = gaussian_blur_mask(w_ice_rel, 2.5)
    else:
        w_ice_rel = zeros.copy()

    w_ice = w_nonrock * w_ice_rel
    w_snow_total = np.clip(w_nonrock - w_ice, 0.0, 1.0)

    # 3) Drift Snow (D) vs Packed Snow (F) split inside w_snow_total
    if has_d and not has_f:
        w_drift = w_snow_total
        w_packed = zeros.copy()
    elif has_f and not has_d:
        w_drift = zeros.copy()
        w_packed = w_snow_total
    elif has_d and has_f and corners is not None:
        # Smooth bilinear corner blend between D and F (both are Snow fType=8 with identical luminance)
        d_prior = corner_bilinear_mask(corners, "D", out_size)
        f_prior = corner_bilinear_mask(corners, "F", out_size)
        denom = d_prior + f_prior
        d_frac = np.where(denom > 1e-4, d_prior / np.maximum(denom, 1e-4), 0.5)
        w_drift = w_snow_total * d_frac
        w_packed = w_snow_total * (1.0 - d_frac)
    else:
        # X-only or X+Y tiles without explicit D/F: use crisp snow_drift for windblown snow patches
        w_drift = w_snow_total
        w_packed = zeros.copy()

    # Subtle macro luminance modulation so stock snowdrift shading & ipath1..3 groomed tracks stay readable!
    s_macro_broad = gaussian_blur_edge(s_up, 14.0 if not is_ipath else 7.0)
    s_broad_lum = (
        0.299 * s_macro_broad[:, :, 0]
        + 0.587 * s_macro_broad[:, :, 1]
        + 0.114 * s_macro_broad[:, :, 2]
    )
    snow_ref = float(s_broad_lum[w_snow_total > 0.5].mean()) if (w_snow_total > 0.5).any() else 0.89
    rock_ref = float(s_broad_lum[w_rock > 0.5].mean()) if (w_rock > 0.5).any() else 0.31

    snow_rel = np.clip(s_broad_lum / max(snow_ref, 0.50), 0.86, 1.10)
    rock_rel = np.clip(s_broad_lum / max(rock_ref, 0.15), 0.78, 1.22)

    snow_mod_gain = 0.42 if is_ipath else 0.24
    c_drift = rolled_m["snow_drift"] * (1.0 + (snow_rel - 1.0) * snow_mod_gain)[:, :, None]
    c_packed = rolled_m["snow_packed"] * (1.0 + (snow_rel - 1.0) * snow_mod_gain)[:, :, None]
    c_rock = rolled_m["alpine_rock"] * (1.0 + (rock_rel - 1.0) * 0.26)[:, :, None]
    # Natural wind-blown frost dusting on exposed alpine rock right where it meets snow banks
    if float(w_rock.min()) < 0.95 and float(w_rock.max()) > 0.05:
        snow_near = gaussian_blur_mask(w_nonrock, 4.5)
        frost_dust = np.clip(snow_near * (0.45 + 0.55 * rock_h) * 0.42, 0.0, 0.34)
        frost_col = np.array([208.0, 218.0, 226.0], dtype=np.float32) / 255.0
        c_rock = c_rock * (1.0 - frost_dust[:, :, None]) + frost_col[None, None, :] * frost_dust[:, :, None]

    # Glacial Ice: bright frosted plates + translucent cyan-teal stress fissures aligned 100% to stock!
    c_ice_plate = rolled_m["glacial_ice"] * (1.0 + (snow_rel - 1.0) * 0.16)[:, :, None]
    if has_i and float(fissure_depth.max()) > 0.01:
        # Soft translucent turquoise subsurface refraction halo + sharp deep glacial cyan-teal crack core
        f_halo = smoothstep(0.03, 0.55, gaussian_blur_mask(fissure_depth, 3.2)) * 0.48
        f_rim = np.clip(fissure_depth * 1.40, 0.0, 1.0)
        f_core = smoothstep(0.30, 0.90, fissure_depth)
        ice_halo_col = np.array([154.0, 200.0, 205.0], dtype=np.float32) / 255.0
        ice_subsurface = np.array([112.0, 170.0, 178.0], dtype=np.float32) / 255.0
        ice_deep_teal = np.array([42.0, 98.0, 104.0], dtype=np.float32) / 255.0
        # Modulate fissure tone slightly with high-res ice crystal texture so cracks have crisp sparkle
        crys = np.clip(0.84 + 0.32 * ice_h, 0.78, 1.16)[:, :, None]
        c_ice_tinted = c_ice_plate * (1.0 - f_halo[:, :, None]) + (ice_halo_col[None, None, :] * crys) * f_halo[:, :, None]
        fissure_col = (
            ice_subsurface[None, None, :] * (1.0 - f_core[:, :, None])
            + ice_deep_teal[None, None, :] * f_core[:, :, None]
        ) * crys
        c_ice = c_ice_tinted * (1.0 - f_rim[:, :, None] * 0.90) + fissure_col * (f_rim[:, :, None] * 0.90)
    else:
        c_ice = c_ice_plate

    out = np.clip(
        w_drift[:, :, None] * c_drift
        + w_packed[:, :, None] * c_packed
        + w_ice[:, :, None] * c_ice
        + w_rock[:, :, None] * c_rock,
        0.0,
        1.0,
    )
    albedo_im = Image.fromarray((out * 255.0 + 0.5).astype(np.uint8), mode="RGB")

    # Blend matched tangent normals, roughness, and micro-AO
    weights = {
        "snow_drift": w_drift,
        "snow_packed": w_packed,
        "glacial_ice": w_ice,
        "alpine_rock": w_rock,
    }
    nx = sum(weights[k] * rolled_surf[k]["nx"] for k in ALL_KEYS)
    ny = sum(weights[k] * rolled_surf[k]["ny"] for k in ALL_KEYS)
    rough = sum(weights[k] * rolled_surf[k]["rough"] for k in ALL_KEYS)
    ao = sum(weights[k] * rolled_surf[k]["ao"] for k in ALL_KEYS)

    # Carve crisp recessed glacial ice fissures into normal/roughness/AO!
    if has_i and float(fissure_depth.max()) > 0.01:
        fgx, fgy = sobel_edge(gaussian_blur_mask(fissure_depth, 1.1))
        nx = nx + fgx * 1.45
        ny = ny + fgy * 1.45
        # Glossy sheared ice inside fractures catches crisp alpine sun glints
        rough = np.clip(rough * (1.0 - fissure_depth * 0.25), 0.25, 0.98)
        ao = np.clip(ao * (1.0 - fissure_depth * 0.24), 0.66, 1.0)

    # Crisp snow-bank overhang normal lip wherever bright snow meets exposed dark alpine rock!
    if float(w_rock.min()) < 0.95 and float(w_rock.max()) > 0.05:
        egx, egy = sobel_edge(gaussian_blur_mask(w_nonrock, 1.8))
        nx = nx - egx * 0.68
        ny = ny - egy * 0.68
        edge_mag = np.sqrt(egx * egx + egy * egy)
        ao = np.clip(ao * (1.0 - np.clip(edge_mag * 0.58, 0.0, 0.16)), 0.66, 1.0)

    n_len = np.sqrt(nx * nx + ny * ny + 1.0)
    nx = np.clip(nx / n_len, -0.98, 0.98)
    ny = np.clip(ny / n_len, -0.98, 0.98)

    nrm_rgba = np.stack([
        np.clip(0.5 + 0.5 * nx, 0.0, 1.0),
        np.clip(0.5 + 0.5 * ny, 0.0, 1.0),
        np.clip(rough, 0.0, 1.0),
        np.clip(ao, 0.0, 1.0),
    ], axis=2)
    nrm_im = Image.fromarray((nrm_rgba * 255.0 + 0.5).astype(np.uint8), mode="RGBA")
    info = {k: float(weights[k].mean()) for k in ALL_KEYS if float(weights[k].mean()) > 0.01}
    if float(fissure_depth.mean()) > 0.005:
        info["crack"] = float(fissure_depth.mean())
    return albedo_im, nrm_im, info


def load_ice_stock_tiles(tribes_base: str) -> list[tuple[str, Image.Image]]:
    """Read all unique terrain tile images referenced in ice.dml from iceDML.zip."""
    with zipfile.ZipFile(os.path.join(tribes_base, "iceTerrain.zip")) as zf:
        dml = zf.read("ice.dml")
    raw_names = [m.decode("ascii", "ignore") for m in re.findall(rb"[A-Za-z0-9_]+\.bmp", dml, re.I)]
    seen = set()
    ordered_stems = []
    for n in raw_names:
        st = os.path.splitext(n)[0]
        low = st.lower()
        if low not in seen:
            seen.add(low)
            ordered_stems.append(st)

    tiles = []
    with zipfile.ZipFile(os.path.join(tribes_base, "iceDML.zip")) as zf:
        by_stem = {
            os.path.splitext(os.path.basename(n))[0].lower(): n
            for n in zf.namelist()
            if n.lower().endswith((".bmp", ".png"))
        }
        for st in ordered_stems:
            zpath = by_stem.get(st.lower())
            if not zpath:
                continue
            im = Image.open(io.BytesIO(zf.read(zpath))).convert("RGB")
            tiles.append((st, im))
    return tiles


def main():
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    masters_dir = os.path.join(repo_root, "assets", "ice_masters")
    tribes_base = r"C:\realstocktribe\base"
    tex_dir = r"C:\realstocktribe\plugins\TangerineTrees\textures"
    det_dir = r"C:\realstocktribe\plugins\TangerineTrees\detail"
    out_preview_dir = r"C:\Users\c\.gemini\antigravity\brain\e3fea66e-5ae4-4ffe-b547-adde3e6bb9e6\scratch"
    os.makedirs(tex_dir, exist_ok=True)
    os.makedirs(det_dir, exist_ok=True)
    os.makedirs(out_preview_dir, exist_ok=True)

    master_paths = {
        "snow_drift":  os.path.join(masters_dir, "snow_drift.jpg"),
        "snow_packed": os.path.join(masters_dir, "snow_packed.jpg"),
        "glacial_ice": os.path.join(masters_dir, "glacial_ice.jpg"),
        "alpine_rock": os.path.join(masters_dir, "alpine_rock.jpg"),
    }

    # Stock-calibrated Ice archetype palettes (verified directly against iceDML.zip base tiles):
    target_means = {
        "snow_drift":  np.array([222.5, 230.8, 236.6], dtype=np.float32) / 255.0,
        "snow_packed": np.array([224.8, 232.0, 237.2], dtype=np.float32) / 255.0,
        "glacial_ice": np.array([218.0, 229.0, 233.0], dtype=np.float32) / 255.0,
        "alpine_rock": np.array([ 86.8,  78.4,  67.0], dtype=np.float32) / 255.0,
    }
    std_scales = {
        "snow_drift":  1.15,
        "snow_packed": 1.18,
        "glacial_ice": 1.18,
        "alpine_rock": 1.08,
    }

    print("Building 4 calibrated seamless Ice masters (snow_drift, snow_packed, glacial_ice, alpine_rock)...")
    masters_cal, surf_maps = {}, {}
    for k in ALL_KEYS:
        raw = np.asarray(Image.open(master_paths[k]).convert("RGB"), dtype=np.float32) / 255.0
        seamless = make_seamless_master(raw, target_size=512, blend_frac=0.14)
        cal = color_calibrate_master(seamless, target_means[k], std_scales[k])
        masters_cal[k] = cal
        surf_maps[k] = build_master_surface_maps(cal, k)
        cm = cal.mean(axis=(0, 1)) * 255.0
        print(f"  {k:12s}: mean=({cm[0]:5.1f},{cm[1]:5.1f},{cm[2]:5.1f}) rough={surf_maps[k]['rough'].mean():.2f}")

    # Export seamless world-space micro-detail textures for Snow (slice 4) & Glacial Ice (slice 5)
    det_snow = Image.fromarray((surf_maps["snow_packed"]["detail_rgba"] * 255.0 + 0.5).astype(np.uint8), mode="RGBA")
    det_snow.save(os.path.join(det_dir, "detail_snow.png"), optimize=True)
    det_ice = Image.fromarray((surf_maps["glacial_ice"]["detail_rgba"] * 255.0 + 0.5).astype(np.uint8), mode="RGBA")
    det_ice.save(os.path.join(det_dir, "detail_ice.png"), optimize=True)

    stock_tiles = load_ice_stock_tiles(tribes_base)
    print(f"Synthesizing ALL {len(stock_tiles)} ice.dml 512x512 albedo + normal pairs -> {tex_dir}")
    results = {}
    for idx, (stem, stock_im) in enumerate(stock_tiles, 1):
        albedo_im, nrm_im, info = synthesize_tile(stock_im, stem, masters_cal, surf_maps, out_size=512)
        albedo_im.save(os.path.join(tex_dir, stem + ".png"), optimize=True)
        nrm_im.save(os.path.join(tex_dir, stem + "_nrm.png"), optimize=True)
        results[stem.lower()] = (stem, stock_im, albedo_im, info)
        if idx % 20 == 0 or idx == len(stock_tiles):
            print(f"  [{idx:3d}/{len(stock_tiles)}] synthesized...")

    # Visual verification contact sheet (stock vs remaster across bases, transitions & paths)
    sample_stems = [
        "idddd", "iffff", "iiiii", "ixxxx",
        "iyyyy", "idiii", "idyyy", "iyiii",
        "idxyy", "iixyy", "ixyyy", "idfii",
        "ipath2", "ipath4b", "ipath5", "ipathcurve1",
    ]
    tw = 192
    pad = 8
    cols = 4
    rows = (len(sample_stems) + cols - 1) // cols
    comp = Image.new("RGB", (cols * (tw * 2 + pad * 2) + pad, rows * (tw + 24) + pad), (20, 20, 24))
    draw = ImageDraw.Draw(comp)
    for i, low in enumerate(sample_stems):
        if low not in results:
            continue
        st, s_im, r_im, info = results[low]
        r, c = divmod(i, cols)
        x0 = pad + c * (tw * 2 + pad * 2)
        y0 = pad + r * (tw + 24)
        comp.paste(s_im.resize((tw, tw), Image.Resampling.BILINEAR), (x0, y0))
        comp.paste(r_im.resize((tw, tw), Image.Resampling.LANCZOS), (x0 + tw + 4, y0))
        summary = " ".join(f"{k[:2]}:{v*100:.0f}%" for k, v in sorted(info.items(), key=lambda kv: -kv[1])[:3])
        draw.text((x0 + 2, y0 + tw + 4), f"{st} STOCK | REMASTER ({summary})", fill=(170, 235, 250))
    comp_path = os.path.join(out_preview_dir, "ice_compare.png")
    comp.save(comp_path)

    # Multi-tile stitch checks across Ice material chains (IceRidge / Snowblind / Valhalla)
    chains = [
        ("D -> D-III -> I -> I-YYY -> Y", ["idddd", "idiii", "iiiii", "iiyyy", "iyyyy"]),
        ("F -> F-XXX -> X -> X-YYY -> Y", ["iffff", "ifxxx", "ixxxx", "ixyyy", "iyyyy"]),
        ("I -> I1 -> I2 -> I3 (seamless crack continuity)", ["iiiii", "iiiii1", "iiiii2", "iiiii3"]),
    ]
    stw = 160
    max_n = max(len(ch[1]) for ch in chains)
    stitch = Image.new("RGB", (max_n * stw + 16, len(chains) * (stw + 26) + 12), (20, 20, 24))
    sdraw = ImageDraw.Draw(stitch)
    for r, (label, stems_row) in enumerate(chains):
        y0 = 8 + r * (stw + 26)
        sdraw.text((8, y0), label, fill=(230, 230, 230))
        for c, low in enumerate(stems_row):
            if low in results:
                stitch.paste(results[low][2].resize((stw, stw), Image.Resampling.LANCZOS), (8 + c * stw, y0 + 18))
    stitch_path = os.path.join(out_preview_dir, "ice_stitch.png")
    stitch.save(stitch_path)
    print(f"Done! Saved {comp_path} and {stitch_path}")


if __name__ == "__main__":
    main()
