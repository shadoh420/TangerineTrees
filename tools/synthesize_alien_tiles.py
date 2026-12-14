"""
Synthesize stock-anchored 512x512 remastered Alien (alien.dml) terrain tiles — ALL 100 unique
tiles used across AntHill, Citadels, DeathKnell, FreeForAll, and NoQuarter — PLUS matched
512x512 Normal/Roughness/Micro-AO maps (<stem>_nrm.png).

Balanced Direct-Albedo Remaster Design (per Terrain-remaster-plan.md):
1. All physical surface regions render directly from crisp 1024x1024 seamless PBR masters
   (ZERO 1998 blurry stock paint smears underneath).
2. Preserves exact physical material boundaries and iconic Tribes Alien world landmarks:
   - C: Smooth pale sunlit golden-yellow fine dune sand (Sand, fType=10)
   - R: Pale cream-gold granulated oasis/desert sand (Sand, fType=10)
   - D: Sun-baked cracked pale-cream alkali clay hardpan (PackedEarth, fType=14)
   - G: Deep mossy olive-green alien turf & forest moss (SoftEarth, fType=13)
   - apath*: Pale golden sand trails cutting through mossy olive turf (SoftEarth, fType=13)
   - aspath*: Warm golden-ochre packed trails across pale cream-gold sand (Sand, fType=10)
3. Reads stock 128x128 tiles directly from C:\\realstocktribe\\base\\alienDML.zip + alienTerrain.zip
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
    "alien_sand_gold",
    "alien_sand_cream",
    "alien_hardpan",
    "alien_moss",
    "alien_path_ochre",
)


def make_seamless_master(img_rgb: np.ndarray, target_size: int = 512, blend_frac: float = 0.14) -> np.ndarray:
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
    h_mid = gaussian_blur_periodic(h_01, 2.4)
    gx_f, gy_f = sobel_periodic(h_fine)
    gx_m, gy_m = sobel_periodic(h_mid)

    profiles = {
        # (fine_w, mid_w, nrm_gain, rough_base, rough_var, ao_strength)
        "alien_sand_gold":  (0.45, 0.55, 2.3, 0.75, 0.07, 0.12),
        "alien_sand_cream": (0.58, 0.42, 2.6, 0.77, 0.08, 0.14),
        "alien_hardpan":    (0.64, 0.36, 4.4, 0.82, 0.10, 0.26),
        "alien_moss":       (0.60, 0.40, 3.4, 0.88, 0.08, 0.20),
        "alien_path_ochre": (0.56, 0.44, 2.8, 0.78, 0.08, 0.15),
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

    return {"nx": nx, "ny": ny, "rough": rough, "ao": ao}


def color_calibrate_master(master: np.ndarray, target_mean_rgb: np.ndarray, target_std_scale: float = 1.0) -> np.ndarray:
    m_mean = master.mean(axis=(0, 1))
    gain = target_mean_rgb / np.maximum(m_mean, 1e-4)
    cal = master * gain[None, None, :]
    if abs(target_std_scale - 1.0) > 1e-3:
        c_mean = cal.mean(axis=(0, 1), keepdims=True)
        cal = c_mean + (cal - c_mean) * target_std_scale
    return np.clip(cal, 0.01, 0.99)


def parse_alien_corners(stem: str) -> str | None:
    s = stem.lower()
    if s.startswith("apath") or s.startswith("aspath"):
        return None
    m = re.match(r'^a([cdgr]{4})\d*$', s)
    return m.group(1).upper() if m else None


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
        rolled_m[k] = xform_map(masters_cal[k])
        rnx, rny = xform_normal(surf_maps[k]["nx"], surf_maps[k]["ny"])
        rolled_surf[k] = {
            "nx": rnx,
            "ny": rny,
            "rough": xform_map(surf_maps[k]["rough"]),
            "ao": xform_map(surf_maps[k]["ao"]),
        }

    moss_h = norm_height(rolled_m["alien_moss"])
    hardpan_h = norm_height(rolled_m["alien_hardpan"])
    sand_h = norm_height(rolled_m["alien_sand_cream"])

    low = stem.lower()
    zeros = np.zeros((out_size, out_size), dtype=np.float32)
    ones = np.ones((out_size, out_size), dtype=np.float32)

    s_clean = gaussian_blur_edge(s_up, 1.7)
    r_s, g_s, b_s = s_clean[:, :, 0], s_clean[:, :, 1], s_clean[:, :, 2]
    lum_s = 0.299 * r_s + 0.587 * g_s + 0.114 * b_s
    gr_s = g_s - r_s  # positive on mossy green grass G, negative on golden sand C/R/D
    rb_s = r_s - b_s

    w_c = zeros.copy()
    w_r = zeros.copy()
    w_d = zeros.copy()
    w_g = zeros.copy()
    w_p = zeros.copy()

    # CASE 1: Mossy Grass <-> Pale Sand Paths (apath1..5*, apathcurve1*)
    if low.startswith("apath"):
        if low.startswith("apath1"):
            w_g = ones.copy()
        elif low.startswith("apath5"):
            w_r = ones.copy()
        else:
            # Clean high-contrast split: olive moss G (lum~0.34, g>r) vs cream-gold sand R (lum~0.83, r>g)
            sand_score = (lum_s - 0.52) * 3.0 + (-gr_s - 0.02) * 5.0 + (moss_h - 0.5) * 0.24
            w_r = gaussian_blur_mask(smoothstep(-0.08, 0.58, sand_score), 1.35)
            w_g = np.clip(1.0 - w_r, 0.0, 1.0)
        info = {"family": "apath", "moss_pct": round(float(w_g.mean() * 100.0), 1)}

    # CASE 2: Pale Cream Sand <-> Golden-Ochre Sand Trails (aspath1..5*, aspathcurve1*)
    elif low.startswith("aspath"):
        if low.startswith("aspath1"):
            w_r = ones.copy()
        elif low.startswith("aspath5"):
            w_p = ones.copy()
        else:
            # Stock trail is distinctly deeper golden-ochre (rb~0.43, lum~0.75) vs pale cream sand (rb~0.29, lum~0.84)
            ochre_score = (rb_s - 0.315) * 9.5 + (0.82 - lum_s) * 4.5 + (sand_h - 0.5) * 0.24
            w_p = gaussian_blur_mask(smoothstep(-0.05, 0.72, ochre_score), 1.6)
            w_r = np.clip(1.0 - w_p, 0.0, 1.0)
        info = {"family": "aspath", "ochre_pct": round(float(w_p.mean() * 100.0), 1)}

    # CASE 3: Standard 4-Corner Natural Alien Tiles (a[CDGR]{4}[digits])
    else:
        corners = parse_alien_corners(stem)
        if corners is None:
            raise ValueError(f"Unrecognized Alien tile stem: {stem}")
        has_g = "G" in corners
        has_d = "D" in corners
        has_c = "C" in corners
        has_r = "R" in corners

        # 1) Mossy olive grass (G): unmistakable dark green (lum~0.34, g>r)
        if set(corners) == {"G"}:
            w_g = ones.copy()
        elif has_g:
            prior_g = corner_bilinear_mask(corners, "G", out_size)
            grass_score = (0.58 - lum_s) * 2.8 + (gr_s + 0.02) * 5.2 + (prior_g - 0.45) * 0.65 + (moss_h - 0.5) * 0.26
            w_g = gaussian_blur_mask(smoothstep(0.02, 0.62, grass_score), 1.35)
        w_nong = np.clip(1.0 - w_g, 0.0, 1.0)

        # 2) Sun-baked cracked pale alkali hardpan (D) inside non-grass pixels
        if has_d:
            if set(corners) == {"D"}:
                w_d_rel = ones.copy()
            else:
                prior_d = corner_bilinear_mask(corners, "D", out_size)
                # Detect stock's crisp dark clay cracks (local contrast / low min lum) + spatial corner prior!
                lum_hi = 0.299 * s_up[:, :, 0] + 0.587 * s_up[:, :, 1] + 0.114 * s_up[:, :, 2]
                loc_m = gaussian_blur_edge(lum_hi, 7.0)
                crack_sig = gaussian_blur_edge(np.clip((loc_m - lum_hi) * 6.0, 0.0, 1.0), 7.5)
                d_score = (prior_d - 0.42) * 1.85 + (crack_sig - 0.12) * 3.2 + (hardpan_h - 0.5) * 0.22
                w_d_rel = smoothstep(-0.08, 0.55, d_score) * smoothstep(0.04, 0.32, prior_d + crack_sig * 0.5)
                w_d_rel = gaussian_blur_mask(w_d_rel, 1.55)
            w_d = w_nong * w_d_rel
        w_sand_total = np.clip(w_nong - w_d, 0.0, 1.0)

        # 3) Golden sand (C) vs Cream sand (R) inside w_sand_total
        if has_c and not has_r:
            w_c = w_sand_total
        elif has_r and not has_c:
            w_r = w_sand_total
        elif has_c and has_r:
            pc = corner_bilinear_mask(corners, "C", out_size)
            pr = corner_bilinear_mask(corners, "R", out_size)
            denom = pc + pr + 1e-4
            c_prior = pc / denom
            # C is warmer golden (rb~0.354), R is paler cream (rb~0.293)
            c_color = smoothstep(0.285, 0.355, rb_s)
            c_blend = gaussian_blur_mask(0.60 * c_prior + 0.40 * c_color, 2.2)
            w_c = w_sand_total * c_blend
            w_r = w_sand_total * (1.0 - c_blend)
        else:
            w_r = w_sand_total

        info = {
            "family": corners,
            "G": round(float(w_g.mean() * 100.0), 1),
            "D": round(float(w_d.mean() * 100.0), 1),
            "sand": round(float((w_c + w_r).mean() * 100.0), 1),
        }

    # Subtle broad macro luminance modulation so stock grass shadows & sand dunes stay grounded
    s_broad = gaussian_blur_edge(s_up, 12.0)
    s_broad_lum = 0.299 * s_broad[:, :, 0] + 0.587 * s_broad[:, :, 1] + 0.114 * s_broad[:, :, 2]

    def mod_m(key: str, mask: np.ndarray, gain: float, dref: float) -> np.ndarray:
        ref = float(s_broad_lum[mask > 0.45].mean()) if (mask > 0.45).any() else dref
        rel = np.clip(s_broad_lum / max(ref, 0.20), 0.84, 1.16)
        return np.clip(rolled_m[key] * (1.0 + (rel - 1.0) * gain)[:, :, None], 0.01, 0.99)

    c_c = mod_m("alien_sand_gold", w_c, 0.20, 0.80)
    c_r = mod_m("alien_sand_cream", w_r, 0.20, 0.83)
    c_d = mod_m("alien_hardpan", w_d, 0.18, 0.70)
    c_g = mod_m("alien_moss", w_g, 0.30, 0.34)
    c_p = mod_m("alien_path_ochre", w_p, 0.24, 0.74)

    out = np.clip(
        w_c[:, :, None] * c_c
        + w_r[:, :, None] * c_r
        + w_d[:, :, None] * c_d
        + w_g[:, :, None] * c_g
        + w_p[:, :, None] * c_p,
        0.0,
        1.0,
    )
    albedo_im = Image.fromarray((out * 255.0 + 0.5).astype(np.uint8), mode="RGB")

    weights = {
        "alien_sand_gold": w_c,
        "alien_sand_cream": w_r,
        "alien_hardpan": w_d,
        "alien_moss": w_g,
        "alien_path_ochre": w_p,
    }
    nx = sum(weights[k] * rolled_surf[k]["nx"] for k in ALL_KEYS)
    ny = sum(weights[k] * rolled_surf[k]["ny"] for k in ALL_KEYS)
    rough = sum(weights[k] * rolled_surf[k]["rough"] for k in ALL_KEYS)
    ao = sum(weights[k] * rolled_surf[k]["ao"] for k in ALL_KEYS)

    # Subtle raised moss-turf edge normal where olive moss meets sand/hardpan
    if float(w_g.min()) < 0.95 and float(w_g.max()) > 0.05:
        egx, egy = sobel_edge(gaussian_blur_mask(w_g, 1.8))
        nx = nx - egx * 0.58
        ny = ny - egy * 0.58
        edge_mag = np.sqrt(egx * egx + egy * egy)
        ao = np.clip(ao * (1.0 - np.clip(edge_mag * 0.50, 0.0, 0.14)), 0.66, 1.0)

    n_len = np.sqrt(nx * nx + ny * ny + 1.0)
    nx = np.clip(nx / n_len, -0.98, 0.98)
    ny = np.clip(ny / n_len, -0.98, 0.98)

    nrm_rgba = np.stack([
        np.clip(0.5 + 0.5 * nx, 0.0, 1.0),
        np.clip(0.5 + 0.5 * ny, 0.0, 1.0),
        np.clip(rough, 0.28, 0.98),
        np.clip(ao, 0.64, 1.0),
    ], axis=2)
    nrm_im = Image.fromarray((nrm_rgba * 255.0 + 0.5).astype(np.uint8), mode="RGBA")

    return albedo_im, nrm_im, info


def load_alien_dml_stems(terrain_zip_path: str) -> list[str]:
    with zipfile.ZipFile(terrain_zip_path, "r") as zf:
        raw = zf.read("alien.dml")
    first_off = re.search(rb'([A-Za-z0-9_\-\.]+\.bmp)\x00', raw, re.IGNORECASE).start()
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

    alien_ter_zip = r"C:\realstocktribe\base\alienTerrain.zip"
    alien_dml_zip = r"C:\realstocktribe\base\alienDML.zip"

    master_files = {
        "alien_sand_gold":  os.path.join(assets_dir, "desert_masters", "sand_fine.jpg"),
        "alien_sand_cream": os.path.join(assets_dir, "desert_masters", "sand_tan.jpg"),
        "alien_hardpan":    os.path.join(assets_dir, "lush_masters",   "hardpan.jpg"),
        "alien_moss":       os.path.join(assets_dir, "lush_masters",   "grass.jpg"),
        "alien_path_ochre": os.path.join(assets_dir, "lush_masters",   "sand.jpg"),
    }

    print("Loading & seamless-tiling 5 Alien PBR masters...")
    masters_raw = {}
    for k, path in master_files.items():
        arr = np.asarray(Image.open(path).convert("RGB"), dtype=np.float32) / 255.0
        masters_raw[k] = make_seamless_master(arr, target_size=512, blend_frac=0.14)

    targets = {
        "alien_sand_gold":  (np.array([232.0, 203.0, 142.0], dtype=np.float32) / 255.0, 1.16),  # acccc*
        "alien_sand_cream": (np.array([234.0, 209.0, 159.0], dtype=np.float32) / 255.0, 1.18),  # arrrr*
        "alien_hardpan":    (np.array([197.0, 177.0, 130.0], dtype=np.float32) / 255.0, 1.12),  # adddd*
        "alien_moss":       (np.array([ 80.0,  94.0,  53.0], dtype=np.float32) / 255.0, 1.05),  # agggg*
        "alien_path_ochre": (np.array([222.0, 185.0, 114.0], dtype=np.float32) / 255.0, 1.12),  # aspath5*
    }
    masters_cal = {}
    surf_maps = {}
    for k in ALL_KEYS:
        tgt_rgb, std_s = targets[k]
        masters_cal[k] = color_calibrate_master(masters_raw[k], tgt_rgb, target_std_scale=std_s)
        surf_maps[k] = build_master_surface_maps(masters_cal[k], k)
        m = masters_cal[k].mean(axis=(0, 1)) * 255.0
        print(f"  {k:18s} calibrated mean=({m[0]:5.1f},{m[1]:5.1f},{m[2]:5.1f})")

    stems = load_alien_dml_stems(alien_ter_zip)
    print(f"\nSynthesizing ALL {len(stems)} unique alien.dml tiles (512x512 albedo + _nrm.png)...")

    compare_stems = [
        "acccc1", "arrrr", "adddd", "agggg",
        "accdd", "accgg", "accrr", "addgg", "addrr", "arrgg",
        "acdgg", "acdrr", "acgrr", "adgrr",
        "apath1a", "apath2b", "apath4a", "apath4c", "apath5a", "apathcurve1a",
        "aspath1a", "aspath2b", "aspath4a", "aspath5a", "aspathcurve1a",
    ]
    compare_cache = {}
    stitch_stems = [
        "acccc1", "accdd", "adddd",
        "adddd", "addgg", "agggg",
        "arrrr", "arrgg", "agggg1",
    ]
    stitch_cache = {}

    with zipfile.ZipFile(alien_dml_zip, "r") as zf:
        png_map = {
            os.path.splitext(os.path.basename(n))[0].lower(): n
            for n in zf.namelist()
            if n.lower().endswith(".png")
        }
        for idx, stem in enumerate(stems, 1):
            stock_im = Image.open(io.BytesIO(zf.read(png_map[stem]))).convert("RGB")
            albedo_im, nrm_im, info = synthesize_tile(stock_im, stem, masters_cal, surf_maps, out_size=512)
            albedo_im.save(os.path.join(out_dir, f"{stem}.png"), optimize=False)
            nrm_im.save(os.path.join(out_dir, f"{stem}_nrm.png"), optimize=False)

            if stem in compare_stems:
                compare_cache[stem] = (stock_im, albedo_im, nrm_im)
            if stem in stitch_stems:
                stitch_cache[stem] = albedo_im
            if idx % 20 == 0 or idx == len(stems):
                print(f"  [{idx:3d}/{len(stems)}] {stem:14s} {info}")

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
    cmp_path = os.path.join(scratch_dir, "alien_compare.png")
    sheet.save(cmp_path)

    chains = [
        ("C | C->D (rot90) | D", [("acccc1", 0), ("accdd", 90), ("adddd", 0)]),
        ("D | D->G (rot90) | G", [("adddd", 0), ("addgg", 90), ("agggg", 0)]),
        ("R | R->G (rot90) | G", [("arrrr", 0), ("arrgg", 90), ("agggg1", 0)]),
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
    st_path = os.path.join(scratch_dir, "alien_stitch.png")
    st_sheet.save(st_path)
    print(f"Saved {cmp_path} and {st_path}")
    print(f"Done! Wrote {len(stems) * 2} Alien PNGs to {out_dir}")


if __name__ == "__main__":
    main()
