# Fixed isometric 3D viewport (experimental)

This first implementation projects real XYZ polygon vertices through OpenTTD's existing RemapCoords transform. It uses the existing CPU/blitter polygon path, not a hardware mesh/depth-buffer backend. Simulation and save formats are unchanged.

## Run
Build normally with the branch checked out. Mesh mode is enabled by default. To use classic graphics, start with the environment variable OPENTTD_CLASSIC_GRAPHICS present (any value); restart to change modes.

PowerShell:
```powershell
$env:OPENTTD_CLASSIC_GRAPHICS = "1"
.\openttd.exe
Remove-Item Env:OPENTTD_CLASSIC_GRAPHICS
```

## Coverage
- Grass ground on native clear and tree tiles: actual map-corner heights, slope-aware diagonal selection and palette shading.
- Nontransparent grass-ground trees: deterministic native tree locations, coarse growth-dependent height, trunk and canopy mesh.
- Completed eligible single-tile base-game houses without special drawing procedures: polygon walls and flat/pitched roofs using native bounding extents.
- Other ground, water, roads, rails, stations, industries, vehicles, special or incomplete houses, NewGRF houses, transparent trees/houses and UI retain sprites.
- Parent meshes participate in the native sprite sorter using empty bounding boxes and side-car metadata; ground faces stay in the ground sprite order.

## Acceptance checklist (not yet executed)
1. Build using the repository's supported compiler and dependencies.
2. Start temperate map; verify grass, grass-ground trees and completed town houses use polygons.
3. Pan/zoom across slopes and tile edges; inspect seams, steep and saddle slopes, clipping and dirty redraws.
4. Terraform, clear land, plant trees, build roads/rail, construct stations; selection and overlays must align.
5. Verify sprites, bridges, vehicles and houses occlude appropriately, including transparent/invisible settings.
6. Save/reload and compare with classic mode; run same save with classic fallback.
7. Benchmark normal and far zoom on 256x256 and 1024x1024 maps. Do not assert hardware acceleration or performance gains until measured.

## Next phases
Introduce a depth-buffered GPU mesh pipeline (batch/chunk static geometry, dynamic vehicle meshes), then convert water, all terrain materials, roads, rails, stations, industry, bridges and moving vehicles. Preserve NewGRF fallback, native selection and GUI. Keep camera rotation fixed.
