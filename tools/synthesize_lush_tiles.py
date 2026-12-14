"""
Synthesize stock-anchored 512x512 remastered DangerousCrossing (Lush) terrain tiles
PLUS matched 512x512 Normal/Roughness/Micro-AO maps (<stem>_nrm.png) and 4 seamless
world-space micro-detail textures (detail/detail_{grass,sand,path,concrete}.png).

Balanced Direct-Albedo Remaster Design (per Terrain-remaster-plan.md):
1. All physical surface regions render directly from crisp generated high-res seamless
   albedo masters (ZERO 1998 blurry stock paint smears underneath).
2. Inside lCCCC* grass tiles (and grass areas of transitions), preserves the EXACT worn
   meadow-earth patches (~22-26%) using a crisp darker loamy soil albedo (rich earthy brown,
   clearly darker than bright tan Sand and less red than terracotta Dirt Paths), with
   individual grass blades overlapping the worn soil edge.
3. All real material transitions (lCCFF, lFCCC, lCFFF, lNNNN*, lPath*, lGGCC*) stay 100%
   locked to stock tile boundaries and seamless across all 8 Tribes orientations/flips.
"""

import os
import hashlib
import numpy as np
from PIL import Image, ImageFilter, ImageDraw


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
    ao = np.clip(ao * (0.95 / max(float(ao.mean()), 0.5)), 0.70, 1.0)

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
    s = stem.lower()
    if s.startswith("lcccc"):
        return {"grass", "loam"}
    if s.startswith("lffff"):
        return {"sand"}
    if s in ("lpath5", "lpath5a", "lpath5b"):
        return {"path"}
    if s == "lgggg":
        return {"concrete"}
    if s.startswith("lpath"):
        return {"grass", "loam", "path"}
    if s.startswith("lg"):
        return {"grass", "loam", "concrete"}
    # lNNNN* and all C/N/F transitions (grass + worn loam + bright dry sand)
    return {"grass", "loam", "sand"}


def color_calibrate_master(master: np.ndarray, target_mean_rgb: np.ndarray, target_std_scale: float = 1.0) -> np.ndarray:
    m_mean = master.mean(axis=(0, 1))
    gain = target_mean_rgb / np.maximum(m_mean, 1e-4)
    cal = master * gain[None, None, :]
    if abs(target_std_scale - 1.0) > 1e-3:
        c_mean = cal.mean(axis=(0, 1), keepdims=True)
        cal = c_mean + (cal - c_mean) * target_std_scale
    return np.clip(cal, 0.01, 0.99)


def compute_material_weights(stock_rgb: np.ndarray, allowed: set, grass_height: np.ndarray) -> dict:
    """
    Compute crisp blade-height-modulated weights across {grass, loam, sand, path, concrete}.
    - On lCCCC*, restores the exact ~22-26% worn meadow-earth patches using crisp `loam`.
    - On C/N/F transitions, distinguishes deeper worn meadow loam from bright dry `sand`
      while keeping exact stock boundaries.
    - On lPath*, keeps terracotta `path` on the main trail and crisp `loam` on worn pasture
      patches beside the trail so lPath* joins lCCCC* seamlessly!
    """
    h, w, _ = stock_rgb.shape
    zeros = np.zeros((h, w), dtype=np.float32)
    ones = np.ones((h, w), dtype=np.float32)
    all_keys = ("grass", "loam", "sand", "path", "concrete")

    if len(allowed) == 1:
        only = next(iter(allowed))
        return {k: (ones if k == only else zeros) for k in all_keys}

    s_clean = gaussian_blur_edge(stock_rgb, 2.2)
    r = s_clean[:, :, 0]
    g = s_clean[:, :, 1]
    b = s_clean[:, :, 2]
    lum = 0.299 * r + 0.587 * g + 0.114 * b
    h_mod = (grass_height - 0.5) * 0.18

    # Shared worn-soil detector matching stock lCCCC* (~23-26% worn meadow loam)
    bare_score = (r - g) * 2.8 + (b - 0.24) * 0.85

    if allowed == {"grass", "loam"}:
        w_loam = smoothstep(0.11, 0.30, bare_score - h_mod)
        w_loam = gaussian_blur_mask(w_loam, 0.8)
        return {"grass": 1.0 - w_loam, "loam": w_loam, "sand": zeros, "path": zeros, "concrete": zeros}

    if allowed == {"grass", "loam", "sand"}:
        # Total bare soil (loam + sand) matches stock lCCCC* edges seamlessly
        w_bare = smoothstep(0.11, 0.30, bare_score - h_mod)
        w_bare = gaussian_blur_mask(w_bare, 0.8)
        # Distinguish broad bright dry Sand (lFFFF / F-corners, high R+B + broad patch support)
        # from smaller darker worn meadow loam spots inside the grass zone!
        s_broad = gaussian_blur_edge(stock_rgb, 10.0)
        br, bg, bb = s_broad[:, :, 0], s_broad[:, :, 1], s_broad[:, :, 2]
        broad_sand = (br - bg) * 3.0 + (bb - 0.28) * 1.1
        local_sand = (r - g) * 2.4 + (b - 0.34) * 1.3 + (lum - 0.52) * 0.8
        sand_vs_loam = smoothstep(0.14, 0.34, broad_sand * 0.65 + local_sand * 0.35)
        sand_vs_loam = gaussian_blur_mask(sand_vs_loam, 1.2)
        w_sand = w_bare * sand_vs_loam
        w_loam = w_bare * (1.0 - sand_vs_loam)
        w_grass = 1.0 - w_bare
        return {"grass": w_grass, "loam": w_loam, "sand": w_sand, "path": zeros, "concrete": zeros}

    if allowed == {"grass", "loam", "path"}:
        w_bare = smoothstep(0.11, 0.30, bare_score - h_mod)
        w_bare = gaussian_blur_mask(w_bare, 0.8)
        # Strong terracotta trail signal + broad trail support separates the main dirt trail from pasture loam
        path_score = (r - g) * 3.2 + (r - b) * 0.45 - 0.14
        w_path_raw = smoothstep(0.28, 0.48, path_score - h_mod)
        w_path_s = gaussian_blur_mask(w_path_raw, 4.0)
        path_vs_loam = smoothstep(0.22, 0.56, w_path_raw * 0.55 + w_path_s * 0.45)
        w_path = w_bare * path_vs_loam
        w_loam = w_bare * (1.0 - path_vs_loam)
        w_grass = 1.0 - w_bare
        return {"grass": w_grass, "loam": w_loam, "sand": zeros, "path": w_path, "concrete": zeros}

    if allowed == {"grass", "loam", "concrete"}:
        chroma = np.maximum(np.maximum(r, g), b) - np.minimum(np.minimum(r, g), b)
        w_conc = 1.0 - smoothstep(0.055, 0.135, chroma + h_mod * 0.5)
        w_conc = gaussian_blur_mask(w_conc, 0.8)
        w_loam = (1.0 - w_conc) * gaussian_blur_mask(smoothstep(0.11, 0.30, bare_score - h_mod), 0.8)
        w_grass = np.clip(1.0 - w_conc - w_loam, 0.0, 1.0)
        return {"grass": w_grass, "loam": w_loam, "sand": zeros, "path": zeros, "concrete": w_conc}

    return {k: (ones if k == "grass" else zeros) for k in all_keys}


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

    all_keys = ("grass", "loam", "sand", "path", "concrete")
    rolled_m = {}
    rolled_surf = {}
    for k in all_keys:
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

    allowed = tile_family_materials(stem)
    weights = compute_material_weights(s_up, allowed, g_h)

    # Subtle broad luminance modulation so macro shade patterns stay organic with zero border step
    s_macro_broad = gaussian_blur_edge(s_up, 18.0)
    s_broad_lum = (
        0.299 * s_macro_broad[:, :, 0]
        + 0.587 * s_macro_broad[:, :, 1]
        + 0.114 * s_macro_broad[:, :, 2]
    )
    lum_rel = np.clip(s_broad_lum / max(float(s_broad_lum.mean()), 0.12), 0.80, 1.20)

    c_grass = rolled_m["grass"] * (1.0 + (lum_rel - 1.0) * 0.25)[:, :, None]
    c_loam  = rolled_m["loam"]  * (1.0 + (lum_rel - 1.0) * 0.28)[:, :, None]
    c_sand  = rolled_m["sand"]  * (1.0 + (lum_rel - 1.0) * 0.28)[:, :, None]
    c_conc  = rolled_m["concrete"] * (1.0 + (lum_rel - 1.0) * 0.25)[:, :, None]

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
        + weights["concrete"][:, :, None] * c_conc,
        0.0,
        1.0,
    )
    albedo_im = Image.fromarray((out * 255.0 + 0.5).astype(np.uint8), mode="RGB")

    nx = sum(weights[k] * rolled_surf[k]["nx"] for k in all_keys)
    ny = sum(weights[k] * rolled_surf[k]["ny"] for k in all_keys)
    rough = sum(weights[k] * rolled_surf[k]["rough"] for k in all_keys)
    ao = sum(weights[k] * rolled_surf[k]["ao"] for k in all_keys)

    # Crisp turf-edge micro-lip wherever grass meets worn loam, sand, dirt path, or concrete!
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
    return albedo_im, nrm_im, {"grass": float(weights["grass"].mean()), "loam": float(weights["loam"].mean())}


def main():
    brain_dir = r"C:\Users\c\.gemini\antigravity\brain\66f0d510-0d5e-4060-9751-8112515f3945"
    stock_dir = os.path.join(brain_dir, "scratch", "stock_dx_tiles")
    tex_dir = r"C:\realstocktribe\plugins\TangerineTrees\textures"
    det_dir = r"C:\realstocktribe\plugins\TangerineTrees\detail"
    os.makedirs(tex_dir, exist_ok=True)
    os.makedirs(det_dir, exist_ok=True)

    master_paths = {
        "grass": os.path.join(brain_dir, "lush_meadow_grass_albedo_1797262333038.jpg"),
        "sand": os.path.join(brain_dir, "sandy_earth_albedo_tile_1797262329712.jpg"),
        "path": os.path.join(brain_dir, "terracotta_dirt_trail_albedo_1797262358048.jpg"),
        "concrete": os.path.join(brain_dir, "concrete_albedo_tileable_1797262327899.jpg"),
    }

    # Archetype palettes:
    # - grass: lush classic meadow green (92, 100, 41)
    # - loam : rich earthy worn meadow soil (136, 108, 78) — clearly darker than bright Sand & less red than Path!
    # - sand : bright warm dry buff sand (182, 138, 114)
    # - path : compacted reddish terracotta dirt trail (182, 121, 87)
    # - concrete: neutral medium gray (133, 133, 133)
    target_means = {
        "grass":    np.array([ 92.0, 100.0,  41.0], dtype=np.float32) / 255.0,
        "loam":     np.array([136.0, 108.0,  78.0], dtype=np.float32) / 255.0,
        "sand":     np.array([181.9, 137.9, 113.9], dtype=np.float32) / 255.0,
        "path":     np.array([181.6, 120.7,  86.6], dtype=np.float32) / 255.0,
        "concrete": np.array([133.3, 133.3, 132.7], dtype=np.float32) / 255.0,
    }
    std_scales = {"grass": 1.05, "loam": 1.20, "sand": 1.25, "path": 1.22, "concrete": 1.10}

    print("Building calibrated seamless masters (grass, loam, sand, path, concrete)...")
    raw_seamless = {}
    for k, p in master_paths.items():
        raw = np.asarray(Image.open(p).convert("RGB"), dtype=np.float32) / 255.0
        raw_seamless[k] = make_seamless_master(raw, target_size=512, blend_frac=0.14)
    # Loam combines fine sand pebbles + compacted dirt cracks (shifted so it never correlates with sand/path!)
    raw_seamless["loam"] = (
        0.55 * np.roll(np.roll(raw_seamless["path"], 173, axis=0), 241, axis=1)
        + 0.45 * np.roll(np.roll(raw_seamless["sand"], 311, axis=0), 97, axis=1)
    )

    masters_cal, surf_maps = {}, {}
    for k in ("grass", "loam", "sand", "path", "concrete"):
        cal = color_calibrate_master(raw_seamless[k], target_means[k], std_scales[k])
        masters_cal[k] = cal
        surf_maps[k] = build_master_surface_maps(cal, k)
        if k in ("grass", "sand", "path", "concrete"):
            det_im = Image.fromarray((surf_maps[k]["detail_rgba"] * 255.0 + 0.5).astype(np.uint8), mode="RGBA")
            det_im.save(os.path.join(det_dir, f"detail_{k}.png"), optimize=True)
        cm = cal.mean(axis=(0, 1)) * 255.0
        print(f"  {k:10s}: mean=({cm[0]:5.1f},{cm[1]:5.1f},{cm[2]:5.1f}) rough={surf_maps[k]['rough'].mean():.2f}")

    stock_files = sorted(f for f in os.listdir(stock_dir) if f.lower().endswith(".png"))
    print(f"Synthesizing {len(stock_files)} balanced direct-albedo + normal pairs -> {tex_dir}")
    results = {}
    for fn in stock_files:
        stem = os.path.splitext(fn)[0]
        stock_im = Image.open(os.path.join(stock_dir, fn)).convert("RGB")
        albedo_im, nrm_im, info = synthesize_tile(stock_im, stem, masters_cal, surf_maps, out_size=512)
        albedo_im.save(os.path.join(tex_dir, stem + ".png"), optimize=True)
        nrm_im.save(os.path.join(tex_dir, stem + "_nrm.png"), optimize=True)
        results[stem] = (stock_im, albedo_im, info)

    # Save side-by-side comparison sheet + 3-tile stitch check
    sample_stems = ["lCCCC", "lCCCC1", "lCCFF", "lFFFF", "lNNNN", "lPathCURVE", "lGGCC", "lGGGG"]
    tw = 256
    pad = 10
    comp = Image.new("RGB", (tw * 2 + pad * 3, len(sample_stems) * (tw + 24) + pad), (20, 20, 24))
    draw = ImageDraw.Draw(comp)
    for i, st in enumerate(sample_stems):
        s_im, r_im, info = results[st]
        y0 = pad + i * (tw + 24)
        comp.paste(s_im.resize((tw, tw), Image.Resampling.BILINEAR), (pad, y0))
        comp.paste(r_im.resize((tw, tw), Image.Resampling.LANCZOS), (tw + pad * 2, y0))
        draw.text((pad, y0 + tw + 4), f"{st} STOCK (128)", fill=(210, 210, 210))
        draw.text((tw + pad * 2, y0 + tw + 4), f"{st} BALANCED (g={info['grass']*100:.0f}% loam={info['loam']*100:.0f}%)", fill=(150, 245, 165))
    comp.save(os.path.join(brain_dir, "dx_balanced_tiles.png"))

    stitch_tiles = ["lCCCC", "lCCFF", "lFFFF"]
    stitch = Image.new("RGB", (tw * 3, tw * 2 + 40), (20, 20, 24))
    sdraw = ImageDraw.Draw(stitch)
    for col, st in enumerate(stitch_tiles):
        s_im, r_im, _ = results[st]
        stitch.paste(s_im.resize((tw, tw), Image.Resampling.BILINEAR), (col * tw, 20))
        stitch.paste(r_im.resize((tw, tw), Image.Resampling.LANCZOS), (col * tw, tw + 40))
    sdraw.text((8, 4), "STOCK 128x128: lCCCC -> lCCFF -> lFFFF", fill=(230, 230, 230))
    sdraw.text((8, tw + 24), "BALANCED DIRECT-ALBEDO 512x512: lCCCC -> lCCFF -> lFFFF", fill=(150, 245, 165))
    stitch.save(os.path.join(brain_dir, "dx_balanced_stitch.png"))
    print("Done! Saved dx_balanced_tiles.png and dx_balanced_stitch.png")


if __name__ == "__main__":
    main()
