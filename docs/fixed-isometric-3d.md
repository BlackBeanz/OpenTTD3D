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


## Phase 2 — lighting and shadows
The visual clock begins at 08:00 when the native tick counter is zero. One full cycle is 2,220 simulation ticks (~60 seconds at normal speed), in 48 half-hour steps. It pauses with simulation and is reconstructed from the existing saved tick counter. Menu/editor use noon. This is deliberately a visual clock, not calendar time or a gameplay change.

* Ambient RGB grading of the world (including legacy sprites) uses daylight, warm low sun and cool night. Labels, route overlays and window chrome render separately. 8bpp uses coarse palette darkening; animated palette pixels use scalar brightness to preserve animation where possible.
* Converted houses and trees cast bounded, directional ground silhouettes. They are collected even when their models are outside the current dirty area. The shadow pass is skipped at farthest zoom and at night. Terrain height is sampled at silhouette vertices; this is not GPU shadow mapping or exact per-triangle terrain occlusion.
* Optional environment variables (restart required): OPENTTD_STATIC_LIGHTING freezes noon, OPENTTD_NO_SHADOWS disables shadows, OPENTTD_CLASSIC_GRAPHICS disables all mesh/lighting changes.
* Test: pause at dusk, save/load, pan across tile borders, terraform/remove trees, switch zoom and compare classic mode; inspect animated water and viewport labels. Build and runtime not verified yet.


## Phase 3 — textured low-poly assets
Original reusable 8×8 palette-indexed textures live in `src/table/isometric_materials.h`. Mesh faces retain the native isometric projection and sort order, with affine UV interpolation and nearest-neighbour sampling, clipped to the dirty viewport rectangle. Native blitters write palette-coloured runs, retaining animation-buffer handling. Texture detail is limited to normal zoom and closer; distant geometry uses solid colours. Set `OPENTTD_NO_TEXTURES=1` before launch to compare texture performance without disabling geometry.

Conversion scope:
- Grass, earth, rough terrain, rocks, snow, sand and fields receive material textures. The field fence and snow-rock overlay paths are retained. Native terrain slopes remain authoritative.
- Converted houses use brick/roof textures and window geometry; trees use bark and foliage textures.
- Completed, static original industry tiles on land use brick or metal low-poly buildings, windows and occasional chimneys. Animated/custom tiles and construction stages retain sprites.
- Flat straight standard roads receive textured asphalt, centre markings and grass/bare/paved shoulders. Roadside detail and one-way overlays remain native. Trams, crossings, junctions, roadworks and slopes retain sprites.
- Flat straight standard rails receive ballast, sleepers and rail strips; fence and signal logic remains native. Complex rails, snow/water and reservation-display mode retain sprites.
- Original trains, road vehicles and ships travelling along map axes use company-coloured low-poly models within native bounding boxes. Diagonal turns, aircraft, effects, crashes and NewGRF vehicles remain sprite-based; moving vehicle shadows are deferred until their dirty bounds can be expanded safely.

No new simulation state, external asset downloads, save format changes or model loading dependencies. Materials are hand-authored indexed patterns, not photorealistic/PBR texture maps. This is still the CPU-rendered hybrid renderer.

Acceptance checklist (not yet run in the full engine):
1. Build Release, launch with textures on and off, verify all terrain climates and zooms.
2. Build straight and turning roads/rails; check junction transitions, roadworks, signals, fences and reservation visualization.
3. Observe original trains, trucks and ships moving through different directions, depots and bridges; verify native selection and no stale pixels.
4. Compare completed and under-construction industries, transparency options, and NewGRF sprites.
5. Compare paused and running FPS at normal and closest zoom, and repeat with `OPENTTD_NO_TEXTURES=1`.
6. Compare day/night and shadows against phase 2, plus save/reload and classic mode.


## Phase 4 — PBR material pipeline and expanded geometry

Original 8×8 material patterns now have baked albedo, tangent-space normal,
roughness, metallic and ambient-occlusion channels. The CPU mesh rasterizer
evaluates linear-space Cook–Torrance GGX, Schlick Fresnel and Smith masking
with the current visual sun direction and an approximate ambient sky term.
Shaded texels are cached by material, base palette colour, quantized face
basis and lighting phase (bounded at 2,048 entries). RGB spans use native
32/40-bit blitters and clear their palette animation markers; 8-bit output
uses the indexed texture path. Normal zoom and closer use PBR textures;
strategic zoom retains inexpensive solid geometry. This is direct-light
PBR, not GPU shader rendering, image-based lighting, reflections or a
photorealistic external PBR texture library.

New conversions:
- Flat sea, river and canal water uses textured surface meshes and phase-driven
  normal variation. Native shores, canal edges, lock/depot tiles and custom
  water graphics are retained where appropriate.
- Flat original roads now include curves, ends and junctions, with native
  road-bit topology. Flat original rails include the six track geometries,
  with ballast, sleepers and rails. Crossings between road and rail, non-flat
  track/road, tramways, custom overlays and reservation visualization retain
  their sprite paths.
- Basic original train platforms, selected original airport terminals/towers,
  buoys, standard road/rail depots (open sheds) and standard road/rail bridge
  midsections use geometry. Native bridge ramps, pillars, tunnels, airport
  runway markings, covered/custom stations and other specialized facilities
  are still sprites.
- Original road vehicles, trains and ships use all eight native orientations;
  ordinary fixed-wing aircraft have simple fuselage/wing meshes. Helicopters,
  aircraft shadow/rotor sprites, crashes, effects and NewGRF vehicles retain
  native paths. Geometry is fitted to native sorting bounds except the small
  centered plane model. Moving vehicle shadow projection is still deferred.

Optional environment variables (set before launching):
- `OPENTTD_NO_PBR=1`: retain palette-indexed textures.
- `OPENTTD_NO_TEXTURES=1`: retain untextured geometry.
- `OPENTTD_CLASSIC_GRAPHICS=1`: native sprite renderer.
- Prior static lighting and shadow controls remain unchanged.

Validation: a standalone material smoke test is provided at
`tests/isometric_pbr_smoke.cpp`. From Developer PowerShell, use
`cl /nologo /std:c++20 /EHsc tests\isometric_pbr_smoke.cpp /Fe:build-vs2026\isometric_pbr_smoke.exe`
then run the resulting executable. The texture/profile data and isolated
track-curve geometry were checked during development; the full OpenTTD
build, standalone repository C++ material test and visual regression tests
are still pending. Verify day/night, all zooms, PBR toggle, water edges,
track curves, depot openings, road/rail bridge ordering, aircraft movement,
transparency and custom content. Record normal/closest zoom FPS with PBR on
and off before proceeding to a GPU-backed renderer.


## Phase 5 — hardware geometry and high-resolution PBR materials

On MSVC Windows builds, the isometric viewport now batches contiguous faces
into an offscreen Direct3D 11 hardware triangle renderer. The HLSL pixel shader
evaluates the material BRDF, UV sampling and sunlight on the GPU. Native
sprite draws, projected shadows and world colour grading remain explicit
ordering barriers. GPU batches are composited into the existing game
framebuffer through animation-safe RGB spans. This preserves native UI,
sprite sorting, dirty regions and compatibility with existing video drivers.

The default GPU material resolution is 64×64 per surface; set
`OPENTTD_TEXTURE_128=1` before launch for 128×128. The deterministic generator
creates original continuous albedo, normal, roughness, metalness and AO
detail at the requested resolution rather than resizing the original 8×8
patterns. Brick mortar, roof tiles, wood grain, water ripples and terrain noise
have distinct height functions. Texture arrays have separate slices and full
box-filtered mip chains (7 or 8 levels), sampled with trilinear filtering.
Water scrolls periodically using the saved visual clock.

GPU submission is enabled by default for 32-bit Windows output at normal
zoom and closer. Batches below 24 faces use the original CPU 8×8 renderer
to avoid a synchronous transfer for tiny runs. Distant zoom remains flat
geometry. Device/driver initialization or rendering failure replays the
batch on the CPU and disables GPU submission for the remainder of the
session. Dedicated/non-MSVC platforms retain the software path.

Environment switches (restart required):
- `OPENTTD_TEXTURE_128=1`: high-resolution GPU materials.
- `OPENTTD_CPU_MESH=1`: force software renderer.
- `OPENTTD_GPU_FORCE=1`: submit even tiny batches for debugging (not a performance recommendation).
- `OPENTTD_GPU_STATS=1`: report cumulative GPU/CPU batch counts, face counts and elapsed time through driver logging.
- Existing PBR, texture, shadow and classic toggles continue to work.

Test with `openttd.exe -d driver=1`. Successful initialization reports
"Isometric GPU: D3D11 hardware mesh/PBR backend initialized" and the material
resolution. Compare the same save, zoom, window dimensions and camera
position with 64, 128 and forced CPU modes. Check panning, overlapping
windows, mixed sprite/mesh ordering, water, shadows, animated palette
sprites, screenshots and night lighting. Test standalone material generation:
`cl /nologo /std:c++20 /EHsc tests\isometric_hd_smoke.cpp /Fe:build-vs2026\isometric_hd_smoke.exe`.

The hardware path is still a hybrid: each GPU run incurs synchronous
readback to support the existing CPU game framebuffer. It does not yet use
a shared-device direct presentation path, persistent world chunk meshes,
GPU shadows or a complete GPU sprite/UI compositor. Full Windows compilation,
shader execution, smoke test execution and FPS comparisons are pending.


## Phase 6 — depth, grounded camera and reduced GPU readback

The default mesh projection now visually increases static house, tree,
industrial and depot height by 50% (rounded, capped at 32 world units).
`OPENTTD_DEEP_CAMERA=1` selects 75% instead;
`OPENTTD_CLASSIC_CAMERA=1` restores the previous mesh proportions.
Terrain, native sprites, vehicle trajectories, bridge alignment, map
picking and scrolling keep the original projection. Depot roofs and walls
share a common anchor. Native sorting bounds remain authoritative, but
viewport culling and tile invalidation include the added visual height.
This is a lower-looking **mesh-only** projection, not a global change
to the terrain camera elevation or rotation.

GPU batches use a D32 floating-point depth buffer. A native painter group
is assigned to each ground face and model; later groups remain in front
of earlier groups and the world-facing camera depth resolves occlusion
within a model. Native sprite barriers remain. A shared directional sun
lights CPU and GPU materials, and expanded contact/cast shadows increase
depth cues.

A bounded LRU of exact GPU batch output (24 entries, 48 MiB of payload)
reuses unchanged rendered pixels without shader submission or synchronous
readback. Keys include normalized projected vertices, depth, materials,
lighting phase, dimensions and referenced palette colours; a full
comparison verifies hash hits. Translation reuse is possible when clipping
and relative geometry agree. `OPENTTD_NO_GPU_CACHE=1` disables the cache;
`OPENTTD_GPU_STATS=1` reports hits, misses and estimated payload bytes.
Cache misses still use the original offscreen GPU readback. This is not
persistent world chunk geometry or direct GPU presentation, both of
which remain separate work.

Validation: independently checked height anchors, maximum projection
padding and ordering inequalities for groups up to 32,768 faces. Full
Windows compilation, D3D11 shader/depth execution and in-game testing
remain pending. Check depot doors/roofs, tall buildings at viewport edges,
tree removal, shadows, mouse tile selection and mixed sprites. Compare
same save/zoom with classic, default and deep camera; compare cache on/off
with static lighting and a repeated redraw, then with moving vehicles
and active day/night.


## Phase 7 — detailed scenery, architectural meshes and terrain materials

Close-range procedural models use chamfered cross sections and multi-part
geometry. Tree models vary by native species family, with tiered conifer
crowns and fuller broadleaf crowns. Houses have larger windows, plinths,
doors, facade bands and roof variation. Industries include bevelled
chimneys, sawtooth skylight roofs and metal rooftop volumes. Original road
and rail vehicles gain cab/body and glazing detail. Existing authoritative
sprite bounds, simulation position and company colours are preserved.
The simpler forms remain at distant zoom.

Flat clear terrain gains deterministic rocks, sparse grass clumps and raised
crop rows. Rock/grass geometry participates in the native parent sorter,
so the ground shadow pass does not darken the rock itself. The placement
hash does not use gameplay RNG and creates no game objects. Non-planar
terrain uses an extra centre vertex when neither corner diagonal matches
native centre height; corner heights and native tile edges remain exact.
Decorations are limited to appropriate flat clear ground; no visual-only
terrain change affects collision, terraforming or construction.

Terrain UVs share tile-space coordinates across triangles and natural
materials repeat across two tiles. Architectural textures use world-scale
horizontal/vertical projection instead of arbitrary first-edge mapping.
CPU and GPU derive the tangent from the same UV gradients. Small RGB CPU
batches now use a 16×16 filtered mip of the selected 64/128 material maps
instead of the previous unrelated 8×8 PBR patterns, reducing appearance
changes between CPU and GPU runs. Indexed output retains its legacy
texture fallback. GPU sampling is trilinear; CPU remains nearest-mip, so
the two paths are not pixel-identical.

Projected shadows now approximate crown/trunk, roof ridge and rock shapes,
rather than every object using a box silhouette. They are still convex
ground-projected software silhouettes, not full geometry shadow maps;
internal architectural details do not yet cast independent GPU shadows.

Optional launch controls:
- `OPENTTD_SIMPLE_MODELS=1`: previous simpler geometry.
- `OPENTTD_NO_TERRAIN_DETAILS=1`: omit decorative terrain geometry.
- `OPENTTD_TEXTURE_128=1`: highest existing material resolution.
- Earlier GPU, lighting and fallback controls remain unchanged.

Validation: source integration and independent UV continuity, ring footprint
and hull capacity checks passed. Full Windows compilation, GPU execution
and visual/performance comparisons are pending. Check roofs/windows,
trees at tile boundaries, rocky terrain, farm rows/fences, slope seams,
road/rail construction selection, moving vehicles, CPU/GPU material
transitions and shadows at different times. Compare close/normal zoom FPS
with detailed models enabled and disabled.


## Phase 8 — industrial identity and nighttime streets

The original static land-based industry mesh path now receives a visual
family derived from the actual native industry type. At normal zoom and
closer, sufficiently large original tiles use distinct bounded assemblies:
mining headhouses, power/steel plants with stacks, timber and farm sheds,
refinery/storage tanks, water towers, factory skylight roofs and civic
buildings. Smaller tiles and distant zoom retain simpler geometry. Animated
industry tiles, construction stages, water industries and NewGRF graphics
retain their existing fallback. These are family-based procedural
approximations, not individually authored models for every tile.

Original roadside lamp positions on eligible flat unbridged streets now
receive pole and lamp-head meshes, retaining transparency/visibility and
native roadside placement rules. When the visual sun is below 0.12,
deterministically selected residential and industry windows and the lamp
heads use warm unshaded palette accents. On RGB output, clipped elliptical
light pools brighten the ground after the projected shadow pass and before
sorted vehicles and buildings. Each pool uses quadratic falloff and the
native RGB copy path. Pools do not illuminate vertical surfaces, cast
occlusion-aware light, or bypass the final global night colour grade.
They are approximate local lights, not a deferred GPU light system.
`OPENTTD_NO_NIGHT_LIGHTS=1` disables the new light effects.
`OPENTTD_STATIC_LIGHTING=1` still fixes the world at noon.

Complex slopes at close zoom are split into eight facets around the native
centre height. Shared boundary midpoints are computed from the same
corner heights, preserving tile boundaries and simulation topology.
Distant zoom retains simpler triangulation. Lighting culling and dirty
margins cover lamp pools even if projected shadows are disabled.

Validation: source integration and independent model footprint tests
passed. Full Windows compilation and in-game visual/performance testing
remain pending. Inspect a range of native industry types, particularly
small and large layouts, daytime and nighttime streetlights, overlapping
light pools, transparency, slope edges, construction, and the same save
with `OPENTTD_NO_NIGHT_LIGHTS=1` and `OPENTTD_SIMPLE_MODELS=1`.


## Phase 9 — directional GPU shadows, reflective water and transport meshes

A dedicated Direct3D 11 directional shadow pass renders a 1024×1024
D32 light-space depth texture. Visible static converted models supply
their detailed geometry (including hidden box/ring sides in the shadow
prepass); clipped casters use closed, shape-aware proxy triangles. World
positions travel with the material vertices. The GPU pixel shader uses
a 3×3 percentage-closer filter, depth bias and partial direct-light
attenuation. The native projected ground shadows remain in place for
legacy sprite and CPU compatibility; GPU shadow sampling is restricted
to PBR model faces to avoid double-darkening the ground. Dynamic moving
vehicle shadow casters, full terrain occlusion, complete legacy sprite
casters and all model backfaces are not yet covered.

A bounded shadow prepass (300,000 vertex limit) resets cleanly on empty
input, unsupported hardware, failure or nighttime. Exact geometry and
light comparison permits reuse of the last shadow map; the rendered-batch
cache includes shadow-map generation for receiving batches so stale
shadowed pixels cannot be reused. Nonreceiving batches remain eligible
for the ordinary cache. No extra GPU readback is required for the shadow
depth pass itself; the existing hybrid colour-target readback remains.

Water now uses animated normal-map ripples and Fresnel sky/sun reflections,
including horizon/zenith colour and directional specular glints. The CPU
PBR fallback approximates the same analytic reflection. This is an
environmental reflection model, not a planar or screen-space scene
reflection of nearby objects.

Transport additions:
- Original steam locomotives, passenger coaches, freight wagons and buses
  are selected from native engine/cargo metadata; close-range geometry
  includes boilers/cabs, segmented windows, load-bed silhouettes and
  warm night accents. Existing ships and aircraft gain deck/tail details.
  Company colours and native sorting/movement bounds are preserved.
- Original flat railway tiles and eligible platforms now use continuous
  quadratic centreline samples and shared cross-section tangents, with
  ballast, sleeper and rail passes across every track on a tile. Close
  zoom adds one world unit of rail height and metal side faces. Distant
  zoom remains flat and simpler; no native track topology changes.
- Urban road curbs, platform safety markings, bridge railing posts and
  standard electric block signal meshes retain native position/state.
  Custom signals, semaphores, specialized signal types, sloped/custom
  infrastructure, helicopters, effects and unconverted assets retain
  their original sprite paths.

Launch options (restart required):
- `OPENTTD_NO_GPU_SHADOWS=1`: disable directional depth map only; retain
  existing projected ground shadows.
- `OPENTTD_NO_WATER_REFLECTIONS=1`: disable analytic reflections.
- `OPENTTD_NO_SHADOWS=1`: disable both existing and GPU shadow features.
- `OPENTTD_SIMPLE_MODELS=1`: use simpler model/track geometry.
- `OPENTTD_TEXTURE_128=1`: use the existing 128×128 material arrays.

Source integration checks and independent light-space ray and track
ribbon bounds calculations passed. Full native Windows compilation,
HLSL compilation/execution, visual correctness and performance are
unverified. Check GPU initialization with `-d driver=1`; compare the same
save with GPU shadows enabled/disabled. Inspect adjacent buildings at
dawn/noon/dusk, shore water, railway curves and junctions, signals changing
state, locomotive/wagon alignment, bridge railing order and CPU fallback.


## Phase 10 — infrastructure coverage, native graphics options and profiling

The Phase 9 railway hotfix removed the unconditional fallback caused by
the default enabled reservation visualization. Actual native reserved
track bits tint the corresponding mesh rails. Flat standard electric
rail and basic platforms are eligible, with native catenary preserved.

Phase 10 extends mesh roads and the four built-in rail types onto planar,
foundation-free slopes. Mesh vertices use the same shared corner heights
and interpolate along the plane. Conventional and electrified rails retain
the steel/sleeper/ballast layout; monorail uses a central beam and maglev
uses paired guideways. Snow and desert use appropriate ground materials.
This is a procedural approximation of the original future-rail styles.
Nonplanar, inclined/leveled foundation, half-tile, custom-overlay, tram,
crossing, tunnel and other specialized cases retain native rendering.
Advanced stations and future-rail bridges/depots have not been converted.

Seven client-only settings appear under Settings > Graphics, with default
true values and immediate full-screen redraw: 3D world geometry, hardware
3D rendering, detailed 3D models, visual day/night, projected shadows,
GPU model shadows and nighttime illumination. They are stored in the
client configuration rather than the save or network state. Existing
environment overrides take precedence; restart without them if a toggle
appears ineffective. Texture resolution is still a launch-time option.

Rendering optimizations reject offscreen faces before UV calculation,
CPU rasterization or GPU submission, without rejecting shadow capture.
The CPU triangle loop increments affine edge equations instead of
recomputing them per pixel. With OPENTTD_GPU_STATS=1 the hardware backend
now reports cumulative upload, readback wait and composition times and
pixel/batch counts. Readback wait includes synchronization with queued GPU
work; it is not an isolated GPU timestamp. Direct presentation and
persistent world chunk mesh storage remain pending.

Validation: source consistency across settings, language definitions,
renderer and rail/road hooks and independent edge/plane arithmetic checks
passed (7,253 assertions). Windows compilation, settings generation,
language pack loading, visual verification and performance measurement
remain pending. Rebuild language_files after pulling and make sure the
updated lang directory is beside the executable. Test live toggles,
reserved/unreserved conventional tracks, electric rail, planar slopes,
monorail and maglev, snow/desert, native foundation fallback and the
classic renderer. Compare GPU stats using the same scene and zoom.


## Phase 11 — transport structures and asset coverage

Standard flat conventional/electric crossings now use shared asphalt and
flush mesh rails, native reservation tint, state-driven warning posts and
red/white arms while barred. Custom, tram and foundation crossings retain
sprites; native electric catenary and pillar restrictions are preserved.

Original station layouts 0–7 and four built-in rail types are eligible.
Buildings, platform columns and pitched opaque metal canopies are
independently sorted and leave the central track corridor clear. Original
bay/drive-through bus and truck stops use native per-part bounds; flat
dock piers have wood decks and posts; original SE airport hangars use
native side-wall bounds and a separately sorted roof. These structures
retain existing ground sprites. Custom and transparent layouts fall back.

Standard NE/NW tunnel portals without catenary, custom overlays or snow
receive a mesh foreground cap in the existing roof bounds. The recessed
entrance sprite and helper sorting boxes remain, as do other orientations.
This is partial tunnel conversion, not full volumetric portal geometry.
Original helicopters gain oriented body geometry; rotor and shadow
vehicles retain native sprites and animation.

No simulation or save fields changed. Existing graphics toggles apply.
61 source consistency and independent footprint/clearance assertions
passed; native Windows compilation and visual tests are outstanding.
Check crossing states, all eight station layouts, road stops, docks,
hangar traffic, tunnel approaches and rotor alignment. Persistent terrain
chunks and direct GPU presentation remain Phase 12 goals.
