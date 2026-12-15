"""
Synthesize stock-anchored 512x512 remastered Mud (mud.dml) terrain tiles — ALL 142 unique
tiles used across KingUnderTheHill, Mudslide, and 2_Weapons — PLUS matched 512x512
Normal/Roughness/Micro-AO maps (<stem>_nrm.png).

Balanced Direct-Albedo Remaster Design (per Terrain-remaster-plan.md):
1. All physical surface regions render directly from crisp 1024x1024 seamless PBR masters
   (ZERO 1998 blurry stock paint smears underneath).
2. Automatically uses bespoke masters from assets\\mud_masters\\ (mud_sludge.jpg, mud_litter.jpg,
   mud_stone.jpg) when present, with clean calibrated fallback to archived PBR masters so the palette is
   immediately playable and trivially re-synthesizable if bespoke masters are dropped in later.
3. Preserves exact physical material boundaries and iconic Tribes Mud world landmarks:
   - D: Damp smooth olive-brown marsh earth / wet mudflat (SoftEarth, fType=13)
   - G: Damp gravelly olive-grey mud & packed wet stony earth (PackedEarth, fType=14)
   - L: Wet swamp earth scattered with rust-orange fallen pine needles & marsh litter (SoftEarth, fType=13)
   - S: Thick churned clumpy wet bog sludge & sticky swamp mud (Mud, fType=11)
   - T: Weathered wet grey-brown marsh siltstone / flat damp rock (Stone, fType=12)
"""

import hashlib
import io
import os
import re
import zipfile
import numpy as np
from PIL import Image, ImageDraw, ImageFilter


ALL_KEYS = (
    "mud_flat",
    "mud_gravel",
    "mud_litter",
    "mud_sludge",
    "mud_stone",
)

LETTER_TO_KEY = {
    "D": "mud_flat",
    "G": "mud_gravel",
    "L": "mud_litter",
    "S": "mud_sludge",
    "T": "mud_stone",
}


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
    h_mid = gaussian_blur_periodic(h_01, 2.6)
    gx_f, gy_f = sobel_periodic(h_fine)
    gx_m, gy_m = sobel_periodic(h_mid)

    profiles = {
        # (fine_w, mid_w, nrm_gain, rough_base, rough_var, ao_strength)
        # Note: wet bog sludge (mud_sludge) gets noticeably lower roughness (0.50) for authentic wet marsh sheen!
        "mud_flat":   (0.45, 0.55, 2.5, 0.68, 0.10, 0.16),
        "mud_gravel": (0.58, 0.42, 3.6, 0.76, 0.10, 0.20),
        "mud_litter": (0.66, 0.34, 3.8, 0.80, 0.10, 0.22),
        "mud_sludge": (0.44, 0.56, 4.6, 0.48, 0.12, 0.26),
        "mud_stone":  (0.56, 0.44, 3.4, 0.72, 0.10, 0.20),
    }
    fw, mw, gain, r_base, r_var, ao_str = profiles[mat_key]
    gx = (gx_f * fw + gx_m * mw) * gain
    gy = (gy_f * fw + gy_m * mw) * gain

    inv_len = 1.0 / np.sqrt(gx * gx + gy * gy + 1.0)
    nx = -gx * inv_len
    ny = -gy * inv_len

    rough = np.clip(r_base - (h_01 - 0.5) * r_var * 2.0, 0.28, 0.96)

    h_local = gaussian_blur_periodic(h_01, 6.0)
    cavity = np.clip((h_01 - h_local) * 2.5, -1.0, 0.5)
    ao = np.clip(1.0 + cavity * ao_str, 0.68, 1.0)
    ao = np.clip(ao * (0.94 / max(float(ao.mean()), 0.5)), 0.68, 1.0)

    return {"nx": nx, "ny": ny, "rough": rough, "ao": ao}


def color_calibrate_master(master: np.ndarray, target_mean_rgb: np.ndarray, target_std_scale: float = 1.0) -> np.ndarray:
    m_mean = master.mean(axis=(0, 1))
    gain = target_mean_rgb / np.maximum(m_mean, 1e-4)
    cal = master * gain[None, None, :]
    if abs(target_std_scale - 1.0) > 1e-3:
        c_mean = cal.mean(axis=(0, 1), keepdims=True)
        cal = c_mean + (cal - c_mean) * target_std_scale
    return np.clip(cal, 0.01, 0.99)


def parse_mud_corners(stem: str) -> str:
    m = re.match(r'^m([dglst]{4})\d*$', stem.lower())
    if not m:
        raise ValueError(f"Unrecognized Mud tile stem: {stem}")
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
    has_bespoke_litter: bool,
    has_bespoke_sludge: bool,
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

    sludge_h = norm_height(rolled_m["mud_sludge"])
    litter_h = norm_height(rolled_m["mud_litter"])
    gravel_h = norm_height(rolled_m["mud_gravel"])

    corners = parse_mud_corners(stem)
    unique_letters = sorted(set(corners))
    zeros = np.zeros((out_size, out_size), dtype=np.float32)
    ones = np.ones((out_size, out_size), dtype=np.float32)

    s_clean = gaussian_blur_edge(s_up, 2.0)
    r_s, g_s, b_s = s_clean[:, :, 0], s_clean[:, :, 1], s_clean[:, :, 2]
    lum_s = 0.299 * r_s + 0.587 * g_s + 0.114 * b_s
    rg_s = r_s - g_s
    gb_s = g_s - b_s

    lum_hi = 0.299 * s_up[:, :, 0] + 0.587 * s_up[:, :, 1] + 0.114 * s_up[:, :, 2]
    loc_mean = gaussian_blur_edge(lum_hi, 7.0)
    loc_var = gaussian_blur_edge(np.clip((lum_hi - loc_mean) ** 2 * 16.0, 0.0, 1.0), 7.0)
    loc_std = np.sqrt(np.maximum(loc_var, 0.0)) * 0.25

    # Exact stock mud.dml feature prototypes: (lum, r-g, g-b, local_std)
    # Note: Mud's 5 base surfaces are close in average RGB, separated cleanly by (r-g, g-b, local_std) + corners!
    proto = {
        "D": (0.351, 0.078, 0.152, 0.028),  # smooth olive-brown mudflat
        "G": (0.337, 0.062, 0.119, 0.032),  # damp gravelly grey-olive earth
        "L": (0.332, 0.113, 0.154, 0.056),  # rust-orange needle/leaf litter on mud (high r-g & high std!)
        "S": (0.356, 0.071, 0.162, 0.062),  # clumpy churned wet bog mud (highest std & high g-b!)
        "T": (0.343, 0.054, 0.099, 0.039),  # damp grey-brown flat siltstone (lowest g-b / most neutral!)
    }

    w_by_letter = {ch: zeros.copy() for ch in "DGLST"}
    if len(unique_letters) == 1:
        w_by_letter[unique_letters[0]] = ones.copy()
    else:
        breakup = (sludge_h * 0.45 + gravel_h * 0.35 + litter_h * 0.20 - 0.5)
        u_lin = np.linspace(0.0, 1.0, out_size, dtype=np.float32)[None, :]
        v_lin = np.linspace(0.0, 1.0, out_size, dtype=np.float32)[:, None]
        edge_dist = np.minimum(np.minimum(u_lin, 1.0 - u_lin), np.minimum(v_lin, 1.0 - v_lin))
        border_pin = 1.0 - smoothstep(0.01, 0.08, edge_dist)

        scores = {}
        priors = {}
        for ch in unique_letters:
            p_lum, p_rg, p_gb, p_std = proto[ch]
            d2 = (
                ((lum_s - p_lum) / 0.055) ** 2
                + ((rg_s - p_rg) / 0.024) ** 2
                + ((gb_s - p_gb) / 0.028) ** 2
                + ((loc_std - p_std) / 0.024) ** 2
            )
            scores[ch] = np.exp(-0.5 * d2)
            priors[ch] = corner_bilinear_mask(corners, ch, out_size)

        p_sum = sum(priors.values()) + 1e-4
        s_sum = sum(scores.values()) + 1e-4
        raw_w = {}
        for ch in unique_letters:
            p_norm = priors[ch] / p_sum
            c_norm = scores[ch] / s_sum
            # Mud's 5 materials share close tones, so anchor strongly to verified corner prior + feature shape
            prior_w = 0.52 + 0.36 * border_pin
            comb = prior_w * p_norm + (1.0 - prior_w) * c_norm
            band = 4.0 * comb * (1.0 - comb)
            mod = comb + breakup * 0.16 * band * (1.0 - border_pin * 0.75)
            raw_w[ch] = gaussian_blur_mask(np.clip(mod, 0.0, 1.0), 1.8)

        w_sum = sum(raw_w.values()) + 1e-4
        for ch in unique_letters:
            w_by_letter[ch] = raw_w[ch] / w_sum

    s_broad = gaussian_blur_edge(s_up, 12.0)
    s_broad_lum = 0.299 * s_broad[:, :, 0] + 0.587 * s_broad[:, :, 1] + 0.114 * s_broad[:, :, 2]

    def mod_m(key: str, mask: np.ndarray, gain: float, dref: float) -> np.ndarray:
        ref = float(s_broad_lum[mask > 0.45].mean()) if (mask > 0.45).any() else dref
        rel = np.clip(s_broad_lum / max(ref, 0.16), 0.78, 1.22)
        return np.clip(rolled_m[key] * (1.0 + (rel - 1.0) * gain)[:, :, None], 0.01, 0.99)

    c_d = mod_m("mud_flat", w_by_letter["D"], 0.24, 0.35)
    c_g = mod_m("mud_gravel", w_by_letter["G"], 0.24, 0.34)
    c_t = mod_m("mud_stone", w_by_letter["T"], 0.26, 0.34)

    # L (marsh pine-needle / autumn litter on damp mud)
    c_l = mod_m("mud_litter", w_by_letter["L"], 0.24, 0.33)
    if not has_bespoke_litter and float(w_by_letter["L"].max()) > 0.01:
        # Accentuate crisp rust-orange litter clusters matching stock mllll*'s warm flecks (r-g > 0.10)
        rust_score = (rg_s - 0.088) * 14.0 + (litter_h - 0.5) * 0.75
        w_rust = gaussian_blur_mask(smoothstep(0.05, 0.78, rust_score), 0.90)
        rust_col = np.array([154.0, 82.0, 34.0], dtype=np.float32) / 255.0
        litter_grain = np.clip(0.75 + 0.50 * litter_h, 0.65, 1.25)[:, :, None]
        c_l = np.clip(c_l * (1.0 - w_rust[:, :, None] * 0.65) + (rust_col[None, None, :] * litter_grain) * (w_rust[:, :, None] * 0.65), 0.01, 0.99)

    # S (clumpy churned wet bog sludge, fType=11 Mud)
    c_s = mod_m("mud_sludge", w_by_letter["S"], 0.28, 0.36)
    sludge_crevice = zeros.copy()
    if not has_bespoke_sludge and float(w_by_letter["S"].max()) > 0.01:
        # Carve stock's bold dark wet bog crevices cleanly into the high-res mud clods
        crev_raw = smoothstep(0.032, 0.12, loc_mean - lum_hi)
        sludge_crevice = gaussian_blur_mask(crev_raw, 1.0) * w_by_letter["S"]
        c_s = np.clip(c_s * (1.0 - sludge_crevice[:, :, None] * 0.36), 0.01, 0.99)

    out = np.clip(
        w_by_letter["D"][:, :, None] * c_d
        + w_by_letter["G"][:, :, None] * c_g
        + w_by_letter["L"][:, :, None] * c_l
        + w_by_letter["S"][:, :, None] * c_s
        + w_by_letter["T"][:, :, None] * c_t,
        0.0,
        1.0,
    )
    albedo_im = Image.fromarray((out * 255.0 + 0.5).astype(np.uint8), mode="RGB")

    nx = sum(w_by_letter[ch] * rolled_surf[LETTER_TO_KEY[ch]]["nx"] for ch in "DGLST")
    ny = sum(w_by_letter[ch] * rolled_surf[LETTER_TO_KEY[ch]]["ny"] for ch in "DGLST")
    rough = sum(w_by_letter[ch] * rolled_surf[LETTER_TO_KEY[ch]]["rough"] for ch in "DGLST")
    ao = sum(w_by_letter[ch] * rolled_surf[LETTER_TO_KEY[ch]]["ao"] for ch in "DGLST")

    # Deepen wet bog sludge crevices in normal/roughness/AO for glossy sticky mud look
    if float(sludge_crevice.max()) > 0.05:
        sgx, sgy = sobel_edge(gaussian_blur_mask(sludge_crevice, 1.2))
        nx = nx + sgx * 1.45
        ny = ny + sgy * 1.45
        rough = np.clip(rough - sludge_crevice * 0.14, 0.28, 0.96)
        ao = np.clip(ao * (1.0 - sludge_crevice * 0.22), 0.62, 1.0)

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


def load_mud_dml_stems(terrain_zip_path: str) -> list[str]:
    with zipfile.ZipFile(terrain_zip_path, "r") as zf:
        raw = zf.read("mud.dml")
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
    mud_dir = os.path.join(assets_dir, "mud_masters")
    out_dir = r"C:\realstocktribe\plugins\TangerineTrees\textures"
    scratch_dir = r"C:\Users\c\.gemini\antigravity\brain\e3fea66e-5ae4-4ffe-b547-adde3e6bb9e6\scratch"
    os.makedirs(out_dir, exist_ok=True)
    os.makedirs(scratch_dir, exist_ok=True)

    mud_ter_zip = r"C:\realstocktribe\base\mudTerrain.zip"
    mud_dml_zip = r"C:\realstocktribe\base\mudDML.zip"

    bespoke_litter = os.path.join(mud_dir, "mud_litter.jpg")
    bespoke_sludge = os.path.join(mud_dir, "mud_sludge.jpg")
    bespoke_stone = os.path.join(mud_dir, "mud_stone.jpg")
    has_bespoke_litter = os.path.isfile(bespoke_litter)
    has_bespoke_sludge = os.path.isfile(bespoke_sludge)
    has_bespoke_stone = os.path.isfile(bespoke_stone)

    master_files = {
        "mud_flat":   os.path.join(assets_dir, "lush_masters",   "mud.jpg"),
        "mud_gravel": os.path.join(assets_dir, "desert_masters", "desert_scree.jpg"),
        "mud_litter": bespoke_litter if has_bespoke_litter else os.path.join(assets_dir, "lush_masters", "grass.jpg"),
        "mud_sludge": bespoke_sludge if has_bespoke_sludge else os.path.join(assets_dir, "lush_masters", "hardpan.jpg"),
        "mud_stone":  bespoke_stone if has_bespoke_stone else os.path.join(assets_dir, "desert_masters", "desert_concrete.jpg"),
    }

    print(f"Loading 5 Mud PBR masters (bespoke litter={has_bespoke_litter}, sludge={has_bespoke_sludge}, stone={has_bespoke_stone})...")
    masters_raw = {}
    for k, path in master_files.items():
        arr = np.asarray(Image.open(path).convert("RGB"), dtype=np.float32) / 255.0
        masters_raw[k] = make_seamless_master(arr, target_size=512, blend_frac=0.14)

    targets = {
        "mud_flat":   (np.array([107.0, 88.0, 49.0], dtype=np.float32) / 255.0, 1.02),  # mdddd*
        "mud_gravel": (np.array([100.0, 84.0, 54.0], dtype=np.float32) / 255.0, 1.06),  # mgggg*
        "mud_litter": (np.array([108.0, 80.0, 41.0], dtype=np.float32) / 255.0, 0.92 if has_bespoke_litter else 1.15),  # mllll*
        "mud_sludge": (np.array([110.0, 92.0, 49.0], dtype=np.float32) / 255.0, 0.88 if has_bespoke_sludge else 0.96),  # mssss*
        "mud_stone":  (np.array([100.0, 86.0, 61.0], dtype=np.float32) / 255.0, 1.28 if has_bespoke_stone else 0.96),   # mtttt*
    }
    masters_cal = {}
    surf_maps = {}
    for k in ALL_KEYS:
        tgt_rgb, std_s = targets[k]
        masters_cal[k] = color_calibrate_master(masters_raw[k], tgt_rgb, target_std_scale=std_s)
        surf_maps[k] = build_master_surface_maps(masters_cal[k], k)
        m = masters_cal[k].mean(axis=(0, 1)) * 255.0
        print(f"  {k:14s} calibrated mean=({m[0]:5.1f},{m[1]:5.1f},{m[2]:5.1f})")

    stems = load_mud_dml_stems(mud_ter_zip)
    print(f"\nSynthesizing ALL {len(stems)} unique mud.dml tiles (512x512 albedo + _nrm.png)...")

    compare_stems = [
        "mdddd1", "mgggg1", "mllll1", "mssss1", "mtttt1",
        "mddgg", "mddll", "mddss", "mddtt",
        "mggll", "mggss", "mggtt",
        "mlsss", "mlttt", "msstt",
        "mdgll", "mdgss", "mdgtt", "mdlss", "mdltt", "mdstt", "mglss", "mgstt", "msltt",
    ]
    compare_cache = {}
    stitch_stems = [
        "mdddd1", "mddll", "mllll1",
        "mdddd2", "mddss", "mssss1",
        "mssss2", "msstt", "mtttt1",
    ]
    stitch_cache = {}

    with zipfile.ZipFile(mud_dml_zip, "r") as zf:
        png_map = {
            os.path.splitext(os.path.basename(n))[0].lower(): n
            for n in zf.namelist()
            if n.lower().endswith(".png")
        }
        for idx, stem in enumerate(stems, 1):
            stock_im = Image.open(io.BytesIO(zf.read(png_map[stem]))).convert("RGB")
            albedo_im, nrm_im, info = synthesize_tile(
                stock_im, stem, masters_cal, surf_maps,
                has_bespoke_litter=has_bespoke_litter,
                has_bespoke_sludge=has_bespoke_sludge,
                out_size=512,
            )
            albedo_im.save(os.path.join(out_dir, f"{stem}.png"), optimize=False)
            nrm_im.save(os.path.join(out_dir, f"{stem}_nrm.png"), optimize=False)

            if stem in compare_stems:
                compare_cache[stem] = (stock_im, albedo_im, nrm_im)
            if stem in stitch_stems:
                stitch_cache[stem] = albedo_im
            if idx % 25 == 0 or idx == len(stems):
                print(f"  [{idx:3d}/{len(stems)}] {stem:10s} {info}")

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
    cmp_path = os.path.join(scratch_dir, "mud_compare.png")
    sheet.save(cmp_path)

    chains = [
        ("D | D->L (rot90) | L", [("mdddd1", 0), ("mddll", 90), ("mllll1", 0)]),
        ("D | D->S (rot90) | S", [("mdddd2", 0), ("mddss", 90), ("mssss1", 0)]),
        ("S | S->T (rot90) | T", [("mssss2", 0), ("msstt", 90), ("mtttt1", 0)]),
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
    st_path = os.path.join(scratch_dir, "mud_stitch.png")
    st_sheet.save(st_path)
    print(f"Saved {cmp_path} and {st_path}")
    print(f"Done! Wrote {len(stems) * 2} Mud PNGs to {out_dir}")


if __name__ == "__main__":
    main()
