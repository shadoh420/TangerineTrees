"""
Synthesize stock-anchored 512x512 remastered Lush (lush.dml) terrain tiles — ALL 146 unique
tiles used across DangerousCrossing, Raindance, Broadside, Blastside, Scarabrae, HammerDown,
Peekaboo, TripleThreat, and classic Lush maps — PLUS matched 512x512 Normal/Roughness/Micro-AO
maps (<stem>_nrm.png) and 4 seamless world-space micro-detail textures.

Balanced Direct-Albedo Remaster Design (per Terrain-remaster-plan.md):
1. All physical surface regions render directly from crisp generated high-res seamless
   albedo masters (ZERO 1998 blurry stock paint smears underneath).
2. Preserves exact physical material boundaries and painted landmarks:
   - C: Lush meadow grass + worn meadow loam patches (~22-26%)
   - N: Patchy meadow-grass / dry sand transition
   - F: Bright dry pebbled buff sand
   - R: Damp dark olive-brown silt/mud earth
   - S: Patchy sand over damp olive-brown earth (R+F analog of N)
   - H: Sun-baked cracked tan-buff hardpan clay plates with dark drying fissures
   - G: Neutral medium-gray concrete
   - lPath*: Compacted reddish terracotta dirt trails
   - lLogo*: Crisp Tribes winged emblem painted on weathered concrete pads
3. Reads stock 128x128 tiles directly from C:\\realstocktribe\\base\\lushDML.zip + lushTerrain.zip
   and master albedos from assets\\lush_masters\\ (100% self-contained & reproducible).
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


ALL_KEYS = ("grass", "loam", "sand", "path", "concrete", "mud", "hardpan")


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
        "grass":    (0.58, 0.42, 4.2, 0.87, 0.08, 0.26),
        "loam":     (0.56, 0.44, 4.0, 0.78, 0.10, 0.22),
        "sand":     (0.55, 0.45, 4.0, 0.54, 0.11, 0.18),
        "path":     (0.58, 0.42, 4.4, 0.67, 0.12, 0.22),
        "concrete": (0.65, 0.35, 2.6, 0.62, 0.09, 0.14),
        "mud":      (0.55, 0.45, 3.2, 0.66, 0.10, 0.18),
        "hardpan":  (0.48, 0.52, 4.8, 0.74, 0.12, 0.30),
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
    ao = np.clip(1.0 + cavity * ao_str, 0.70, 1.0)
    ao = np.clip(ao * (0.94 / max(float(ao.mean()), 0.5)), 0.70, 1.0)

    lum_low = gaussian_blur_periodic(lum, 8.0)
    albedo_hp = (lum / np.maximum(lum_low, 0.08)) - 1.0
    det_r = np.clip(0.5 + albedo_hp * 0.75, 0.0, 1.0)
    gx_d, gy_d = sobel_periodic(gaussian_blur_periodic(h_01, 0.6))
    det_nx = np.clip(0.5 - gx_d * gain * 0.85, 0.0, 1.0)
    det_ny = np.clip(0.5 - gy_d * gain * 0.85, 0.0, 1.0)
    det_a = np.clip(0.5 + (h_01 - h_local) * 1.4, 0.0, 1.0)
    detail_rgba = np.stack([det_r, det_nx, det_ny, det_a], axis=2)

    return {
        "nx": nx,
        "ny": ny,
        "rough": rough,
        "ao": ao,
        "detail_rgba": detail_rgba,
    }


def tile_family_materials(stem: str) -> set:
    """Map every lush.dml tile stem to the exact set of physical materials present."""
    s = stem.lower()
    if s.startswith("llogo"):
        return {"logo"}
    if s in ("lpath5", "lpath5a", "lpath5b"):
        return {"path"}
    if s.startswith("lpath"):
        return {"grass", "loam", "path"}

    # Strip trailing variant digits to inspect the 4 corner codes: lXXXX[digits]
    base = s.rstrip("0123456789")
    if len(base) == 5 and base[0] == "l":
        letters = set(base[1:5])
        mats = set()
        if "c" in letters:
            mats.update({"grass", "loam"})
        if "n" in letters:
            mats.update({"grass", "loam", "sand"})
        if "f" in letters:
            mats.add("sand")
        if "g" in letters:
            mats.add("concrete")
        if "r" in letters:
            mats.add("mud")
        if "s" in letters:
            mats.update({"mud", "sand"})
        if "h" in letters:
            mats.add("hardpan")
        if mats:
            return mats

    return {"grass", "loam", "sand"}


def color_calibrate_master(master: np.ndarray, target_mean_rgb: np.ndarray, target_std_scale: float = 1.0) -> np.ndarray:
    m_mean = master.mean(axis=(0, 1))
    gain = target_mean_rgb / np.maximum(m_mean, 1e-4)
    cal = master * gain[None, None, :]
    if abs(target_std_scale - 1.0) > 1e-3:
        c_mean = cal.mean(axis=(0, 1), keepdims=True)
        cal = c_mean + (cal - c_mean) * target_std_scale
    return np.clip(cal, 0.01, 0.99)


def detect_hardpan_mask(stock_rgb: np.ndarray) -> np.ndarray:
    """
    Detect cracked dry hardpan (H, lhhhh*) regions vs pebbled sand (F).
    Hardpan uniquely features smooth bright clay plates (lum > 0.68, low local pebble
    roughness hp < 0.06 -> bright_smooth ~0.32 vs sand ~0.04) and lower average high-freq
    grain (hp_avg ~0.047 vs sand ~0.078).
    """
    lum = (
        0.299 * stock_rgb[:, :, 0]
        + 0.587 * stock_rgb[:, :, 1]
        + 0.114 * stock_rgb[:, :, 2]
    )
    hp = np.abs(lum - gaussian_blur_mask(lum, 3.0))
    hp_avg = gaussian_blur_mask(hp, 20.0)
    bright_smooth = gaussian_blur_mask(((lum > 0.68) & (hp < 0.06)).astype(np.float32), 20.0)
    score = smoothstep(0.11, 0.24, bright_smooth) * 0.75 + smoothstep(0.072, 0.050, hp_avg) * 0.35
    w_h = smoothstep(0.35, 0.72, score)
    return gaussian_blur_mask(w_h, 3.0)


def compute_material_weights(stock_rgb: np.ndarray, allowed: set, grass_height: np.ndarray) -> dict:
    """
    Compute crisp blade-height-modulated weights across ALL 7 Lush materials:
    {grass, loam, sand, path, concrete, mud, hardpan}.
    Exact DangerousCrossing subsets (grass+loam, grass+loam+sand, grass+loam+path,
    grass+loam+concrete) keep their verified formulas unchanged!
    """
    h, w, _ = stock_rgb.shape
    zeros = np.zeros((h, w), dtype=np.float32)
    ones = np.ones((h, w), dtype=np.float32)

    def make_dict(**kw):
        out = {k: zeros for k in ALL_KEYS}
        out.update(kw)
        return out

    if len(allowed) == 1:
        only = next(iter(allowed))
        return make_dict(**{only: ones})

    s_clean = gaussian_blur_edge(stock_rgb, 2.2)
    r = s_clean[:, :, 0]
    g = s_clean[:, :, 1]
    b = s_clean[:, :, 2]
    lum = 0.299 * r + 0.587 * g + 0.114 * b
    h_mod = (grass_height - 0.5) * 0.18

    # Shared worn-soil detector matching stock lCCCC* (~23-26% worn meadow loam)
    bare_score = (r - g) * 2.8 + (b - 0.24) * 0.85

    # --- Verified DangerousCrossing families (exact parity preserved) ---
    if allowed == {"grass", "loam"}:
        w_loam = smoothstep(0.11, 0.30, bare_score - h_mod)
        w_loam = gaussian_blur_mask(w_loam, 0.8)
        return make_dict(grass=1.0 - w_loam, loam=w_loam)

    if allowed == {"grass", "loam", "sand"}:
        w_bare = smoothstep(0.11, 0.30, bare_score - h_mod)
        w_bare = gaussian_blur_mask(w_bare, 0.8)
        s_broad = gaussian_blur_edge(stock_rgb, 10.0)
        br, bg, bb = s_broad[:, :, 0], s_broad[:, :, 1], s_broad[:, :, 2]
        broad_sand = (br - bg) * 3.0 + (bb - 0.28) * 1.1
        local_sand = (r - g) * 2.4 + (b - 0.34) * 1.3 + (lum - 0.52) * 0.8
        sand_vs_loam = smoothstep(0.14, 0.34, broad_sand * 0.65 + local_sand * 0.35)
        sand_vs_loam = gaussian_blur_mask(sand_vs_loam, 1.2)
        return make_dict(grass=1.0 - w_bare, loam=w_bare * (1.0 - sand_vs_loam), sand=w_bare * sand_vs_loam)

    if allowed == {"grass", "loam", "path"}:
        w_bare = smoothstep(0.11, 0.30, bare_score - h_mod)
        w_bare = gaussian_blur_mask(w_bare, 0.8)
        path_score = (r - g) * 3.2 + (r - b) * 0.45 - 0.14
        w_path_raw = smoothstep(0.28, 0.48, path_score - h_mod)
        w_path_s = gaussian_blur_mask(w_path_raw, 4.0)
        path_vs_loam = smoothstep(0.22, 0.56, w_path_raw * 0.55 + w_path_s * 0.45)
        return make_dict(grass=1.0 - w_bare, loam=w_bare * (1.0 - path_vs_loam), path=w_bare * path_vs_loam)

    if allowed == {"grass", "loam", "concrete"}:
        chroma = np.maximum(np.maximum(r, g), b) - np.minimum(np.minimum(r, g), b)
        w_conc = 1.0 - smoothstep(0.055, 0.135, chroma + h_mod * 0.5)
        w_conc = gaussian_blur_mask(w_conc, 0.8)
        w_loam = (1.0 - w_conc) * gaussian_blur_mask(smoothstep(0.11, 0.30, bare_score - h_mod), 0.8)
        w_grass = np.clip(1.0 - w_conc - w_loam, 0.0, 1.0)
        return make_dict(grass=w_grass, loam=w_loam, concrete=w_conc)

    # --- Extended Lush families involving mud (R), hardpan (H), sand (F/S), grass (C/N) ---

    # Pure 2-way: mud (R) + sand (F) — covers lSSSS*, lFFRR, lFRRR, lRRSS*, lFFSS, lFRSS, etc.
    if allowed == {"mud", "sand"}:
        # Mud: mean (0.39, 0.34, 0.24), lum ~0.34, r-g ~0.055
        # Sand: mean (0.72, 0.54, 0.45), lum ~0.58, r-g ~0.18
        sand_score = (lum - 0.42) * 3.0 + (r - g - 0.09) * 3.2 + (b - 0.31) * 1.8
        w_sand = smoothstep(-0.08, 0.26, sand_score - h_mod * 0.35)
        w_sand = gaussian_blur_mask(w_sand, 0.9)
        return make_dict(sand=w_sand, mud=1.0 - w_sand)

    # Pure 2-way: mud (R) + hardpan (H) — covers lHHRR, lHRRR, lRHHH
    if allowed == {"mud", "hardpan"}:
        # Hardpan plates are bright (~0.75) with thin dark cracks; mud is uniformly dark (~0.34)
        s_broad = gaussian_blur_edge(stock_rgb, 6.0)
        bl = 0.299 * s_broad[:, :, 0] + 0.587 * s_broad[:, :, 1] + 0.114 * s_broad[:, :, 2]
        br_g = s_broad[:, :, 0] - s_broad[:, :, 1]
        hp_score = (bl - 0.44) * 3.2 + (br_g - 0.09) * 3.0 + (s_broad[:, :, 2] - 0.32) * 1.6
        w_hp = smoothstep(-0.08, 0.24, hp_score - h_mod * 0.25)
        w_hp = gaussian_blur_mask(w_hp, 1.2)
        return make_dict(hardpan=w_hp, mud=1.0 - w_hp)

    # Pure 2-way: sand (F) + hardpan (H) — covers lFHHH, lHFFF, lHHFF
    if allowed == {"sand", "hardpan"}:
        w_hp = detect_hardpan_mask(stock_rgb)
        return make_dict(hardpan=w_hp, sand=1.0 - w_hp)

    # 3-way: mud (R) + sand (F) + hardpan (H) — covers lFHRR, lRFHH, lRHFF
    if allowed == {"mud", "sand", "hardpan"}:
        s_broad = gaussian_blur_edge(stock_rgb, 6.0)
        bl = 0.299 * s_broad[:, :, 0] + 0.587 * s_broad[:, :, 1] + 0.114 * s_broad[:, :, 2]
        br_g = s_broad[:, :, 0] - s_broad[:, :, 1]
        bright_score = (bl - 0.43) * 3.0 + (br_g - 0.09) * 3.0 + (s_broad[:, :, 2] - 0.31) * 1.6
        w_bright = smoothstep(-0.08, 0.24, bright_score - h_mod * 0.30)
        w_bright = gaussian_blur_mask(w_bright, 1.0)
        w_hp_rel = detect_hardpan_mask(stock_rgb)
        return make_dict(
            mud=1.0 - w_bright,
            hardpan=w_bright * w_hp_rel,
            sand=w_bright * (1.0 - w_hp_rel),
        )

    # General grass-containing mixes with any subset of {mud, sand, hardpan}
    # Step A: Separate grass from non-grass using the exact same meadow grass rule as lCCCC*,
    # plus an explicit olive-mud detector (lrrrr has g-b ~0.10 & r-g ~0.055 vs grass g-b ~0.22).
    w_bare = smoothstep(0.11, 0.30, bare_score - h_mod)
    w_bare = gaussian_blur_mask(w_bare, 0.8)

    has_mud = "mud" in allowed
    has_sand = "sand" in allowed
    has_hp = "hardpan" in allowed

    if has_mud:
        mud_bare = smoothstep(0.175, 0.120, (g - b) + h_mod * 0.15) * smoothstep(0.015, 0.048, (r - g) - h_mod * 0.08)
        w_bare = np.maximum(w_bare, gaussian_blur_mask(mud_bare, 0.9))
    w_grass = 1.0 - w_bare

    # Step B: Inside non-grass (w_bare), split bright dry earth (sand / hardpan) vs dark soil (mud / loam)
    s_broad = gaussian_blur_edge(stock_rgb, 8.0)
    br, bg, bb = s_broad[:, :, 0], s_broad[:, :, 1], s_broad[:, :, 2]
    b_lum = 0.299 * br + 0.587 * bg + 0.114 * bb

    if has_sand or has_hp:
        broad_bright = (br - bg) * 3.0 + (bb - 0.30) * 1.3 + (b_lum - 0.46) * 2.2
        local_bright = (r - g) * 2.4 + (b - 0.34) * 1.3 + (lum - 0.50) * 1.4
        bright_vs_dark = smoothstep(0.10, 0.36, broad_bright * 0.65 + local_bright * 0.35)
        bright_vs_dark = gaussian_blur_mask(bright_vs_dark, 1.2)
    else:
        bright_vs_dark = zeros

    w_bright = w_bare * bright_vs_dark
    w_dark = w_bare * (1.0 - bright_vs_dark)

    # Split w_bright between hardpan and sand
    if has_hp and has_sand:
        w_hp_rel = detect_hardpan_mask(stock_rgb)
        w_hp = w_bright * w_hp_rel
        w_sand = w_bright * (1.0 - w_hp_rel)
    elif has_hp:
        w_hp = w_bright
        w_sand = zeros
    elif has_sand:
        w_hp = zeros
        w_sand = w_bright
    else:
        w_hp = zeros
        w_sand = zeros

    # Split w_dark between mud (broad dark damp silt zone) and loam (small worn soil patches inside grass)
    if has_mud:
        # Mud zones have broad uniform darkness (low local luminance & low green) away from grass
        grass_broad = gaussian_blur_mask(w_grass, 10.0)
        mud_color = smoothstep(0.46, 0.34, b_lum) * smoothstep(0.14, 0.04, np.abs((br - bg) - 0.055))
        mud_vs_loam = smoothstep(0.22, 0.58, (1.0 - grass_broad) * 0.72 + mud_color * 0.38)
        mud_vs_loam = gaussian_blur_mask(mud_vs_loam, 1.5)
        w_mud = w_dark * mud_vs_loam
        w_loam = w_dark * (1.0 - mud_vs_loam)
    else:
        w_mud = zeros
        w_loam = w_dark

    return make_dict(grass=w_grass, loam=w_loam, sand=w_sand, mud=w_mud, hardpan=w_hp)


def synthesize_logo_tile(
    s_up: np.ndarray,
    rolled_conc: np.ndarray,
    rolled_conc_surf: dict,
) -> tuple[Image.Image, Image.Image, dict]:
    """
    Remaster lLogo1..10: crisp 512x512 concrete master + razor-sharp upscaled Tribes winged
    emblem paint (navy slate + worn brass/gold weathering) modulated by concrete micro-grain.
    """
    lum = 0.299 * s_up[:, :, 0] + 0.587 * s_up[:, :, 1] + 0.114 * s_up[:, :, 2]
    # Crisp anti-aliased silhouette mask of the dark painted emblem (concrete lum ~0.52, paint lum ~0.22..0.38)
    lum_s = gaussian_blur_mask(lum, 1.1)
    w_paint = 1.0 - smoothstep(0.39, 0.45, lum_s)

    # Extract high-frequency concrete grain (zero-mean) so the painted emblem sits realistically on concrete
    conc_lum = 0.299 * rolled_conc[:, :, 0] + 0.587 * rolled_conc[:, :, 1] + 0.114 * rolled_conc[:, :, 2]
    conc_grain = np.clip(conc_lum / max(float(conc_lum.mean()), 0.1), 0.78, 1.22)

    # Cleanly denoise paint interior slightly and apply crisp concrete grain
    paint_clean = gaussian_blur_edge(s_up, 0.9)
    paint_rgb = np.clip(paint_clean * (0.72 + 0.28 * conc_grain)[:, :, None], 0.01, 0.99)

    out = np.clip(
        (1.0 - w_paint[:, :, None]) * rolled_conc + w_paint[:, :, None] * paint_rgb,
        0.0,
        1.0,
    )
    albedo_im = Image.fromarray((out * 255.0 + 0.5).astype(np.uint8), mode="RGB")

    # Subtle paint-edge normal step + slightly smoother painted surface roughness
    nx = rolled_conc_surf["nx"].copy()
    ny = rolled_conc_surf["ny"].copy()
    rough = rolled_conc_surf["rough"] * (1.0 - w_paint * 0.12)
    ao = rolled_conc_surf["ao"].copy()
    egx, egy = sobel_edge(gaussian_blur_mask(w_paint, 1.2))
    nx = nx - egx * 0.28
    ny = ny - egy * 0.28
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
    return albedo_im, nrm_im, {"concrete": float((1.0 - w_paint).mean()), "paint": float(w_paint.mean())}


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

    allowed = tile_family_materials(stem)

    if allowed == {"logo"}:
        rc = xform_map(masters_cal["concrete"])
        rnx, rny = xform_normal(surf_maps["concrete"]["nx"], surf_maps["concrete"]["ny"])
        rs = {
            "nx": rnx,
            "ny": rny,
            "rough": xform_map(surf_maps["concrete"]["rough"]),
            "ao": xform_map(surf_maps["concrete"]["ao"]),
        }
        return synthesize_logo_tile(s_up, rc, rs)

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

    g_lum = (
        0.299 * rolled_m["grass"][:, :, 0]
        + 0.587 * rolled_m["grass"][:, :, 1]
        + 0.114 * rolled_m["grass"][:, :, 2]
    )
    g_h = np.clip((g_lum - g_lum.mean()) / (g_lum.std() * 2.5 + 1e-4) + 0.5, 0.0, 1.0)

    weights = compute_material_weights(s_up, allowed, g_h)

    # Subtle broad luminance modulation so macro shade patterns stay organic with zero border step
    s_macro_broad = gaussian_blur_edge(s_up, 18.0)
    s_broad_lum = (
        0.299 * s_macro_broad[:, :, 0]
        + 0.587 * s_macro_broad[:, :, 1]
        + 0.114 * s_macro_broad[:, :, 2]
    )
    lum_rel = np.clip(s_broad_lum / max(float(s_broad_lum.mean()), 0.12), 0.80, 1.20)

    c_grass   = rolled_m["grass"]    * (1.0 + (lum_rel - 1.0) * 0.25)[:, :, None]
    c_loam    = rolled_m["loam"]     * (1.0 + (lum_rel - 1.0) * 0.28)[:, :, None]
    c_sand    = rolled_m["sand"]     * (1.0 + (lum_rel - 1.0) * 0.28)[:, :, None]
    c_conc    = rolled_m["concrete"] * (1.0 + (lum_rel - 1.0) * 0.25)[:, :, None]
    c_mud     = rolled_m["mud"]      * (1.0 + (lum_rel - 1.0) * 0.24)[:, :, None]
    c_hardpan = rolled_m["hardpan"]  * (1.0 + (lum_rel - 1.0) * 0.22)[:, :, None]

    s_macro_path = gaussian_blur_edge(s_up, 10.0)
    p_lum = 0.299 * s_macro_path[:, :, 0] + 0.587 * s_macro_path[:, :, 1] + 0.114 * s_macro_path[:, :, 2]
    p_mask = weights["path"] > 0.5
    p_mean = float(p_lum[p_mask].mean()) if p_mask.any() else float(p_lum.mean())
    p_rel = np.clip(p_lum / max(p_mean, 0.12), 0.80, 1.20)
    c_path = rolled_m["path"] * (1.0 + (p_rel - 1.0) * 0.35)[:, :, None]

    out = np.clip(
        weights["grass"][:, :, None] * c_grass
        + weights["loam"][:, :, None] * c_loam
        + weights["sand"][:, :, None] * c_sand
        + weights["path"][:, :, None] * c_path
        + weights["concrete"][:, :, None] * c_conc
        + weights["mud"][:, :, None] * c_mud
        + weights["hardpan"][:, :, None] * c_hardpan,
        0.0,
        1.0,
    )
    albedo_im = Image.fromarray((out * 255.0 + 0.5).astype(np.uint8), mode="RGB")

    nx = sum(weights[k] * rolled_surf[k]["nx"] for k in ALL_KEYS)
    ny = sum(weights[k] * rolled_surf[k]["ny"] for k in ALL_KEYS)
    rough = sum(weights[k] * rolled_surf[k]["rough"] for k in ALL_KEYS)
    ao = sum(weights[k] * rolled_surf[k]["ao"] for k in ALL_KEYS)

    # Crisp turf-edge micro-lip wherever grass meets worn loam, sand, mud, hardpan, dirt path, or concrete!
    if weights["grass"].min() < 0.95 and weights["grass"].max() > 0.05:
        egx, egy = sobel_edge(gaussian_blur_mask(weights["grass"], 2.0))
        nx = nx - egx * 0.72
        ny = ny - egy * 0.72
        edge_mag = np.sqrt(egx * egx + egy * egy)
        ao = np.clip(ao * (1.0 - np.clip(edge_mag * 0.65, 0.0, 0.18)), 0.65, 1.0)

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
    return albedo_im, nrm_im, info


def load_lush_stock_tiles(tribes_base: str) -> list[tuple[str, Image.Image]]:
    """Read all unique terrain tile images referenced in lush.dml from lushDML.zip."""
    with zipfile.ZipFile(os.path.join(tribes_base, "lushTerrain.zip")) as zf:
        dml = zf.read("lush.dml")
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
    with zipfile.ZipFile(os.path.join(tribes_base, "lushDML.zip")) as zf:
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
    masters_dir = os.path.join(repo_root, "assets", "lush_masters")
    tribes_base = r"C:\realstocktribe\base"
    tex_dir = r"C:\realstocktribe\plugins\TangerineTrees\textures"
    det_dir = r"C:\realstocktribe\plugins\TangerineTrees\detail"
    out_preview_dir = r"C:\Users\c\.gemini\antigravity\brain\e3fea66e-5ae4-4ffe-b547-adde3e6bb9e6\scratch"
    os.makedirs(tex_dir, exist_ok=True)
    os.makedirs(det_dir, exist_ok=True)
    os.makedirs(out_preview_dir, exist_ok=True)

    master_paths = {
        "grass":    os.path.join(masters_dir, "grass.jpg"),
        "sand":     os.path.join(masters_dir, "sand.jpg"),
        "path":     os.path.join(masters_dir, "path.jpg"),
        "concrete": os.path.join(masters_dir, "concrete.jpg"),
        "mud":      os.path.join(masters_dir, "mud.jpg"),
        "hardpan":  os.path.join(masters_dir, "hardpan.jpg"),
    }

    # Stock-calibrated Lush archetype palettes (verified against lushDML.zip means):
    target_means = {
        "grass":    np.array([ 92.0, 100.0,  41.0], dtype=np.float32) / 255.0,
        "loam":     np.array([136.0, 108.0,  78.0], dtype=np.float32) / 255.0,
        "sand":     np.array([181.9, 137.9, 113.9], dtype=np.float32) / 255.0,
        "path":     np.array([181.6, 120.7,  86.6], dtype=np.float32) / 255.0,
        "concrete": np.array([133.3, 133.3, 132.7], dtype=np.float32) / 255.0,
        "mud":      np.array([100.5,  86.5,  61.2], dtype=np.float32) / 255.0,
        "hardpan":  np.array([196.0, 149.2, 123.5], dtype=np.float32) / 255.0,
    }
    std_scales = {
        "grass": 1.05,
        "loam": 1.20,
        "sand": 1.25,
        "path": 1.22,
        "concrete": 1.10,
        "mud": 1.08,
        "hardpan": 1.12,
    }

    print("Building 7 calibrated seamless Lush masters (grass, loam, sand, path, concrete, mud, hardpan)...")
    raw_seamless = {}
    for k, p in master_paths.items():
        raw = np.asarray(Image.open(p).convert("RGB"), dtype=np.float32) / 255.0
        # Use a slightly tighter seam blend on hardpan so polygonal cracks stay crisp
        bf = 0.10 if k == "hardpan" else 0.14
        raw_seamless[k] = make_seamless_master(raw, target_size=512, blend_frac=bf)

    # Loam combines fine sand pebbles + compacted dirt cracks (shifted so it never correlates with sand/path!)
    raw_seamless["loam"] = (
        0.55 * np.roll(np.roll(raw_seamless["path"], 173, axis=0), 241, axis=1)
        + 0.45 * np.roll(np.roll(raw_seamless["sand"], 311, axis=0), 97, axis=1)
    )

    masters_cal, surf_maps = {}, {}
    for k in ALL_KEYS:
        cal = color_calibrate_master(raw_seamless[k], target_means[k], std_scales[k])
        masters_cal[k] = cal
        surf_maps[k] = build_master_surface_maps(cal, k)
        if k in ("grass", "sand", "path", "concrete"):
            det_im = Image.fromarray((surf_maps[k]["detail_rgba"] * 255.0 + 0.5).astype(np.uint8), mode="RGBA")
            det_im.save(os.path.join(det_dir, f"detail_{k}.png"), optimize=True)
        cm = cal.mean(axis=(0, 1)) * 255.0
        print(f"  {k:10s}: mean=({cm[0]:5.1f},{cm[1]:5.1f},{cm[2]:5.1f}) rough={surf_maps[k]['rough'].mean():.2f}")

    stock_tiles = load_lush_stock_tiles(tribes_base)
    print(f"Synthesizing ALL {len(stock_tiles)} lush.dml 512x512 albedo + normal pairs -> {tex_dir}")
    results = {}
    for idx, (stem, stock_im) in enumerate(stock_tiles, 1):
        albedo_im, nrm_im, info = synthesize_tile(stock_im, stem, masters_cal, surf_maps, out_size=512)
        albedo_im.save(os.path.join(tex_dir, stem + ".png"), optimize=True)
        nrm_im.save(os.path.join(tex_dir, stem + "_nrm.png"), optimize=True)
        results[stem.lower()] = (stem, stock_im, albedo_im, info)
        if idx % 25 == 0 or idx == len(stock_tiles):
            print(f"  [{idx:3d}/{len(stock_tiles)}] synthesized...")

    # Save visual verification contact sheet of the newly added Lush materials & transitions!
    sample_stems = [
        "lrrrr", "lhhhh", "lssss", "lccrr", "lffrr", "lhhrr",
        "lchhh", "lfhhh", "lcfhh", "lfhrr", "lfrss", "llogo6",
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
        summary = " ".join(f"{k[0]}:{v*100:.0f}%" for k, v in sorted(info.items(), key=lambda kv: -kv[1])[:3])
        draw.text((x0 + 2, y0 + tw + 4), f"{st} STOCK | REMASTER ({summary})", fill=(170, 240, 180))
    comp_path = os.path.join(out_preview_dir, "lush_full_new_compare.png")
    comp.save(comp_path)

    # Save 3-tile stitch checks across the new Lush material chains (Raindance/Broadside transitions)
    chains = [
        ("C -> CC-RR -> R", ["lcccc", "lccrr", "lrrrr"]),
        ("R -> RR-SS -> S -> FF-SS -> F", ["lrrrr", "lrrss", "lssss", "lffss", "lffff"]),
        ("F -> F-HHH -> H -> HH-RR -> R", ["lffff", "lfhhh", "lhhhh", "lhhrr", "lrrrr"]),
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
    stitch_path = os.path.join(out_preview_dir, "lush_full_stitch.png")
    stitch.save(stitch_path)
    print(f"Done! Saved {comp_path} and {stitch_path}")


if __name__ == "__main__":
    main()
