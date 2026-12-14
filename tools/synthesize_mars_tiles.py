"""
Synthesize stock-anchored 512x512 remastered Mars (mars.dml) terrain tiles — ALL 135 unique
tiles used across Rollercoaster, StrungOut, TheRedSands, CrissCross, Siege, BloodyVengeance,
and 7_Retrieval — PLUS matched 512x512 Normal/Roughness/Micro-AO maps (<stem>_nrm.png).

Balanced Direct-Albedo Remaster Design (per Terrain-remaster-plan.md):
1. All physical surface regions render directly from crisp high-res seamless PBR albedo
   masters (ZERO 1998 blurry stock paint smears underneath).
2. Preserves exact physical material boundaries and iconic Tribes Mars landmarks:
   - S: Smooth dusty pale golden-tan Martian regolith silt (Sand, fType=10)
   - D: Dusty ochre-rust wind-swept Martian regolith (Sand, fType=10)
   - G: Rich burnt-sienna iron-oxide Martian red sand (Sand, fType=10)
   - L: Sun-baked cracked burnt-ochre Martian clay hardpan with pale dusty fracture ridges (PackedEarth, fType=14)
   - C: Mottled dark iron-brown basalt scree & burnt-sienna dust pockets (PackedEarth, fType=14)
   - R: Dark weathered umber-mahogany stratified Martian canyon bedrock (Stone, fType=12)
3. Reads stock 128x128 tiles directly from C:\\realstocktribe\\base\\marsDML.zip + marsTerrain.zip
   and archived seamless PBR masters from assets\\ (100% self-contained & reproducible).
"""

import hashlib
import io
import os
import re
import zipfile
import numpy as np
from PIL import Image, ImageDraw, ImageFilter


ALL_KEYS = (
    "mars_silt",
    "mars_regolith",
    "mars_red_sand",
    "mars_cracked_clay",
    "mars_basalt_scree",
    "mars_bedrock",
)

LETTER_TO_KEY = {
    "S": "mars_silt",
    "D": "mars_regolith",
    "G": "mars_red_sand",
    "L": "mars_cracked_clay",
    "C": "mars_basalt_scree",
    "R": "mars_bedrock",
}

# Exact stock base-tile feature prototypes: (lum, r-g, g-b, local_std)
PROTO = {
    "S": (0.541, 0.161, 0.161, 0.024),
    "D": (0.495, 0.184, 0.165, 0.041),
    "G": (0.467, 0.245, 0.191, 0.047),
    "L": (0.480, 0.232, 0.188, 0.068),
    "C": (0.361, 0.177, 0.157, 0.067),
    "R": (0.344, 0.148, 0.146, 0.040),
}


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
    if arr.ndim == 2:
        padded = np.pad(arr, ((pad, pad), (pad, pad)), mode="edge")
        im = Image.fromarray(np.clip(padded * 255.0, 0, 255).astype(np.uint8), mode="L")
        blurred = np.asarray(im.filter(ImageFilter.GaussianBlur(radius=radius)), dtype=np.float32) / 255.0
        return blurred[pad:-pad, pad:-pad]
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
        "mars_silt":         (0.42, 0.58, 2.0, 0.76, 0.07, 0.11),
        "mars_regolith":     (0.56, 0.44, 2.7, 0.78, 0.08, 0.15),
        "mars_red_sand":     (0.50, 0.50, 2.9, 0.76, 0.08, 0.15),
        "mars_cracked_clay": (0.64, 0.36, 4.2, 0.82, 0.10, 0.25),
        "mars_basalt_scree": (0.58, 0.42, 4.4, 0.82, 0.10, 0.24),
        "mars_bedrock":      (0.52, 0.48, 4.8, 0.79, 0.12, 0.27),
    }
    fw, mw, gain, r_base, r_var, ao_str = profiles[mat_key]
    gx = (gx_f * fw + gx_m * mw) * gain
    gy = (gy_f * fw + gy_m * mw) * gain

    inv_len = 1.0 / np.sqrt(gx * gx + gy * gy + 1.0)
    nx = -gx * inv_len
    ny = -gy * inv_len

    rough = np.clip(r_base - (h_01 - 0.5) * r_var * 2.0, 0.30, 0.98)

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


def parse_mars_corners(stem: str) -> str:
    m = re.match(r'^x([cdglrs]{4})\d*$', stem.lower())
    if not m:
        raise ValueError(f"Unrecognized Mars tile stem: {stem}")
    return m.group(1).upper()


def corner_bilinear_mask(corners: str, letter_set: str, size: int) -> np.ndarray:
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
        # Keep stratified mars_bedrock in consistent bedding orientation (shift only, no 90-deg cut!)
        rk = 0 if k == "mars_bedrock" else rot_k
        r = np.roll(np.roll(masters_cal[k], sy, axis=0), sx, axis=1)
        if rk:
            r = np.rot90(r, rk)
        rolled_m[k] = r
        rx = np.roll(np.roll(surf_maps[k]["nx"], sy, axis=0), sx, axis=1)
        ry = np.roll(np.roll(surf_maps[k]["ny"], sy, axis=0), sx, axis=1)
        for _ in range(rk):
            rx = np.rot90(rx, 1)
            ry = np.rot90(ry, 1)
            rx, ry = ry, -rx
        r_rough = np.roll(np.roll(surf_maps[k]["rough"], sy, axis=0), sx, axis=1)
        r_ao = np.roll(np.roll(surf_maps[k]["ao"], sy, axis=0), sx, axis=1)
        if rk:
            r_rough = np.rot90(r_rough, rk)
            r_ao = np.rot90(r_ao, rk)
        rolled_surf[k] = {
            "nx": rx,
            "ny": ry,
            "rough": r_rough,
            "ao": r_ao,
        }

    rock_h = norm_height(rolled_m["mars_bedrock"])
    scree_h = norm_height(rolled_m["mars_basalt_scree"])
    clay_h = norm_height(rolled_m["mars_cracked_clay"])

    corners = parse_mars_corners(stem)
    unique_letters = sorted(set(corners))
    zeros = np.zeros((out_size, out_size), dtype=np.float32)
    ones = np.ones((out_size, out_size), dtype=np.float32)

    s_clean = gaussian_blur_edge(s_up, 2.2)
    r_s, g_s, b_s = s_clean[:, :, 0], s_clean[:, :, 1], s_clean[:, :, 2]
    lum_s = 0.299 * r_s + 0.587 * g_s + 0.114 * b_s
    rg_s = r_s - g_s
    gb_s = g_s - b_s

    # Local texture contrast (helps distinguish cracked clay L & mottled scree C from smoother S/D/G/R)
    lum_hi = 0.299 * s_up[:, :, 0] + 0.587 * s_up[:, :, 1] + 0.114 * s_up[:, :, 2]
    lum_loc_mean = gaussian_blur_edge(lum_hi, 7.0)
    lum_loc_var = gaussian_blur_edge(np.clip((lum_hi - lum_loc_mean) ** 2 * 16.0, 0.0, 1.0), 7.0)
    loc_std = np.sqrt(np.maximum(lum_loc_var, 0.0)) * 0.25

    # Compute per-letter spatial weights
    w_by_letter = {ch: zeros.copy() for ch in "CDGLRS"}
    if len(unique_letters) == 1:
        w_by_letter[unique_letters[0]] = ones.copy()
    else:
        # Organic high-res breakup field for crisp rocky/clay borders
        breakup = (rock_h * 0.45 + scree_h * 0.35 + clay_h * 0.20 - 0.5)

        # Edge-stitch safety weight so tile edges follow exact corner layout seamlessly
        u_lin = np.linspace(0.0, 1.0, out_size, dtype=np.float32)[None, :]
        v_lin = np.linspace(0.0, 1.0, out_size, dtype=np.float32)[:, None]
        edge_dist = np.minimum(np.minimum(u_lin, 1.0 - u_lin), np.minimum(v_lin, 1.0 - v_lin))
        border_pin = 1.0 - smoothstep(0.01, 0.08, edge_dist)

        # Compute Gaussian feature likelihoods + verified corner bilinear priors
        scores = {}
        priors = {}
        for ch in unique_letters:
            p_lum, p_rg, p_gb, p_std = PROTO[ch]
            d2 = (
                ((lum_s - p_lum) / 0.052) ** 2
                + ((rg_s - p_rg) / 0.036) ** 2
                + ((gb_s - p_gb) / 0.036) ** 2
                + ((loc_std - p_std) / 0.028) ** 2
            )
            scores[ch] = np.exp(-0.5 * d2)
            priors[ch] = corner_bilinear_mask(corners, ch, out_size)

        p_sum = sum(priors.values()) + 1e-4
        s_sum = sum(scores.values()) + 1e-4

        # Combine interior stock color/contrast shape with smooth corner prior + micro-height breakup
        raw_w = {}
        for ch in unique_letters:
            p_norm = priors[ch] / p_sum
            c_norm = scores[ch] / s_sum
            # Strong rock/sand transitions look crisper with slightly more stock-driven interior shape
            is_dark = ch in ("R", "C")
            prior_base = 0.42 if is_dark else 0.48
            prior_w = prior_base + (0.86 - prior_base) * border_pin
            comb = prior_w * p_norm + (1.0 - prior_w) * c_norm
            # Add gentle master-height edge modulation only inside transition bands (0.1..0.9)
            band = 4.0 * comb * (1.0 - comb)
            mod = comb + breakup * 0.16 * band * (1.0 - border_pin * 0.75)
            raw_w[ch] = gaussian_blur_mask(np.clip(mod, 0.0, 1.0), 1.85)

        # Sharpen slightly where dark bedrock/scree (R/C) meets pale sand/silt (S/D/G/L)
        w_sum = sum(raw_w.values()) + 1e-4
        for ch in unique_letters:
            w_by_letter[ch] = raw_w[ch] / w_sum

    # Subtle broad macro luminance modulation so stock Martian dune/canyon shading stays anchored
    s_broad = gaussian_blur_edge(s_up, 14.0)
    s_broad_lum = 0.299 * s_broad[:, :, 0] + 0.587 * s_broad[:, :, 1] + 0.114 * s_broad[:, :, 2]

    def mod_mat(key: str, w_mask: np.ndarray, gain: float, default_ref: float) -> np.ndarray:
        ref = float(s_broad_lum[w_mask > 0.45].mean()) if (w_mask > 0.45).any() else default_ref
        rel = np.clip(s_broad_lum / max(ref, 0.18), 0.80, 1.20)
        return np.clip(rolled_m[key] * (1.0 + (rel - 1.0) * gain)[:, :, None], 0.01, 0.99)

    c_s = mod_mat("mars_silt", w_by_letter["S"], 0.18, 0.54)
    c_g = mod_mat("mars_red_sand", w_by_letter["G"], 0.24, 0.47)
    c_r = mod_mat("mars_bedrock", w_by_letter["R"], 0.28, 0.34)

    # D (wind-swept Martian regolith): preserve stock mottled pale-silt & burnt-sienna sand patches!
    w_d = w_by_letter["D"]
    if float(w_d.max()) > 0.01:
        d_base = mod_mat("mars_regolith", w_d, 0.24, 0.50)
        d_red_score = (rg_s - 0.182) * 14.0 + (0.50 - lum_s) * 4.5 + (scree_h - 0.5) * 0.35
        w_d_red = gaussian_blur_mask(smoothstep(-0.15, 0.70, d_red_score), 1.4)
        c_d_silt = np.clip(d_base * np.array([1.03, 1.06, 1.10], dtype=np.float32)[None, None, :], 0.01, 0.99)
        c_d = c_d_silt * (1.0 - w_d_red[:, :, None] * 0.62) + c_g * (w_d_red[:, :, None] * 0.62)
    else:
        c_d = rolled_m["mars_regolith"]

    # C (basalt scree): preserve stock mottled dark basalt scree vs warm burnt-sienna dust pockets!
    w_c = w_by_letter["C"]
    if float(w_c.max()) > 0.01:
        c_dust_score = (lum_s - 0.355) * 6.2 + (rg_s - 0.172) * 4.5 + (scree_h - 0.5) * 0.32
        w_c_dust = smoothstep(0.0, 0.62, c_dust_score)
        w_c_dust = gaussian_blur_mask(w_c_dust, 1.25)
        c_scree_rock = mod_mat("mars_basalt_scree", w_c, 0.26, 0.34) * 0.92
        c_c = c_scree_rock * (1.0 - w_c_dust[:, :, None] * 0.74) + c_g * (w_c_dust[:, :, None] * 0.74)
    else:
        c_c = rolled_m["mars_basalt_scree"]

    # L (cracked Martian clay hardpan): crisp polygonal hardpan + subtle stock pale-dusty fracture veins!
    w_l = w_by_letter["L"]
    vein_mask = zeros.copy()
    if float(w_l.max()) > 0.01:
        c_l_base = mod_mat("mars_cracked_clay", w_l, 0.22, 0.48)
        # Extract stock's signature pale-tan wind-dusted fracture ridges on xllll*
        vein_delta = lum_hi - lum_loc_mean
        vein_raw = smoothstep(0.042, 0.125, vein_delta) * smoothstep(0.48, 0.60, lum_hi)
        vein_mask = gaussian_blur_mask(vein_raw, 0.70) * w_l
        dust_vein_col = np.array([210.0, 152.0, 98.0], dtype=np.float32) / 255.0
        vein_grain = np.clip(0.88 + 0.24 * clay_h, 0.80, 1.12)[:, :, None]
        c_l = c_l_base * (1.0 - vein_mask[:, :, None] * 0.65) + (dust_vein_col[None, None, :] * vein_grain) * (vein_mask[:, :, None] * 0.65)
    else:
        c_l = rolled_m["mars_cracked_clay"]

    # Natural wind-blown Martian ochre dust rim where dark bedrock (R) meets lighter sand/silt
    w_dark = np.clip(w_by_letter["R"] + w_by_letter["C"] * 0.6, 0.0, 1.0)
    w_light = np.clip(1.0 - w_dark, 0.0, 1.0)
    if float(w_by_letter["R"].min()) < 0.95 and float(w_by_letter["R"].max()) > 0.05:
        light_near = gaussian_blur_mask(w_light, 4.5)
        dust = np.clip(light_near * (0.40 + 0.60 * rock_h) * 0.36, 0.0, 0.28)
        dust_col = np.array([168.0, 118.0, 74.0], dtype=np.float32) / 255.0
        c_r = c_r * (1.0 - dust[:, :, None]) + dust_col[None, None, :] * dust[:, :, None]

    out = np.clip(
        w_by_letter["S"][:, :, None] * c_s
        + w_by_letter["D"][:, :, None] * c_d
        + w_by_letter["G"][:, :, None] * c_g
        + w_by_letter["L"][:, :, None] * c_l
        + w_by_letter["C"][:, :, None] * c_c
        + w_by_letter["R"][:, :, None] * c_r,
        0.0,
        1.0,
    )
    albedo_im = Image.fromarray((out * 255.0 + 0.5).astype(np.uint8), mode="RGB")

    # Blend matched tangent normals, roughness, and micro-AO
    nx = sum(w_by_letter[ch] * rolled_surf[LETTER_TO_KEY[ch]]["nx"] for ch in "CDGLRS")
    ny = sum(w_by_letter[ch] * rolled_surf[LETTER_TO_KEY[ch]]["ny"] for ch in "CDGLRS")
    rough = sum(w_by_letter[ch] * rolled_surf[LETTER_TO_KEY[ch]]["rough"] for ch in "CDGLRS")
    ao = sum(w_by_letter[ch] * rolled_surf[LETTER_TO_KEY[ch]]["ao"] for ch in "CDGLRS")

    # Subtle raised mineral ridge normal along stock xllll* pale fracture veins
    if float(vein_mask.max()) > 0.05:
        vgx, vgy = sobel_edge(gaussian_blur_mask(vein_mask, 1.0))
        nx = nx - vgx * 0.85
        ny = ny - vgy * 0.85

    # Crisp rock outcrop bevel & contact AO where dark Martian bedrock meets sand
    if float(w_dark.min()) < 0.95 and float(w_dark.max()) > 0.05:
        egx, egy = sobel_edge(gaussian_blur_mask(w_dark, 2.0))
        nx = nx - egx * 0.65
        ny = ny - egy * 0.65
        edge_mag = np.sqrt(egx * egx + egy * egy)
        ao = np.clip(ao * (1.0 - np.clip(edge_mag * 0.55, 0.0, 0.15)), 0.64, 1.0)

    n_len = np.sqrt(nx * nx + ny * ny + 1.0)
    nx = np.clip(nx / n_len, -0.98, 0.98)
    ny = np.clip(ny / n_len, -0.98, 0.98)

    nrm_rgba = np.stack([
        np.clip(0.5 + 0.5 * nx, 0.0, 1.0),
        np.clip(0.5 + 0.5 * ny, 0.0, 1.0),
        np.clip(rough, 0.28, 0.98),
        np.clip(ao, 0.62, 1.0),
    ], axis=2)
    nrm_im = Image.fromarray((nrm_rgba * 255.0 + 0.5).astype(np.uint8), mode="RGBA")

    info = {ch: round(float(w_by_letter[ch].mean() * 100.0), 1) for ch in unique_letters}
    return albedo_im, nrm_im, info


def load_mars_dml_stems(terrain_zip_path: str) -> list[str]:
    with zipfile.ZipFile(terrain_zip_path, "r") as zf:
        raw = zf.read("mars.dml")
    m0 = re.search(rb'([A-Za-z0-9_\-\.]+\.bmp)\x00', raw, re.IGNORECASE)
    if not m0:
        raise RuntimeError("No .bmp entries found in mars.dml")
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
    assets_dir = os.path.join(repo_root, "assets")
    out_dir = r"C:\realstocktribe\plugins\TangerineTrees\textures"
    scratch_dir = r"C:\Users\c\.gemini\antigravity\brain\e3fea66e-5ae4-4ffe-b547-adde3e6bb9e6\scratch"
    os.makedirs(out_dir, exist_ok=True)
    os.makedirs(scratch_dir, exist_ok=True)

    mars_ter_zip = r"C:\realstocktribe\base\marsTerrain.zip"
    mars_dml_zip = r"C:\realstocktribe\base\marsDML.zip"

    master_files = {
        "mars_silt":         os.path.join(assets_dir, "desert_masters", "sand_fine.jpg"),
        "mars_regolith":     os.path.join(assets_dir, "desert_masters", "sand_tan.jpg"),
        "mars_red_sand":     os.path.join(assets_dir, "desert_masters", "sand_terracotta.jpg"),
        "mars_cracked_clay": os.path.join(assets_dir, "lush_masters",   "hardpan.jpg"),
        "mars_basalt_scree": os.path.join(assets_dir, "desert_masters", "desert_scree.jpg"),
        "mars_bedrock":      os.path.join(assets_dir, "mars_masters",   "mars_bedrock.jpg"),
    }

    print("Loading & seamless-tiling 6 Mars PBR masters...")
    masters_raw = {}
    for k, path in master_files.items():
        arr = np.asarray(Image.open(path).convert("RGB"), dtype=np.float32) / 255.0
        masters_raw[k] = make_seamless_master(arr, target_size=512, blend_frac=0.14)

    # Exact stock mars.dml color calibration targets
    targets = {
        "mars_silt":         (np.array([170.0, 129.0,  88.0], dtype=np.float32) / 255.0, 1.00),  # xssss* (170,129,88)
        "mars_regolith":     (np.array([163.0, 115.0,  73.0], dtype=np.float32) / 255.0, 1.15),  # xdddd* (163,115,73)
        "mars_red_sand":     (np.array([167.0, 105.0,  57.0], dtype=np.float32) / 255.0, 1.18),  # xgggg* (167,105,57)
        "mars_cracked_clay": (np.array([164.0, 104.0,  57.0], dtype=np.float32) / 255.0, 0.96),  # xllll* (168,108,60 w/ veins)
        "mars_basalt_scree": (np.array([124.0,  81.0,  43.0], dtype=np.float32) / 255.0, 1.16),  # xcccc* dark basalt cobbles
        "mars_bedrock":      (np.array([118.0,  80.0,  43.0], dtype=np.float32) / 255.0, 0.90),  # xrrrr* (118,80,43)
    }
    masters_cal = {}
    surf_maps = {}
    for k in ALL_KEYS:
        tgt_rgb, std_s = targets[k]
        masters_cal[k] = color_calibrate_master(masters_raw[k], tgt_rgb, target_std_scale=std_s)
        surf_maps[k] = build_master_surface_maps(masters_cal[k], k)
        m = masters_cal[k].mean(axis=(0, 1)) * 255.0
        print(f"  {k:18s} calibrated mean=({m[0]:5.1f},{m[1]:5.1f},{m[2]:5.1f})")

    stems = load_mars_dml_stems(mars_ter_zip)
    print(f"\nSynthesizing ALL {len(stems)} unique mars.dml tiles (512x512 albedo + _nrm.png)...")

    compare_stems = [
        # All 6 base tiles
        "xssss", "xdddd", "xgggg", "xllll", "xcccc", "xrrrr",
        "xllll2", "xcccc2",
        # Key 2-way transitions
        "xccss", "xccdd", "xccgg", "xccll", "xccrr",
        "xddss", "xddgg", "xddll", "xddrr",
        "xggss", "xggll", "xggrr",
        "xllss", "xllrr", "xrrss",
        # Key 3-way transitions
        "xcdgg", "xcgss", "xclrr", "xdgrr", "xglss", "xrsdd", "xrsll", "xcsll", "xdlrr",
    ]
    compare_cache = {}
    stitch_stems = [
        "xssss", "xddss", "xdddd",
        "xgggg", "xggll", "xllll",
        "xssss", "xccss", "xcccc",
        "xdddd", "xddrr", "xrrrr",
    ]
    stitch_cache = {}

    with zipfile.ZipFile(mars_dml_zip, "r") as zf:
        png_map = {
            os.path.splitext(os.path.basename(n))[0].lower(): n
            for n in zf.namelist()
            if n.lower().endswith(".png")
        }
        missing = [s for s in stems if s not in png_map]
        if missing:
            raise RuntimeError(f"Missing PNGs in marsDML.zip: {missing}")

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
                print(f"  [{idx:3d}/{len(stems)}] {stem:10s} {info}")

    # Side-by-side comparison sheet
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
    cmp_path = os.path.join(scratch_dir, "mars_compare.png")
    sheet.save(cmp_path)
    print(f"\nSaved comparison sheet: {cmp_path}")

    # Full-edge multi-tile stitch verification sheet
    # Note: xXXYY has top=XX, bottom=YY -> rot90 CCW puts XX on left edge and YY on right edge!
    chains = [
        ("D | D->S (rot90) | S", [("xdddd", 0), ("xddss", 90), ("xssss", 0)]),
        ("G | G->L (rot90) | L", [("xgggg", 0), ("xggll", 90), ("xllll", 0)]),
        ("C | C->S (rot90) | S", [("xcccc", 0), ("xccss", 90), ("xssss", 0)]),
        ("D | D->R (rot90) | R", [("xdddd", 0), ("xddrr", 90), ("xrrrr", 0)]),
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
    st_path = os.path.join(scratch_dir, "mars_stitch.png")
    st_sheet.save(st_path)
    print(f"Saved stitch sheet: {st_path}")
    print(f"Done! Wrote {len(stems) * 2} Mars PNGs to {out_dir}")


if __name__ == "__main__":
    main()
