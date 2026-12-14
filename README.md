# TangerineTrees

OpenGL terrain inspection and remaster plugin for Starsiege: Tribes 1.40 (AfterHope 1.41 `Tribes.exe`, OpenGL only). Companion project to [MarmaladeSkies](https://github.com/shadoh420/MarmaladeSkies).

## Goals & constraints

1. **Preserve material identity and placement.** Grass stays grass, dirt stays dirt, sand stays sand, and paths stay recognizable so gameplay properties (such as grenade bounce) remain predictable at speed.
2. **Keep classic-map geometry unchanged.** Reuses 100% of Tribes 1.40's live `TerrainRenderState` (`*0x00753d1c`) geomorphed vertices, edge subdivision tree, haze values, and terrain transform (`SimTerrain::RenderImage + 0xc4`).
3. **Instant return to stock.** Starts in `Mode 0` (untouched stock renderer) and returns immediately when disabled.

## Current status (`v0.2.0-remaster-base`)

- **Step 1 (Diagnostic & Stock Inspection) — Verified live on `DangerousCrossing`:**
  - Confirmed pixel-exact silhouette/grid/haze alignment (`0.054 ms` pass time) alongside `MarmaladeSkies 0.5.1`.
  - Documented live `DangerousCrossing` material usage (`42 / 184` `lush.dml` entries across 4 physical types: `SoftEarth`, `Sand`, `PackedEarth`, `Concrete`) and stock visual-vs-physical transition quirks (`lPath*` 8×8 m `PackedEarth` swath, `lNNFF` `PackedEarth`, `lCCFF` `SoftEarth`, `lCNFF` `Sand`).
- **Milestone 2A (GPU `GL_TEXTURE_2D_ARRAY` Remaster Pipeline, `Mode 5`) — Built & live-loaded:**
  - Uploads Tribes 1.40's live `TS::MaterialList` bitmaps (`128×128 × 184` slices) + optional hi-res PNG overrides from `plugins\TangerineTrees\textures\<stem>.png` (decoded via Windows WIC) into a single `GL_TEXTURE_2D_ARRAY` with `GL_LINEAR_MIPMAP_LINEAR`, `GL_CLAMP_TO_EDGE`, configurable anisotropic filtering (`1x..16x`), and continuous oriented `textureGrad` (all 8 `flags & 7` orientations verified against `0x00576a40`).
  - Uploads Tribes' live `256×256` `RGB444` baked lightmap (`TerrainBlock + 0x0c`, decoded identically to `0x00426720` with `| 0x0f`) and modulates in display RGB with exact `(grid + 0.5) / 256.0` UVs.
  - Live-tested on `DangerousCrossing` (`0.061 ms` at `16x` anisotropy) and verified in hidden OpenGL smoke tests (`0/255` RGB error on Mode 5 `albedo × lightmap` readback).
  - **Next step:** Capture matched-camera Mode 0 vs. Mode 5 (`aniso=1x` vs `16x`) screenshots on `DangerousCrossing` for visual parity sign-off, then start Milestone 2B (remastering the first adjacent DangerousCrossing material set: `lCCCC*`, `lNNNN*`, `lFFFF*`, `lPath*`, and transitions `lCCFF`, `lFCCC`, `lCFFF`).

## Build & test

Run from a Visual Studio C++ x86 environment (or directly via `build.cmd`, which locates VS automatically):

```cmd
build.cmd check   :: builds Release\TangerineTrees.dll and runs hidden OpenGL smoke tests
build.cmd         :: builds TangerineTrees.dll
```

Copy `TangerineTrees.dll` to your Tribes `plugins\` folder. Optional remastered terrain PNGs go in `plugins\TangerineTrees\textures\<stem>.png` (e.g. `lcccc.png`, `lffff.png`, `lpath1.png`) and can be reloaded live with `TangerineTrees::Reload();`.

## Console commands

| Command | Effect |
|---|---|
| `TangerineTrees::Mode(0..5);` | `0` = Stock, `1` = Physical Material, `2` = Grenade Elasticity, `3` = LOD Tier, `4` = Orientation & Transitions, `5` = Remaster |
| `TangerineTrees::Enable();` / `Disable();` / `Toggle();` | Toggle active mode vs. untouched Stock (`0`) |
| `TangerineTrees::NextMode();` | Cycle through modes `0..5` |
| `TangerineTrees::SetAlpha(0..1);` | Diagnostic overlay opacity (default `0.55`; Mode 5 is always opaque) |
| `TangerineTrees::SetGrid(0\|1);` | Toggle anti-aliased 8 m physical square grid in diagnostic modes (default `1`) |
| `TangerineTrees::SetHaze(0\|1);` | Toggle Tribes distance haze matching (default `1`) |
| `TangerineTrees::SetAniso(1..16);` | Set anisotropic filtering level for Mode 5 `Texture2DArray` (default `8x`) |
| `TangerineTrees::Reload();` | Re-scan `plugins\TangerineTrees\textures\` and rebuild tile array & lightmap live |
| `TangerineTrees::DumpMaterials();` | Dump live map material usage & physics table to console and `TangerineTrees_materials.txt` |
| `TangerineTrees::Info();` | Show GL version, active mode, tile array info, triangle/LOD counts, and pass timing |

## Mode 1 color legend (Physical Material `fType`)

- **Green** — `SoftEarth` (`fType 13`, friction `1.4`, grenade elasticity `0.60`)
- **Yellow-Orange** — `Sand` (`fType 10`, friction `2.0`, grenade elasticity `0.20`)
- **Magenta** — `PackedEarth` (`fType 14`, friction `1.0`, grenade elasticity `0.90`)
- **Cyan** — `Concrete` (`fType 1`, friction `1.3`, grenade elasticity `0.80`)
- Diagonal striping flags corner-transition tiles (`lCCFF`, `lNNFF`, `lCFFF`, etc.).
