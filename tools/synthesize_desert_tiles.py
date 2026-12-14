"""
Synthesize stock-anchored 512x512 remastered Desert (desert.dml) terrain tiles — ALL 152 unique
tiles used across Desert_Of_Death, SandStorm, Fallen, TempleOfDoom, PeakPerformance, NoMan'sLand,
and 5_CTF — PLUS matched 512x512 Normal/Roughness/Micro-AO maps (<stem>_nrm.png).

Balanced Direct-Albedo Remaster Design (per Terrain-remaster-plan.md):
1. All physical surface regions render directly from crisp generated high-res seamless
   albedo masters (ZERO 1998 blurry stock paint smears underneath).
2. Preserves exact physical material boundaries and iconic Tribes Desert landmarks:
   - B: Bright sunlit apricot-cream fine wind-rippled dune sand (Sand, fType=10)
   - G: Medium warm beige-tan granulated desert flatland sand (Sand, fType=10)
   - A: Warm terracotta-salmon arid red-orange desert sand (Sand, fType=10)
   - S: Mottled sandstone scree, gravel & wind-swept sand pockets (PackedEarth, fType=14)
   - R: Dark weathered umber-brown fractured desert canyon bedrock (Stone, fType=12)
   - Y (dyyyy*): Weathered industrial grey concrete pads & sand-drifted tarmac (Concrete, fType=1)
   - droad*: Weathered concrete roads with recessed expansion joints, oxidized rust-brown
             lane stripes, and wind-blown desert sand drifts (Concrete, fType=1)
3. Reads stock 128x128 tiles directly from C:\\realstocktribe\\base\\desertDML.zip + desertTerrain.zip
   and master albedos from assets\\desert_masters\\ (100% self-contained & reproducible).
"""

import hashlib
import io
import os
import re
import struct
import zipfile
import numpy as np
from PIL import Image, ImageDraw, ImageFilter


ALL_KEYS = (
    "sand_fine",
    "sand_tan",
    "sand_terracotta",
    "desert_scree",
    "desert_rock",
    "desert_concrete",
)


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


def build_master_surface_maps(master_rgb: np.ndarray, mat_key: str) -> dict:
    """Build periodic normal (nx, ny), roughness, and micro-AO maps."""
    lum = (
        0.299 * master_rgb[:, :, 0]
        + 0.587 * master_rgb[:, :, 1]
        + 0.114 * master_rgb[:, :, 2]
    )
    h_norm = (lum - lum.mean()) / (lum.std() + 1e-4)
    h_01 = np.clip(h_norm * 0.22 + 0.5, 0.0, 1.0)

    h_fine = gaussian_blur_periodic(h_01, 0.7)
    h_mid = gaussian_blur_periodic(h_01, 2.5)
    gx_f, gy_f = sobel_periodic(h_fine)
    gx_m, gy_m = sobel_periodic(h_mid)

    profiles = {
        # (fine_w, mid_w, nrm_gain, rough_base, rough_var, ao_strength)
        "sand_fine":       (0.45, 0.55, 2.5, 0.74, 0.08, 0.13),
        "sand_tan":        (0.58, 0.42, 2.8, 0.76, 0.08, 0.15),
        "sand_terracotta": (0.50, 0.50, 2.7, 0.75, 0.08, 0.14),
        "desert_scree":    (0.58, 0.42, 4.1, 0.82, 0.10, 0.22),
        "desert_rock":     (0.54, 0.46, 5.0, 0.80, 0.12, 0.28),
        "desert_concrete": (0.64, 0.36, 2.1, 0.68, 0.08, 0.14),
    }
    fw, mw, gain, r_base, r_var, ao_str = profiles[mat_key]
    gx = (gx_f * fw + gx_m * mw) * gain
    gy = (gy_f * fw + gy_m * mw) * gain

    inv_len = 1.0 / np.sqrt(gx * gx + gy * gy + 1.0)
    nx = -gx * inv_len
    ny = -gy * inv_len

    rough = np.clip(r_base - (h_01 - 0.5) * r_var * 2.0, 0.28, 0.98)

    h_local = gaussian_blur_periodic(h_01, 6.0)
    cavity = np.clip((h_01 - h_local) * 2.5, -1.0, 0.5)
    ao = np.clip(1.0 + cavity * ao_str, 0.70, 1.0)
    ao = np.clip(ao * (0.94 / max(float(ao.mean()), 0.5)), 0.70, 1.0)

    return {
        "nx": nx,
        "ny": ny,
        "rough": rough,
        "ao": ao,
    }


def color_calibrate_master(master: np.ndarray, target_mean_rgb: np.ndarray, target_std_scale: float = 1.0) -> np.ndarray:
    m_mean = master.mean(axis=(0, 1))
    gain = target_mean_rgb / np.maximum(m_mean, 1e-4)
    cal = master * gain[None, None, :]
    if abs(target_std_scale - 1.0) > 1e-3:
        c_mean = cal.mean(axis=(0, 1), keepdims=True)
        cal = c_mean + (cal - c_mean) * target_std_scale
    return np.clip(cal, 0.01, 0.99)


def parse_desert_corners(stem: str) -> str | None:
    """Return 4-char corner code (TL, TR, BR, BL) in uppercase for standard dXXXX[digits] tiles."""
    s = stem.lower()
    if s.startswith("droad") or s.startswith("dyyyy"):
        return None
    m = re.match(r'^d([abgrs]{4})\d*$', s)
    if m:
        return m.group(1).upper()
    return None


def corner_bilinear_mask(corners: str, letter_set: str, size: int) -> np.ndarray:
    """
    Smooth bilinear spatial prior from Tribes' verified image-space corner layout:
    c0=TL, c1=TR, c2=BR, c3=BL (100% verified across all Desert corner pairs).
    """
    c_tl = 1.0 if corners[0] in letter_set else 0.0
    c_tr = 1.0 if corners[1] in letter_set else 0.0
    c_br = 1.0 if corners[2] in letter_set else 0.0
    c_bl = 1.0 if corners[3] in letter_set else 0.0
    u = np.linspace(0.0, 1.0, size, dtype=np.float32)[None, :]
    v = np.linspace(0.0, 1.0, size, dtype=np.float32)[:, None]
    us = u * u * (3.0 - 2.0 * u)
    vs = v * v * (3.0 - 2.0 * v)
    top = c_tl * (1.0 - us) + c_tr * us
    bot = c_bl * (1.0 - us) + c_br * us
    return top * (1.0 - vs) + bot * vs


def norm_height(rgb: np.ndarray) -> np.ndarray:
    lum = 0.299 * rgb[:, :, 0] + 0.587 * rgb[:, :, 1] + 0.114 * rgb[:, :, 2]
    return np.clip((lum - lum.mean()) / (lum.std() * 2.5 + 1e-4) + 0.5, 0.0, 1.0)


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

    rock_h = norm_height(rolled_m["desert_rock"])
    scree_h = norm_height(rolled_m["desert_scree"])
    sand_h = norm_height(rolled_m["sand_fine"])
    conc_h = norm_height(rolled_m["desert_concrete"])

    low = stem.lower()
    zeros = np.zeros((out_size, out_size), dtype=np.float32)
    ones = np.ones((out_size, out_size), dtype=np.float32)

    # =========================================================================
    # CASE 1: Concrete Roads (droad1..9*) — 35 tiles
    # =========================================================================
    if low.startswith("droad"):
        # High-precision stock signals (minimal blur to keep crisp architectural lines!)
        r_hi, g_hi, b_hi = s_up[:, :, 0], s_up[:, :, 1], s_up[:, :, 2]
        lum_hi = 0.299 * r_hi + 0.587 * g_hi + 0.114 * b_hi
        warm_hi = r_hi - b_hi

        s_sm = gaussian_blur_edge(s_up, 1.4)
        r_sm, g_sm, b_sm = s_sm[:, :, 0], s_sm[:, :, 1], s_sm[:, :, 2]
        lum_sm = 0.299 * r_sm + 0.587 * g_sm + 0.114 * b_sm
        warm_sm = r_sm - b_sm

        # Concrete base luminance anchored to this road tile's own neutral concrete pixels
        conc_px = (np.abs(warm_hi) < 0.035) & (lum_hi > 0.39) & (lum_hi < 0.72)
        conc_lum_target = float(lum_hi[conc_px].mean()) if conc_px.any() else 0.56
        conc_gain = conc_lum_target / max(float((0.299 * rolled_m["desert_concrete"][:, :, 0]
                                                 + 0.587 * rolled_m["desert_concrete"][:, :, 1]
                                                 + 0.114 * rolled_m["desert_concrete"][:, :, 2]).mean()), 0.20)
        c_conc = np.clip(rolled_m["desert_concrete"] * conc_gain, 0.02, 0.96)

        # Clean tarmac tiles without sand drifts (droad1..4, droad9)
        is_plain_tarmac = low.startswith("droad9")
        has_road_sand = low.startswith(("droad5", "droad6", "droad7", "droad8"))

        # Wind-blown sand drift mask (bright AND warm) — continuous translucent-to-opaque feathering!
        if has_road_sand:
            sand_score = (warm_sm - 0.022) * 4.4 + (lum_sm - 0.50) * 0.65 + (sand_h - 0.5) * 0.24
            w_sand = smoothstep(0.0, 0.88, sand_score) * smoothstep(0.42, 0.55, lum_sm)
            w_sand = gaussian_blur_mask(w_sand, 1.55)
            if float(w_sand.mean()) < 0.003:
                w_sand = zeros.copy()
        else:
            w_sand = zeros.copy()

        # Recessed expansion-joint grooves & weathered rust-brown lane stripe (underneath sand)
        if not is_plain_tarmac:
            # Relative-luminance groove detection so droad2 (brighter concrete) and droad4 (darker concrete)
            # BOTH extract continuous, crisp straight and 45-degree diagonal expansion joints!
            stripe_core = smoothstep(0.036, 0.066, warm_hi) * (1.0 - smoothstep(0.49, 0.57, lum_hi))
            groove_delta = conc_lum_target - lum_hi
            groove_raw = smoothstep(0.085, 0.195, groove_delta) * (1.0 - smoothstep(0.35, 0.72, w_sand))
            w_groove = np.clip(groove_raw * (1.0 - stripe_core * 0.72), 0.0, 1.0)
            w_groove = gaussian_blur_mask(w_groove, 0.50)

            w_stripe = stripe_core * (1.0 - w_groove * 0.85) * (1.0 - w_sand * 0.88)
            w_stripe = gaussian_blur_mask(w_stripe, 0.65)
        else:
            w_groove = zeros.copy()
            w_stripe = zeros.copy()

        # Rust-brown oxidized painted concrete strip (preserves crisp concrete grain underneath!)
        conc_grain = (conc_h - 0.5) * 0.14 + 1.0
        rust_col = np.array([115.0, 96.0, 93.0], dtype=np.float32) / 255.0
        c_stripe = np.clip(rust_col[None, None, :] * conc_grain[:, :, None], 0.02, 0.90)

        # Recessed dark mortar expansion joint groove
        groove_col = np.array([62.0, 60.0, 58.0], dtype=np.float32) / 255.0
        c_groove = np.clip(groove_col[None, None, :] * (0.85 + 0.30 * conc_h[:, :, None]), 0.02, 0.55)

        # Sand drift color: blend sand_fine with subtle terracotta streaks matching stock sand warmth
        rg_sm = r_sm - g_sm
        w_terra_sand = smoothstep(0.14, 0.23, rg_sm) * 0.55
        c_sand = rolled_m["sand_fine"] * (1.0 - w_terra_sand[:, :, None]) + rolled_m["sand_terracotta"] * w_terra_sand[:, :, None]
        # Match subtle stock sand drift shading (droad5/8 drifts are slightly deeper golden-tan)
        if float(w_sand.max()) > 0.1:
            s_drift_lum = float(lum_sm[w_sand > 0.5].mean()) if (w_sand > 0.5).any() else 0.78
            c_sand_lum = float((0.299 * c_sand[:, :, 0] + 0.587 * c_sand[:, :, 1] + 0.114 * c_sand[:, :, 2]).mean())
            sand_gain = np.clip(s_drift_lum / max(c_sand_lum, 0.35), 0.84, 1.04)
            c_sand = np.clip(c_sand * sand_gain, 0.02, 0.98)

        # Subtle wind-blown dust halo on concrete right next to sand drifts
        if float(w_sand.max()) > 0.05:
            dust_near = gaussian_blur_mask(w_sand, 5.0) * (1.0 - w_sand)
            dust_w = np.clip(dust_near * (0.45 + 0.55 * conc_h) * 0.38, 0.0, 0.28)
            dust_col = np.array([202.0, 174.0, 148.0], dtype=np.float32) / 255.0
            c_conc = c_conc * (1.0 - dust_w[:, :, None]) + dust_col[None, None, :] * dust_w[:, :, None]

        # Composite road layers cleanly: concrete -> stripe -> groove -> sand drifts on top
        c_base = c_conc * (1.0 - w_stripe[:, :, None]) + c_stripe * w_stripe[:, :, None]
        c_base = c_base * (1.0 - w_groove[:, :, None] * 0.92) + c_groove * (w_groove[:, :, None] * 0.92)
        out = np.clip(c_base * (1.0 - w_sand[:, :, None]) + c_sand * w_sand[:, :, None], 0.0, 1.0)

        nx = rolled_surf["desert_concrete"]["nx"] * (1.0 - w_sand) + rolled_surf["sand_fine"]["nx"] * w_sand
        ny = rolled_surf["desert_concrete"]["ny"] * (1.0 - w_sand) + rolled_surf["sand_fine"]["ny"] * w_sand
        rough = rolled_surf["desert_concrete"]["rough"] * (1.0 - w_sand) + rolled_surf["sand_fine"]["rough"] * w_sand
        ao = rolled_surf["desert_concrete"]["ao"] * (1.0 - w_sand) + rolled_surf["sand_fine"]["ao"] * w_sand

        # Carve recessed expansion joints into normal & AO so they catch crisp bevel highlights!
        if float(w_groove.max()) > 0.05:
            ggx, ggy = sobel_edge(gaussian_blur_mask(w_groove, 0.9))
            nx = nx + ggx * 1.85
            ny = ny + ggy * 1.85
            ao = np.clip(ao * (1.0 - w_groove * 0.28), 0.62, 1.0)
            rough = np.clip(rough + w_groove * 0.14, 0.28, 0.98)

        # Slightly higher roughness on oxidized painted stripe
        if float(w_stripe.max()) > 0.05:
            rough = np.clip(rough + w_stripe * 0.08, 0.28, 0.98)

        # Subtle raised sand-drift lip over flat concrete
        if float(w_sand.max()) > 0.05:
            sgx, sgy = sobel_edge(gaussian_blur_mask(w_sand, 2.0))
            nx = nx - sgx * 0.55
            ny = ny - sgy * 0.55

        info = {"family": "droad", "sand_pct": float(w_sand.mean() * 100.0), "stripe_pct": float(w_stripe.mean() * 100.0)}

    # =========================================================================
    # CASE 2: Concrete Base Pads & Sand-Drifted Pads (dyyyy1..3*) — 16 tiles
    # =========================================================================
    elif low.startswith("dyyyy"):
        s_clean = gaussian_blur_edge(s_up, 1.5)
        r_s, g_s, b_s = s_clean[:, :, 0], s_clean[:, :, 1], s_clean[:, :, 2]
        lum_s = 0.299 * r_s + 0.587 * g_s + 0.114 * b_s
        warm_s = r_s - b_s
        rg_s = r_s - g_s

        # Calibrate pad concrete to exact stock dyyyy concrete (~124/255)
        pad_target = 124.5 / 255.0
        c_mean_lum = float((0.299 * rolled_m["desert_concrete"][:, :, 0]
                            + 0.587 * rolled_m["desert_concrete"][:, :, 1]
                            + 0.114 * rolled_m["desert_concrete"][:, :, 2]).mean())
        c_conc = np.clip(rolled_m["desert_concrete"] * (pad_target / max(c_mean_lum, 0.20)), 0.02, 0.92)

        if low.startswith("dyyyy3"):
            w_sand = zeros.copy()
        else:
            # Soft wind-blown sand drift ramp: wispy translucent dust at edges thickening to opaque dunes
            sand_score = (warm_s - 0.020) * 4.2 + (lum_s - 0.52) * 0.65 + (sand_h - 0.5) * 0.24
            w_sand = smoothstep(0.0, 0.88, sand_score)
            w_sand = gaussian_blur_mask(w_sand, 1.75)

        # Preserve subtle pale-apricot vs terracotta ochre drift variation inside dyyyy1*/2* sand
        w_terra = smoothstep(0.145, 0.235, rg_s) * 0.72
        c_sand = rolled_m["sand_fine"] * (1.0 - w_terra[:, :, None]) + rolled_m["sand_terracotta"] * w_terra[:, :, None]

        # Subtle macro luminance modulation on sand drifts so thicker ochre ridges match stock
        s_broad = gaussian_blur_edge(s_up, 10.0)
        s_broad_lum = 0.299 * s_broad[:, :, 0] + 0.587 * s_broad[:, :, 1] + 0.114 * s_broad[:, :, 2]
        if (w_sand > 0.5).any():
            sand_ref = float(s_broad_lum[w_sand > 0.5].mean())
            sand_rel = np.clip(s_broad_lum / max(sand_ref, 0.45), 0.78, 1.12)
            c_sand = np.clip(c_sand * (1.0 + (sand_rel - 1.0) * 0.45)[:, :, None], 0.02, 0.99)

        # Wind-blown desert dust feathering onto concrete near sand banks
        if float(w_sand.max()) > 0.05 and float(w_sand.min()) < 0.95:
            dust_near = gaussian_blur_mask(w_sand, 5.5) * (1.0 - w_sand)
            dust_w = np.clip(dust_near * (0.45 + 0.55 * conc_h) * 0.42, 0.0, 0.30)
            dust_col = np.array([204.0, 174.0, 148.0], dtype=np.float32) / 255.0
            c_conc = c_conc * (1.0 - dust_w[:, :, None]) + dust_col[None, None, :] * dust_w[:, :, None]

        out = np.clip(c_conc * (1.0 - w_sand[:, :, None]) + c_sand * w_sand[:, :, None], 0.0, 1.0)
        nx = rolled_surf["desert_concrete"]["nx"] * (1.0 - w_sand) + rolled_surf["sand_fine"]["nx"] * w_sand
        ny = rolled_surf["desert_concrete"]["ny"] * (1.0 - w_sand) + rolled_surf["sand_fine"]["ny"] * w_sand
        rough = rolled_surf["desert_concrete"]["rough"] * (1.0 - w_sand) + rolled_surf["sand_fine"]["rough"] * w_sand
        ao = rolled_surf["desert_concrete"]["ao"] * (1.0 - w_sand) + rolled_surf["sand_fine"]["ao"] * w_sand

        if float(w_sand.max()) > 0.05 and float(w_sand.min()) < 0.95:
            sgx, sgy = sobel_edge(gaussian_blur_mask(w_sand, 2.2))
            nx = nx - sgx * 0.62
            ny = ny - sgy * 0.62

        info = {"family": "dyyyy", "sand_pct": float(w_sand.mean() * 100.0)}

    # =========================================================================
    # CASE 3: Standard 4-Corner Natural Desert Tiles (d[ABGRS]{4}[digits]) — 101 tiles
    # =========================================================================
    else:
        corners = parse_desert_corners(stem)
        if corners is None:
            raise ValueError(f"Unrecognized desert tile stem: {stem}")

        s_clean = gaussian_blur_edge(s_up, 1.8)
        r_s, g_s, b_s = s_clean[:, :, 0], s_clean[:, :, 1], s_clean[:, :, 2]
        lum_s = 0.299 * r_s + 0.587 * g_s + 0.114 * b_s
        rg_s = r_s - g_s
        gb_s = g_s - b_s

        has_a = "A" in corners
        has_b = "B" in corners
        has_g = "G" in corners
        has_s = "S" in corners
        has_r = "R" in corners

        # 1) Dark fractured bedrock (R) weight
        if set(corners) == {"R"}:
            w_rock = ones.copy()
        elif has_r:
            prior_r = corner_bilinear_mask(corners, "R", out_size)
            if has_s:
                # R meets S (and maybe sand): combine dark bedrock score with spatial corner prior
                # so S's mottled gravel stays scree while R owns the deeply fractured dark bedrock corner
                rock_score = (0.50 - lum_s) * 2.8 + (prior_r - 0.44) * 1.45 + (rock_h - 0.5) * 0.28
                w_rock = smoothstep(0.02, 0.58, rock_score) * smoothstep(0.08, 0.42, prior_r)
            else:
                # R meets pure sand (A/B/G): crisp contrast in luminance!
                rock_score = (0.62 - lum_s) * 3.1 + (prior_r - 0.45) * 0.55 + (rock_h - 0.5) * 0.30
                w_rock = smoothstep(0.06, 0.62, rock_score)
            w_rock = gaussian_blur_mask(w_rock, 1.35)
        else:
            w_rock = zeros.copy()

        w_nonrock = np.clip(1.0 - w_rock, 0.0, 1.0)

        # 2) Mottled rocky sandstone scree (S) weight inside non-rock pixels
        # Note: stock dssss* is ~58% darker brown-tan scree cobbles + ~42% pale tan sand pockets!
        if has_s:
            prior_s = corner_bilinear_mask(corners, "S", out_size)
            scree_raw = (0.69 - lum_s) * 2.9 + (scree_h - 0.5) * 0.26
            if set(corners) == {"S"}:
                w_scree_rel = smoothstep(0.04, 0.56, scree_raw)
            else:
                # Gate by S spatial prior so pure sand corners remain clean wind-rippled sand
                s_gate = smoothstep(0.06, 0.48, prior_s)
                w_scree_rel = smoothstep(0.06, 0.58, scree_raw + (prior_s - 0.45) * 0.45) * s_gate
            w_scree_rel = gaussian_blur_mask(w_scree_rel, 1.30)
            w_scree = w_nonrock * w_scree_rel
        else:
            w_scree = zeros.copy()

        w_sand_total = np.clip(w_nonrock - w_scree, 0.0, 1.0)

        # 3) Sand sub-types (A=terracotta, B=fine pale apricot, G=tan flatland) inside w_sand_total
        sand_letters = [ch for ch in ("A", "B", "G") if ch in corners]
        if len(sand_letters) == 0:
            # S-only or S+R tiles: sand pockets inside S use sand_tan
            w_a = zeros.copy()
            w_b = zeros.copy()
            w_g = w_sand_total
        elif len(sand_letters) == 1:
            only = sand_letters[0]
            w_a = w_sand_total if only == "A" else zeros.copy()
            w_b = w_sand_total if only == "B" else zeros.copy()
            w_g = w_sand_total if only == "G" else zeros.copy()
        else:
            # 2 or 3 sand types on the same tile (e.g., AB, AG, BG, ABG, ABR, ABS...)
            # Combine exact stock color-space prototypes with verified TL/TR/BR/BL bilinear corner priors
            # so mid-tile wind-blown tongues follow stock organically while tile edges stitch seamlessly!
            proto = {
                "A": (0.710, 0.239, 0.133),  # (lum, r-g, g-b)
                "B": (0.835, 0.165, 0.149),
                "G": (0.771, 0.138, 0.122),
            }
            scores = {}
            priors = {}
            for ch in sand_letters:
                p_lum, p_rg, p_gb = proto[ch]
                d2 = (
                    ((lum_s - p_lum) / 0.060) ** 2
                    + ((rg_s - p_rg) / 0.042) ** 2
                    + ((gb_s - p_gb) / 0.045) ** 2
                )
                scores[ch] = np.exp(-0.5 * d2)
                priors[ch] = corner_bilinear_mask(corners, ch, out_size)

            # Edge-stitch safety weight: near tile borders, lean slightly stronger toward corner prior
            u_lin = np.linspace(0.0, 1.0, out_size, dtype=np.float32)[None, :]
            v_lin = np.linspace(0.0, 1.0, out_size, dtype=np.float32)[:, None]
            edge_dist = np.minimum(np.minimum(u_lin, 1.0 - u_lin), np.minimum(v_lin, 1.0 - v_lin))
            border_pin = 1.0 - smoothstep(0.01, 0.09, edge_dist)

            p_sum = sum(priors.values()) + 1e-4
            s_sum = sum(scores.values()) + 1e-4
            w_sand_sub = {}
            for ch in sand_letters:
                p_norm = priors[ch] / p_sum
                c_norm = scores[ch] / s_sum
                # Center: 50% stock color shape + 50% smooth prior; outer 4% border: 82% prior for 0-seam stitch
                prior_w = 0.50 + 0.34 * border_pin
                w_raw = prior_w * p_norm + (1.0 - prior_w) * c_norm
                w_sand_sub[ch] = gaussian_blur_mask(w_raw, 2.2)

            sub_sum = sum(w_sand_sub.values()) + 1e-4
            w_a = w_sand_total * (w_sand_sub["A"] / sub_sum) if "A" in w_sand_sub else zeros.copy()
            w_b = w_sand_total * (w_sand_sub["B"] / sub_sum) if "B" in w_sand_sub else zeros.copy()
            w_g = w_sand_total * (w_sand_sub["G"] / sub_sum) if "G" in w_sand_sub else zeros.copy()

        # Subtle broad macro luminance modulation so stock dune ripples & rock crag formations stay anchored
        s_broad = gaussian_blur_edge(s_up, 14.0)
        s_broad_lum = 0.299 * s_broad[:, :, 0] + 0.587 * s_broad[:, :, 1] + 0.114 * s_broad[:, :, 2]

        sand_ref = float(s_broad_lum[w_sand_total > 0.5].mean()) if (w_sand_total > 0.5).any() else 0.78
        rock_ref = float(s_broad_lum[w_rock > 0.5].mean()) if (w_rock > 0.5).any() else 0.37
        scree_ref = float(s_broad_lum[w_scree > 0.5].mean()) if (w_scree > 0.5).any() else 0.55

        sand_rel = np.clip(s_broad_lum / max(sand_ref, 0.45), 0.88, 1.10)
        rock_rel = np.clip(s_broad_lum / max(rock_ref, 0.18), 0.76, 1.24)
        scree_rel = np.clip(s_broad_lum / max(scree_ref, 0.28), 0.84, 1.16)

        c_a = rolled_m["sand_terracotta"] * (1.0 + (sand_rel - 1.0) * 0.22)[:, :, None]
        c_b = rolled_m["sand_fine"] * (1.0 + (sand_rel - 1.0) * 0.20)[:, :, None]
        c_g = rolled_m["sand_tan"] * (1.0 + (sand_rel - 1.0) * 0.22)[:, :, None]
        c_scree = rolled_m["desert_scree"] * (1.0 + (scree_rel - 1.0) * 0.24)[:, :, None]
        c_rock = rolled_m["desert_rock"] * (1.0 + (rock_rel - 1.0) * 0.28)[:, :, None]

        # Natural wind-blown tan desert sand dusting on exposed bedrock right where it meets sand/scree
        if float(w_rock.min()) < 0.95 and float(w_rock.max()) > 0.05:
            sand_near = gaussian_blur_mask(w_nonrock, 4.5)
            dust = np.clip(sand_near * (0.42 + 0.58 * rock_h) * 0.44, 0.0, 0.34)
            dust_col = np.array([218.0, 182.0, 150.0], dtype=np.float32) / 255.0
            c_rock = c_rock * (1.0 - dust[:, :, None]) + dust_col[None, None, :] * dust[:, :, None]

        out = np.clip(
            w_a[:, :, None] * c_a
            + w_b[:, :, None] * c_b
            + w_g[:, :, None] * c_g
            + w_scree[:, :, None] * c_scree
            + w_rock[:, :, None] * c_rock,
            0.0,
            1.0,
        )

        weights = {
            "sand_terracotta": w_a,
            "sand_fine": w_b,
            "sand_tan": w_g,
            "desert_scree": w_scree,
            "desert_rock": w_rock,
            "desert_concrete": zeros,
        }
        nx = sum(weights[k] * rolled_surf[k]["nx"] for k in ALL_KEYS)
        ny = sum(weights[k] * rolled_surf[k]["ny"] for k in ALL_KEYS)
        rough = sum(weights[k] * rolled_surf[k]["rough"] for k in ALL_KEYS)
        ao = sum(weights[k] * rolled_surf[k]["ao"] for k in ALL_KEYS)

        # Crisp bedrock outcrop step normal + contact AO where jagged mesa rock emerges from sand!
        if float(w_rock.min()) < 0.95 and float(w_rock.max()) > 0.05:
            egx, egy = sobel_edge(gaussian_blur_mask(w_rock, 1.8))
            nx = nx - egx * 0.72
            ny = ny - egy * 0.72
            edge_mag = np.sqrt(egx * egx + egy * egy)
            ao = np.clip(ao * (1.0 - np.clip(edge_mag * 0.60, 0.0, 0.16)), 0.64, 1.0)

        info = {
            "family": corners,
            "rock_pct": float(w_rock.mean() * 100.0),
            "scree_pct": float(w_scree.mean() * 100.0),
            "sand_pct": float(w_sand_total.mean() * 100.0),
        }

    albedo_im = Image.fromarray((out * 255.0 + 0.5).astype(np.uint8), mode="RGB")

    n_len = np.sqrt(nx * nx + ny * ny + 1.0)
    nx = np.clip(nx / n_len, -0.98, 0.98)
    ny = np.clip(ny / n_len, -0.98, 0.98)

    nrm_rgba = np.stack([
        np.clip(0.5 + 0.5 * nx, 0.0, 1.0),
        np.clip(0.5 + 0.5 * ny, 0.0, 1.0),
        np.clip(rough, 0.25, 0.98),
        np.clip(ao, 0.60, 1.0),
    ], axis=2)
    nrm_im = Image.fromarray((nrm_rgba * 255.0 + 0.5).astype(np.uint8), mode="RGBA")

    return albedo_im, nrm_im, info


def load_desert_dml_stems(terrain_zip_path: str) -> list[str]:
    with zipfile.ZipFile(terrain_zip_path, "r") as zf:
        raw = zf.read("desert.dml")
    m0 = re.search(rb'([A-Za-z0-9_\-\.]+\.bmp)\x00', raw, re.IGNORECASE)
    if not m0:
        raise RuntimeError("No .bmp entries found in desert.dml")
    first_off = m0.start()
    seen = set()
    stems = []
    for off in range(first_off, len(raw) - 36, 64):
        name = raw[off:off + 32].split(b'\x00')[0].decode("ascii", errors="replace")
        if not name.lower().endswith(".bmp"):
            continue
        stem = os.path.splitext(name)[0].lower()
        if stem and stem not in seen:
            seen.add(stem)
            stems.append(stem)
    return sorted(stems)


def main():
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    master_dir = os.path.join(repo_root, "assets", "desert_masters")
    out_dir = r"C:\realstocktribe\plugins\TangerineTrees\textures"
    scratch_dir = r"C:\Users\c\.gemini\antigravity\brain\e3fea66e-5ae4-4ffe-b547-adde3e6bb9e6\scratch"
    os.makedirs(out_dir, exist_ok=True)
    os.makedirs(scratch_dir, exist_ok=True)

    desert_ter_zip = r"C:\realstocktribe\base\desertTerrain.zip"
    desert_dml_zip = r"C:\realstocktribe\base\desertDML.zip"

    master_files = {
        "sand_fine":       os.path.join(master_dir, "sand_fine.jpg"),
        "sand_tan":        os.path.join(master_dir, "sand_tan.jpg"),
        "sand_terracotta": os.path.join(master_dir, "sand_terracotta.jpg"),
        "desert_scree":    os.path.join(master_dir, "desert_scree.jpg"),
        "desert_rock":     os.path.join(master_dir, "desert_rock.jpg"),
        "desert_concrete": os.path.join(master_dir, "desert_concrete.jpg"),
    }

    print("Loading & seamless-tiling 6 Desert PBR masters...")
    masters_raw = {}
    for k, path in master_files.items():
        arr = np.asarray(Image.open(path).convert("RGB"), dtype=np.float32) / 255.0
        masters_raw[k] = make_seamless_master(arr, target_size=512, blend_frac=0.14)

    # Stock-anchored Desert color calibration targets (exact desert.dml base tile means)
    targets = {
        "sand_fine":       (np.array([244.0, 203.0, 166.0], dtype=np.float32) / 255.0, 1.20),  # dbbbb* (247,205,167)
        "sand_tan":        (np.array([225.0, 190.0, 159.0], dtype=np.float32) / 255.0, 1.22),  # dgggg* (225,190,159)
        "sand_terracotta": (np.array([228.0, 167.0, 133.0], dtype=np.float32) / 255.0, 1.18),  # daaaa* (228,167,133)
        "desert_scree":    (np.array([150.0, 123.0, 101.0], dtype=np.float32) / 255.0, 1.15),  # dssss* rocky cobbles
        "desert_rock":     (np.array([110.0,  91.0,  75.0], dtype=np.float32) / 255.0, 1.06),  # drrrr* (109,90,74)
        "desert_concrete": (np.array([140.0, 139.0, 139.0], dtype=np.float32) / 255.0, 1.06),  # droad*/dyyyy*
    }
    masters_cal = {}
    surf_maps = {}
    for k in ALL_KEYS:
        tgt_rgb, std_s = targets[k]
        masters_cal[k] = color_calibrate_master(masters_raw[k], tgt_rgb, target_std_scale=std_s)
        surf_maps[k] = build_master_surface_maps(masters_cal[k], k)
        m = masters_cal[k].mean(axis=(0, 1)) * 255.0
        print(f"  {k:16s} calibrated mean=({m[0]:5.1f},{m[1]:5.1f},{m[2]:5.1f})")

    stems = load_desert_dml_stems(desert_ter_zip)
    print(f"\nSynthesizing ALL {len(stems)} unique desert.dml tiles (512x512 albedo + _nrm.png)...")

    # Representative tiles for visual comparison sheet
    compare_stems = [
        # All 5 base terrain types
        "dbbbb", "dgggg", "daaaa", "dssss", "drrrr", "drrrr2",
        # Sand-to-sand transitions
        "dabbb", "daggg", "dbbgg", "dbagg",
        # Sand-to-scree & sand-to-rock transitions
        "dasss", "dbsss", "dgsss", "darrr", "dbbrr", "dggrr", "draaa", "dbarr",
        # Scree-to-rock & 3-way transitions
        "drsss", "dsrrr", "darss", "dgrss",
        # Concrete base pads & sand-drifted pads
        "dyyyy3", "dyyyy1", "dyyyy1b", "dyyyy1f", "dyyyy2", "dyyyy2b",
        # Concrete roads (clean, diagonal, corner, sand-drifted, plain tarmac)
        "droad1", "droad2", "droad4", "droad5", "droad5b", "droad6b", "droad7c", "droad8b", "droad9",
    ]
    compare_cache = {}
    stitch_stems = [
        "dbbbb", "dbbaa", "daaaa",
        "dgggg", "dggrr", "drrrr",
        "dssss", "dssrr", "drrrr1",
        "droad1", "droad8b", "droad9",
    ]
    stitch_cache = {}

    with zipfile.ZipFile(desert_dml_zip, "r") as zf:
        png_map = {
            os.path.splitext(os.path.basename(n))[0].lower(): n
            for n in zf.namelist()
            if n.lower().endswith(".png")
        }
        missing = [s for s in stems if s not in png_map]
        if missing:
            raise RuntimeError(f"Missing PNGs in desertDML.zip: {missing}")

        for idx, stem in enumerate(stems, 1):
            stock_im = Image.open(io.BytesIO(zf.read(png_map[stem]))).convert("RGB")
            albedo_im, nrm_im, info = synthesize_tile(stock_im, stem, masters_cal, surf_maps, out_size=512)
            albedo_im.save(os.path.join(out_dir, f"{stem}.png"), optimize=False)
            nrm_im.save(os.path.join(out_dir, f"{stem}_nrm.png"), optimize=False)

            if stem in compare_stems:
                compare_cache[stem] = (stock_im, albedo_im, nrm_im)
            if stem in stitch_stems:
                stitch_cache[stem] = albedo_im
            if idx % 25 == 0 or idx == len(stems):
                print(f"  [{idx:3d}/{len(stems)}] {stem:12s} {info}")

    # Build side-by-side comparison sheet (Stock | Remaster Albedo | Normal Preview)
    cols = 4
    cell = 152
    gap = 4
    pad = 10
    pair_w = cell * 2 + gap
    rows = (len(compare_stems) + cols - 1) // cols
    sheet = Image.new("RGB", (cols * (pair_w + pad) + pad, rows * (cell + 22 + pad) + pad), (22, 22, 26))
    draw = ImageDraw.Draw(sheet)
    for idx, stem in enumerate(compare_stems):
        if stem not in compare_cache:
            continue
        r, c = divmod(idx, cols)
        x = pad + c * (pair_w + pad)
        y = pad + r * (cell + 22 + pad)
        st, alb, _ = compare_cache[stem]
        sheet.paste(st.resize((cell, cell), Image.Resampling.NEAREST), (x, y))
        sheet.paste(alb.resize((cell, cell), Image.Resampling.LANCZOS), (x + cell + gap, y))
        draw.text((x + 2, y + cell + 3), f"{stem} (stock | remaster)", fill=(235, 235, 235))
    cmp_path = os.path.join(scratch_dir, "desert_compare.png")
    sheet.save(cmp_path)
    print(f"\nSaved comparison sheet: {cmp_path}")

    # Build 4x3 multi-tile stitch verification sheet (220px each, zero gap between properly oriented full-edge joins!)
    # Note: dbbaa/dggrr/dssrr have top=XX, bottom=YY, so rotating 90 deg CCW puts XX on left edge and YY on right edge!
    chains = [
        ("B | B->A (rot90) | A", [("dbbbb", 0), ("dbbaa", 90), ("daaaa", 0)]),
        ("G | G->R (rot90) | R", [("dgggg", 0), ("dggrr", 90), ("drrrr", 0)]),
        ("S | S->R (rot90) | R", [("dssss", 0), ("dssrr", 90), ("drrrr1", 0)]),
        ("road1 | road8b | road9", [("droad1", 0), ("droad8b", 0), ("droad9", 0)]),
    ]
    tile_sz = 220
    st_sheet = Image.new("RGB", (tile_sz * 3 + 24, len(chains) * (tile_sz + 28) + 16), (22, 22, 26))
    st_draw = ImageDraw.Draw(st_sheet)
    for r, (label, chain) in enumerate(chains):
        y = 12 + r * (tile_sz + 28)
        st_draw.text((12, y), label, fill=(235, 235, 235))
        for c, (s, deg) in enumerate(chain):
            im_t = stitch_cache[s].rotate(deg) if deg else stitch_cache[s]
            st_sheet.paste(im_t.resize((tile_sz, tile_sz), Image.Resampling.LANCZOS), (12 + c * tile_sz, y + 18))
    st_path = os.path.join(scratch_dir, "desert_stitch.png")
    st_sheet.save(st_path)
    print(f"Saved stitch sheet: {st_path}")
    print(f"Done! Wrote {len(stems) * 2} Desert PNGs to {out_dir}")


if __name__ == "__main__":
    main()
