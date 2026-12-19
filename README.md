# TangerineTrees

OpenGL terrain inspection and remaster plugin for Starsiege: Tribes 1.40 (AfterHope 1.41 `Tribes.exe`, OpenGL only). Companion project to [MarmaladeSkies](https://github.com/shadoh420/MarmaladeSkies).

## Install

1. Download `TangerineTrees-v0.6.5.zip` from [Releases](https://github.com/shadoh420/TangerineTrees/releases) (or download `TangerineTrees.dll` alone to upgrade an existing install).
2. Extract `TangerineTrees.dll` and the `TangerineTrees\` folder (`textures\` and `detail\`) into your Tribes `plugins\` folder.
3. Start Tribes 1.40 in OpenGL mode — remastered terrain starts enabled automatically (`Mode 5`, `balanced` preset). Use `TangerineTrees::NextPreset();` to switch presets, `TangerineTrees::Save();` to persist, or `TangerineTrees::Disable();` to return to stock.

### In-game menu

Copy `config\Modules\TerrainPicker.acs.cs` into your Tribes `config\Modules\` folder. It needs a config with LastHope's `Core\Hud.cs`.

- `Alt+T` opens or closes the menu. Closing it saves your settings.
- Up and down choose a line; left and right change it while you watch the terrain behind it.
- Under the binds in Options you can set your own keys for **Terrain menu**, **Terrain remaster on/off** and **Next terrain preset**.

The menu shows the remaster on/off switch, the preset, picmip, saturation, shadow lift, valley shading, sky colour fog, near mist, the haze bank, anisotropy, ground detail, normal maps, lighting, slope facets and the square grid. Only one of this menu and the MarmaladeSkies sky menu is open at a time, since both use the arrow keys.

### Recommended: xLoader

Tribes 1.40 can sometimes crash while starting, most likely because the stock plugin loader (`rasadhlp.dll`) loads plugins on a second thread while the game is still running its own startup scripts. This can happen with or without TangerineTrees. Smokey's [xLoader](https://tr1bes.us/plugins/3) loads plugins on the game's own thread instead, so we recommend it. Follow its readme: it replaces `Tribes.exe` (keep a copy of yours) and needs `rasadhlp.dll` removed. Without xLoader, TangerineTrees still works; if the game crashes while starting, start it again.

## Goals & constraints

1. **Preserve material identity and placement.** Grass stays grass, dirt stays dirt, sand stays sand, and paths stay recognizable so gameplay properties (such as grenade bounce) remain predictable at speed.
2. **Keep classic-map geometry unchanged.** Reuses 100% of Tribes 1.40's live `TerrainRenderState` (`*0x00753d1c`) geomorphed vertices, edge subdivision tree, haze values, and terrain transform (`SimTerrain::RenderImage + 0xc4`).
3. **Instant return to stock.** Starts enabled in `Mode 5` (`balanced` preset) automatically, and returns immediately to untouched stock rendering whenever disabled (`Mode 0` / `TangerineTrees::Disable()`).

## Current status (`v0.6.5`)

All core terrain remaster stages (Steps 1–5) are implemented and live-verified on **DangerousCrossing** (`lush.dml`, `1280×720`, `AMD Radeon RX 7800 XT`):

- **Step 1 — Diagnostic & Stock Inspection:**
  - Verified pixel-exact silhouette/grid/haze alignment (`0.054 ms` pass time) alongside `MarmaladeSkies 0.5.1`.
  - Documented live `DangerousCrossing` material usage (`42 / 184` `lush.dml` entries across 4 physical types: `SoftEarth`, `Sand`, `PackedEarth`, `Concrete`) and stock transition behavior (`lPath*` 8×8 m `PackedEarth` swath, `lNNFF` `PackedEarth`, `lCCFF` `SoftEarth`, `lCNFF` `Sand`).
- **Step 2 — GPU `GL_TEXTURE_2D_ARRAY` Remaster Pipeline & Balanced Direct-Albedo Tiles (`Mode 5`):**
  - Verified Mode 5 stock parity at **`0.235 / 255` terrain MAE** (`99.9% <= 2/255`) with continuous oriented `textureGrad` (all 8 `flags & 7` orientations matching `0x00576a40`), `GL_CLAMP_TO_EDGE`, `1x..16x` anisotropic filtering, and exact `256×256` `RGB444` lightmap decoding (`0x00426720`, display-space modulate).
  - Synthesized **all 777 unique `512×512` classic terrain tiles (1,554 albedo + `_nrm.png` maps)** across **all 6 classic Tribes 1.40 palettes**:
    - **Lush (`lush.dml`, 146/146 tiles)** via `tools/synthesize_lush_tiles.py` — 7 calibrated seamless archetypes (`grass`, `loam`, `sand`, `path`, `concrete`, `mud`, `hardpan`) plus crisp weathered `lLogo1..10` concrete emblems (DangerousCrossing, Raindance, Broadside, Blastside, Scarabrae, HammerDown, Peekaboo, TripleThreat, etc.).
    - **Ice (`ice.dml`, 102/102 tiles)** via `tools/synthesize_ice_tiles.py` — 4 calibrated seamless archetypes (`snow_drift`, `snow_packed`, `glacial_ice`, `alpine_rock`) with translucent turquoise subsurface ice fissures and frost-dusted snow-over-scree trails (IceRidge, Snowblind, BloodRunsCold, Valhalla, ADishBestServedCold, SeekAndDestroy, etc.).
    - **Desert (`desert.dml`, 152/152 tiles)** via `tools/synthesize_desert_tiles.py` — 6 calibrated seamless archetypes (`sand_fine`, `sand_tan`, `sand_terracotta`, `desert_scree`, `desert_rock`, `desert_concrete`) with recessed expansion-joint concrete roads (`droad*`), weathered oxidized lane stripes, and wind-blown sand drifts across base pads (`dyyyy*`) (Desert_Of_Death, SandStorm, Fallen, TempleOfDoom, PeakPerformance, NoMan'sLand, 5_CTF).
    - **Mars (`mars.dml`, 135/135 tiles)** via `tools/synthesize_mars_tiles.py` — 6 calibrated seamless archetypes (`mars_silt`, `mars_regolith`, `mars_red_sand`, `mars_cracked_clay`, `mars_basalt_scree`, `mars_bedrock`) with polygonal sun-baked cracked clay hardpan (`xllll*`), mottled iron-brown basalt scree (`xcccc*`), and stratified dark Martian canyon bedrock (`xrrrr*`) (Rollercoaster, StrungOut, TheRedSands, CrissCross, Siege, BloodyVengeance, 7_Retrieval).
    - **Alien (`alien.dml`, 100/100 tiles)** via `tools/synthesize_alien_tiles.py` — 5 calibrated seamless archetypes (`alien_sand_gold`, `alien_sand_cream`, `alien_hardpan`, `alien_moss`, `alien_path_ochre`) with cracked pale alkali hardpan (`adddd*`), mossy olive turf (`agggg*`), and golden sand trails (`apath*`, `aspath*`) (AntHill, Citadels, DeathKnell, FreeForAll, NoQuarter).
    - **Mud (`mud.dml`, 142/142 tiles)** via `tools/synthesize_mud_tiles.py` — 5 calibrated seamless archetypes (`mud_flat`, `mud_gravel`, `mud_litter`, `mud_sludge`, `mud_stone`) covering damp marsh flats, rust-orange marsh litter, glossy clumpy bog sludge (`fType=11`), and damp siltstone (KingUnderTheHill, Mudslide, 2_Weapons).
  - Optimized map upload to skip unused DML slices (`counts[i] == 0`), precompute linear-light mip chains cached in CPU RAM across Alt-Tab context recreations, and upload native-resolution overrides zero-copy.
- **Step 3 — Multiscale World-Space Micro-Detail:**
  - Loads 6 seamless `512×512` RGBA8 micro-detail slices (`plugins\TangerineTrees\detail\detail_{grass,sand,path,concrete,snow,ice}.png`) sampled in continuous world XY (`2.22 m` repeat, incommensurate with the 8 m tile grid) with linear-light modulation and smooth distance fade (`6–55 m`) so close-range ski slopes stay sharp without far-distance shimmer or brightness rings.
- **Step 4 — Per-Material Normal Maps, Roughness, Micro-AO & Stock-Anchored Lighting:**
  - Loads pixel-aligned `512×512` `<stem>_nrm.png` maps (`R=nx, G=ny, B=roughness, A=microAO`) into a second `GL_TEXTURE_2D_ARRAY` with exact inverse-Jacobian orientation rotation across all 8 `flags & 7` orientations.
  - Computes smooth area-weighted classic heightfield vertex normals directly from the live `TerrainRenderState` triangles (`computeSmoothNormals`, zero geometry change).
  - Applies zero-mean differential micro-relief (`ndlMicro - ndlMacro`) anchored to the stock lightmap + sun direction (`(-0.612, 0.354, 0.707)` fitted to `DangerousCrossing.ted`), per-pixel roughness specular (matte velvet grass vs. soft sunlit mineral highlights on sand & compacted dirt), and micro-AO.
- **Step 5 — Two-Layer Sky-Blended Fog, Macro Terrain Occlusion & Live Sky Integration:**
  - Captures a fast GPU-only `256×128` (~125 Hz) mipmapped snapshot of the live rendered sky (stock or any `MarmaladeSkies` shader) right before stock terrain draws, with zero coupling to `MarmaladeSkies.dll`.
  - Evaluates a two-layer per-pixel sky-blended fog against Tribes' live `[hazeDistance, visibleDistance]`: map-scaled Layer 1 horizon-anchored valley mist (`SetAtmoFog`) plus a smooth C1 Hermite 2D-horizontal Layer 2 far dissolve (`SetSkyBlend`) sampling the exact screen-space sky (`screenUv.y`) behind each ridge with dark-sky luminance adaptation and no bright gray fog floor.
  - Adds per-vertex macro concavity/ridge terrain occlusion, chroma-limited sky-hemisphere shadow fill, and pitch- & FOV-aware below-horizon world/structure fog sync (`GFXSurface::setHazeColor`, `0x004207c0`, `32×16` async PBO at ~40 Hz) so distant bases, bridges, and mountains unify under both `MarmaladeSkies` and stock skies.
  - Draws a soft haze bank at the map's own visible distance (`SetMist`) that far hills emerge from, and recolours building/bridge fog per pixel to match what is behind it (`InteriorShape::RenderImage::render` hook). Terrain is never clearer than the map's own haze, nothing past `visibleDistance` is drawn or hinted at, and culling and scoping are untouched.
- **Step 6 — Polish, Zero-Stall Streaming, C1 Seam Feathering & Audit Hardening:**
  - Linear-light sRGB mipmaps + linear-energy world detail + zero-mean tangent-plane micro-relief + roughness-gated warm mineral specular + C1 cross-cell natural-terrain seam feathering eliminate close-range brightness rings, grass hue shifts, and cell-edge discontinuities across all 6 palettes and presets.
  - Background Win32 WIC decode + linear-mip worker thread, dense used-only `GL_TEXTURE_2D_ARRAY` slicing (42 slices instead of 184 on DangerousCrossing), incremental 4-slice/frame GPU streaming, bounded `256 MB` LRU CPU RAM cache, reserved high GL texture IDs (`0x54540001+`), and double-buffered async PBO sky haze readback eliminate first-frame terrain stalls, Alt-Tab freezes, and GPU pipeline flushes.
  - Hardened against every applicable `MarmaladeSkies` audit class: DLL pinning (`GET_MODULE_HANDLE_EX_FLAG_PIN`), PE bounds & `VirtualQuery` executable validation, failed-context latching, reused `HGLRC` handle detection, complete GL state isolation (`GL_PIXEL_UNPACK_BUFFER`, separate RGB/alpha blend factors & equations, samplers, FBO read/draw targets, color mask, stencil, logic op), strict finite console parsing, atomic triangle emission, and GLSL spec compliance.
  - Scale-invariant macro terrain concavity occlusion eliminates LOD boundary darkening shifts.
  - Added Preset 6 (`hyper`) with analytic world-space box-filtered `8×8 m` competitive square borders over full crisp `512×512` remastered terrain detail, and Preset 7 (`picmip`) with Quake-style linear-mip simplification (`SetPicmip`), desaturation (`SetSaturation`), and shadow lift (`SetShadowLift`).
  - Added `TangerineTrees::Bench([frames], [label])` recording wall-clock avg FPS, P50/P95/P99 frame times, max spike, and avg/P99 terrain pass times.
  - Measured steady-state terrain pass on **DangerousCrossing** (`1280×720`, `16x` aniso, all 4 GPU pipelines active): **`0.16–0.20 ms` avg / `0.25 ms` P99** (~`3,482` Level-0 tris on RX 7800 XT).

## Build & test

Run from a Visual Studio C++ x86 environment (or directly via `build.cmd`, which locates VS automatically):

```cmd
build.cmd check   :: builds Release\TangerineTrees.dll and runs hidden OpenGL smoke tests
build.cmd         :: builds TangerineTrees.dll
```

### Deployment layout

```text
<Tribes>\plugins\
  TangerineTrees.dll
  TangerineTrees\
    textures\
      <stem>.png        :: optional hi-res albedo override (e.g. lcccc.png, lffff.png, lpath1.png)
      <stem>_nrm.png    :: optional matched RGBA8 normal (RG) + roughness (B) + micro-AO (A)
    detail\
      detail_grass.png
      detail_sand.png
      detail_path.png
      detail_concrete.png
      detail_snow.png
      detail_ice.png
<Tribes>\config\Modules\
  TerrainPicker.acs.cs  :: optional in-game menu (Alt+T)
```

Reload textures live in-game at any time with `TangerineTrees::Reload();`.

## Console commands

| Command | Effect |
|---|---|
| `TangerineTrees::Mode(0..5);` | `0` = Stock, `1` = Physical Material, `2` = Grenade Elasticity, `3` = LOD Tier, `4` = Orientation & Transitions, `5` = Remaster |
| `TangerineTrees::Enable();` / `Disable();` / `Toggle();` | Toggle active mode vs. untouched Stock (`0`) |
| `TangerineTrees::NextMode();` | Cycle through modes `0..5` |
| `TangerineTrees::SetAlpha(0..1);` | Diagnostic overlay opacity (default `0.55`; Mode 5 is always opaque) |
| `TangerineTrees::SetGrid(0\|1);` | Toggle anti-aliased 8 m physical square grid in diagnostic modes (default `1`) |
| `TangerineTrees::SetAniso(1..16);` | Set anisotropic filtering level for Mode 5 albedo array (default `8x`; normals/detail capped at `4x`) |
| `TangerineTrees::Preset(nameOrIndex);` | Apply a visual preset (`1`/`balanced`, `2`/`punchy`, `3`/`competitive`, `4`/`classic`, `5`/`atmospheric`, `6`/`hyper`, `7`/`picmip`) and enable Mode 5 |
| `TangerineTrees::NextPreset();` | Cycle through the 7 visual presets (ideal for a keybind) |
| `TangerineTrees::ListPresets();` | Print all 7 built-in presets and mark the active one |
| `TangerineTrees::Save();` / `SavePrefs();` | Save active mode, preset, and custom tweaks to `plugins\TangerineTrees.ini` |
| `TangerineTrees::Load();` / `LoadPrefs();` | Reload `plugins\TangerineTrees.ini` live |
| `TangerineTrees::ResetPrefs();` | Reset runtime settings to built-in defaults (`Mode 5`, `balanced`) |
| `TangerineTrees::SetDetail(0..2);` | World-space close-range micro-detail strength (default `0.85`) |
| `TangerineTrees::SetNormals(0..2);` | Tangent normal-map & micro-relief strength (default `0.95`) |
| `TangerineTrees::SetLighting(0..2);` | Roughness specular & micro-AO strength (default `0.85`) |
| `TangerineTrees::SetSunDir(x, y, z);` | Override terrain-local sun direction vector |
| `TangerineTrees::SetSkyBlend(0..1);` | Live sky-to-horizon far-dissolve & world haze blend (`0` = stock haze, default `0.85` in `balanced`) |
| `TangerineTrees::SetAtmoFog(0..2);` | Layer 1 horizon-anchored atmospheric & valley height mist strength (default `1.00` in `balanced`) |
| `TangerineTrees::SetSkyClamp(0\|1);` | Toggle legacy horizon-clamped far sky sample (`0` = exact `screenUv.y` default, `1` = legacy `safeY`) |
| `TangerineTrees::SetOcclusion(0..2);` | Macro terrain concavity/ridge occlusion strength (default `0.90`) |
| `TangerineTrees::SetSkyAmbient(0..1);` | Restrained sky-hemisphere shadow fill strength (default `0.38`) |
| `TangerineTrees::SetWorldHaze(0\|1);` | Sync Tribes' global world/building fog color with live sky haze (default `1`) |
| `TangerineTrees::SetMist(0\|1);` | Haze bank at the map's own visible distance, so far hills emerge from haze instead of open sky. Shows no terrain past that distance (default `1`) |
| `TangerineTrees::SetFxaa(0\|1);` | FXAA: smooths jagged polygon edges of the 3D view; the HUD stays sharp (default `1`) |
| `TangerineTrees::SetBloom(0..4);` | Bloom: the lights painted into the remastered building textures spill a soft glow over what is around them on screen (default `1`, `0` = off). Needs a frame with an alpha channel; where the graphics driver gives none, nothing changes |
| `TangerineTrees::SetBloomDebug(0..2);` | Debug view: `1` shows the lights that bloom (white on black), `2` the bloom alone (default `0`) |
| `TangerineTrees::SetSharpen(0..1);` | Contrast-adaptive sharpening of the 3D view after FXAA (AMD FidelityFX CAS's kernel): restores texture detail without halos on strong edges; the HUD is untouched (default `0.3`, `0` = off) |
| `TangerineTrees::SetTerrainDrop(0..0.5);` | Lowers the ground by this many metres while it is drawn, so a building floor that the ground rises slightly through, as at the Raindance bridge's south end (14 cm), stops flickering against it. Things standing on the ground are drawn that much above it (default `0.15`, `0` = stock) |
| `TangerineTrees::SetAntiTile(0\|1);` | Breaks up the visible repeat of the remastered building textures listed in `buildings\antitile.csv` (default `1`) |
| `TangerineTrees::SetFacets(0..2);` | Flat per-triangle polygon face shading contrast without blurring textures (default `0.0`, `0.35` in `hyper`) |
| `TangerineTrees::SetEdges(0..2);` | Optional inner triangle-fold diagonal crease lines (`0` = off by default) |
| `TangerineTrees::SetPolyGrid(0..2);` | Analytic world-space `8 m` competitive square grid borders over full remastered terrain (`0` = off, `1.0` in `hyper`) |
| `TangerineTrees::SetPicmip(0..9);` | Quake-style minimum mip LOD clamp (`0` = crisp 512px, `4.5` in `picmip`, `9` = flat single-color tiles) |
| `TangerineTrees::SetSaturation(0..2);` | Terrain albedo saturation (`1.0` = normal, `0.52` in `picmip`, `0.0` = monochrome) |
| `TangerineTrees::SetShadowLift(0..1);` | Shadow lift & gentle matte terrain fade for high-contrast player/projectile visibility (`0.0` = stock, `0.45` in `picmip`) |
| `TangerineTrees::SetBuildingDetail(1..64);` | Keeps each building detail level to `k` times its stock range, so a base's lighting does not flip as you move or turn near it (`1` = stock, default `6`) |
| `TangerineTrees::SetBuildingNormals(0\|1);` | Lights the remastered building textures' relief by the map's own sun and the sky, through each wall's facing; `0` lights it from the texture's top left as before (default `1`) |
| `TangerineTrees::SetBuildingShine(0..4);` | Strength of the sun highlights and sky reflections on the remastered building textures listed in `buildings\materials.csv` (`name,metal,roughness`, each `0..1`) (default `0.2`, `0` = off) |
| `TangerineTrees::SetBuildingDebug(0..3);` | Debug view: `1` tints remastered building textures green and the original ones magenta; `2` shows only the relief's light in grey (mid grey = unchanged); `3` shows only the shine (black = none) (default `0`) |
| `TangerineTrees::Bench([frames], [label]);` | Profile wall-clock FPS, P50/P95/P99/max frame time, and terrain pass time over `N` frames (default `240`) |
| `TangerineTrees::Reload();` | Re-scan `textures\` and `detail\` and rebuild GPU arrays live |
| `TangerineTrees::DumpMaterials();` | Dump live map material usage & physics table to console and `TangerineTrees_materials.txt` |
| `TangerineTrees::Get(name);` | Return one setting for scripts such as the menu: `enabled`, `preset`, `presetname`, `presetcount`, `aniso`, `detail`, `normals`, `lighting`, `occlusion`, `skyblend`, `atmofog`, `mist`, `facets`, `polygrid`, `picmip`, `saturation` or `shadowlift` |
| `TangerineTrees::Info();` | Show GL version, active mode/tunables, array status, triangle/LOD counts, and pass timing |

## Saving settings (`plugins\TangerineTrees.ini`)

Tune your preset or knobs in-game and run `TangerineTrees::Save();` to save them to `plugins\TangerineTrees.ini` (auto-loaded on startup). You can also edit `plugins\TangerineTrees.ini` directly and apply changes live with `TangerineTrees::Load();`:

```ini
[Settings]
Enabled=true
Mode=5
Preset=picmip
```

Only custom overrides that differ from the chosen preset are written to the file.

## Mode 1 color legend (Physical Material `fType`)

- **Green** — `SoftEarth` (`fType 13`, friction `1.4`, grenade elasticity `0.60`)
- **Yellow-Orange** — `Sand` (`fType 10`, friction `2.0`, grenade elasticity `0.20`)
- **Magenta** — `PackedEarth` (`fType 14`, friction `1.0`, grenade elasticity `0.90`)
- **Cyan** — `Concrete` (`fType 1`, friction `1.3`, grenade elasticity `0.80`)
- Diagonal striping flags corner-transition tiles (`lCCFF`, `lNNFF`, `lCFFF`, etc.).

## License

MIT, see [`LICENSE`](LICENSE). Copyright (c) 2026 shadohT1. This covers the source, the tools and everything under `assets/`, including the textures, except the parts below.

`assets/buildings/*.ref.png` and `*.ref2.png` are original Starsiege: Tribes textures, kept for recognition and not covered by the MIT licence.

The sharpening shader (`kSharpFS` in `TangerineTrees.cpp`) is adapted from the kernel in `ffx_cas.h` of
[AMD FidelityFX CAS](https://github.com/GPUOpen-Effects/FidelityFX-CAS), under its MIT licence:

> Copyright (c) 2017-2019 Advanced Micro Devices, Inc. All rights reserved.
>
> Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation
> files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy,
> modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the
> Software is furnished to do so, subject to the following conditions:
>
> The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
> Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
> WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
> COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
> ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
