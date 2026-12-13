# assets/

The repo's own project: the toyengine editor opens this folder by default, and every demo scene
loads from it. A scene resolves each path (mesh, material, texture, clip) against **its own
directory first, then `assets/`** -- so shared content lives here once, and a scene keeps a local
copy only for something that really is its own.

## Naming

Every file, folder, object, scene name and clip is **lowercase snake_case**: `glass_sphere`,
`robot_arm/wave.yaml`, `scene_name: water_demo`. No Blender-style `.000` suffixes, no PascalCase.
Component types (`MeshRenderer`) and enum values (`Perspective`, `BLEND`) are engine identifiers,
not names, and keep their own spelling.

## Tags: folders under each type folder

The folders between an asset's **type folder** and the asset are its **tags**:
`materials/metal/steel.yaml` is the material `steel`, tagged `metal`;
`scenes/water/water_demo/scene.yaml` is the scene `water_demo`, tagged
`water`. The editor's Asset panel shows them as chips, filters by them, and moves an asset when
its tags change (right-click > Tags...).

**References name only the type and the asset**, never its tags: `material: materials/steel`,
`mesh_path: cube`, `prefab: objects/campfire`, `texture_albedo: textures/brick_albedo.png`,
`SCENE=water_demo`. When the exact path doesn't exist, every resolver finds the asset by type
and name in any tag folder (`coopa::asset::AssetIndex`; the project's assets before
toyengine's). So re-tagging breaks nothing, and **a name is unique within its type** (a
material and a mesh may both be `brick`; two materials may not).

## Layout

| Folder | Holds |
| --- | --- |
| `config.yaml` | window / render / scene settings, a comment on every key |
| `scenes/<area>/<name>_demo/scene.yaml` | one demo per area (`rendering`, `water`, `effects`, `gameplay`, `physics`, `animation`, `terrain`, `navigation`, `ui`); scene-specific meshes in its own `meshes/` |
| `meshes/` | shared meshes (plus `<mesh>.lod.yaml` LOD sidecars, kept beside their mesh). Tags: `primitives`, `props`, `terrain/<style>`, `water`, `animation`, `characters` |
| `materials/` | shared PBR materials -- see below. Tags: `basic`, `metal`, `transparent`, `natural`, `building`, `prototype` |
| `textures/` | shared material maps. Tags: `brick`, `terrain`, `prototype`, `masks` |
| `objects/` | object assets (prefabs). Tags: `animation` (test rigs), `characters` (`mannequin`: the humanoid rig with idle/walk/run/jump; `mannequin_ragdoll`: the same with a Ragdoll; `mannequin_ik`: the same fully IK-driven -- its clips in `animations/mannequin_ik/` key only IK targets), `terrain` (tile sets), `props`, `weather` (the effects the weather spawns: `weather_rain`, `weather_snow`, `weather_ground_mist`, `weather_dust`) |
| `animations/<rig>/` | clips, one folder per rig |
| `physics_materials/` | friction / restitution sets for colliders |
| `shaders/` | GLSL for every shader the engine loads (its own passes, the gfxcoopa passes it runs, surface shaders named by a material's `shader:`) and their `gfx/` headers. gfxcoopa supplies only the shared lighting headers (`gfx/brdf.glsl`, `ibl.glsl`, `sky.glsl`, `spot_light.glsl`) and SMAA's shaders. Search order: project, then here, then gfxcoopa, then uicoopa; no name exists in two places |
| `ui/` | UI assets -- HUD, menus, screens (open them in the editor's UI tab). Tags: `menus`, `hud` |
| `ui/themes/` | UI themes: colours, fonts, sizes of the themed widgets |
| `palettes/`, `fonts/` | colour palettes, UI fonts |

### Shared meshes

| Mesh | Shape | Origin |
| --- | --- | --- |
| `cube` | unit cube, [-0.5, 0.5]^3 | centre |
| `cube_corner` | unit cube, [0, 1]^3 | corner -- older scenes place boxes by their corner |
| `plane` | 2x2 quad in XY, normal +Z (its UVs run along one diagonal: no texture or displacement map maps on it) | centre |
| `sphere` | radius-1 UV sphere, with an LOD sidecar | centre |
| `sphere_dense` | radius-1 UV sphere, 48 segments x 32 rings (dense enough for toyengine/destruct/'s dent kernel) | centre |
| `sphere_low` | radius-1 low-poly lathe sphere (water props) | centre |
| `ball` | radius-0.5 smooth sphere (animation rigs) | centre |
| `barrel` | capsule, radius 0.35, height 1.3, along Z | centre |
| `water_grid` | 2x2 plane subdivided 12x12, for wave displacement | centre |
| `tentacle` | skinned tube, vertex groups `seg_0..seg_3` | base |
| `mannequin_*` | the mannequin's capsule body parts (tag `characters`) | centre |
| `props/camp_log_dense` | the `camp_log` prop's bumpy-log shape, 24 segments x 16 rings along its length (dense enough to dent) | centre |

Generators in `tools/` rebuild the generated ones (`gen_water_demo_meshes.py`,
`gen_water_grid_mesh.py`, `gen_animation_demo_scene.py`, `gen_mannequin.py`; terrain tile sets:
`gen_tile_styles.py`; `sphere_dense`/`camp_log_dense`: `gen_damage_dense_meshes.py`).

## Importing from Blender

`tools/blender_to_toy.py` converts `.blend` files into an assets folder (Blender must be installed;
the script runs it in background mode):

```
python3 tools/blender_to_toy.py --out assets level.blend props.blend
```

Everything lands under the `blender` tag: `meshes/blender/`, `materials/blender/`,
`textures/blender/`, `objects/blender/` (one prefab per instanced collection, and one rig per
armature: bone objects, skinned meshes and an Animator), `animations/blender/<rig>/` (every
action that animates the rig's bones, baked to a clip) and `scenes/blender/<blend name>/scene.yaml`. Converted files overwrite any file at the same path;
nothing else in `--out` is touched. Assets keep their Blender names, so when two `.blend` files
both have e.g. a mesh `Cube`, the file listed last wins.

It converts the object hierarchy, meshes (modifiers applied unless `--no-modifiers`; n-gons
triangulated), Principled BSDF materials (base colour / roughness / metallic / normal / alpha
image chains, emission, transmission), suns, point/spot/area lights and cameras. Armatures,
skinning and animation are not converted yet. Blender watts have no exact equivalent in the
engine's unitless light intensity: tune with `--light-scale` (default 0.5) and `--sun-scale`
(default 1.0). Engine textures clamp rather than tile, so tiled UVs and Mapping nodes warn.

## Materials

A renderer's `material:` takes any of three forms:

```yaml
material: materials/brick                                   # a shared material
material: { base: materials/brick, albedo: { r: 0.8, g: 0.35, b: 0.25 } }   # shared + overrides
material: { albedo: { r: 1.0, g: 0.0, b: 0.0 }, roughness: 0.4 }           # inline
```

| Material | What it is |
| --- | --- |
| `default` | neutral light-grey dielectric |
| `plastic` | glossy off-white; tint with an `albedo` override |
| `rubber` | dark red, fully matte |
| `concrete`, `stone`, `sand` | rough greys / lake-bed sand |
| `wood`, `wood_crate` | unfinished mid-brown / light crate pine |
| `brick` | albedo + normal + metallic-roughness maps (`textures/brick_*.png`) |
| `steel`, `chrome`, `gold`, `copper` | metals: brushed, mirror, polished, satin |
| `ice` | glossy opaque blue-white |
| `glass`, `frosted_glass` | BLEND + refraction, clear / rough (needs `render.transparency_enabled`) |
| `emissive` | warm self-lit glow |
| `foliage` | CUTOUT leaf card on the `foliage` surface shader (wind sway) |
| `water` | translucent refractive surface for a `WaterBody` |
| `prototype_grid` | 1 m blockout grid, `triplanar` in world space |
| `triplanar_test` | the brick maps on the `triplanar` surface shader |

Physics materials (`physics_materials/`) share names where both exist (`concrete`, `wood`,
`rubber`, `ice`), so a collider and its renderer can be matched by name.

## Triplanar surface shader

`shader: triplanar` ([shaders/triplanar.frag](shaders/triplanar.frag)) projects every material
map along X, Y and Z and blends them by the surface normal instead of reading mesh UVs -- even
texel density on stretched or UV-less meshes, and seamless joins between neighbouring objects.

```yaml
shader: triplanar
shader_params: [tiling, sharpness, space, normal_strength]
```

- `tiling` -- texture repeats per unit (default 1).
- `sharpness` -- blend exponent; higher narrows the seams between projections (default 4).
- `space` -- `0` world: the texture stays put in the world and keeps its real size at any object
  scale. `1` object: it rides with the object, following its position, rotation and scale.
- `normal_strength` -- scales the normal map's tilt (default 1).

It is for OPAQUE materials: shadow passes use the stock shaders, so a CUTOUT triplanar material
would cast its mesh-UV silhouette. The kitchen_sink test scene (`tests/fixtures/scenes/kitchen_sink`) shows both spaces side by side
(`triplanar_world`, `triplanar_local`).

## Impostor surface shader

`shader: impostor` ([shaders/impostor_surface.glsl](shaders/impostor_surface.glsl)) draws a unit
quad as a billboard of the INSTANCE it is drawn for: standing on the instance's own up axis,
turned about it to face the camera, wearing the atlas view baked from nearest the camera's side.
Nothing authors a material on it. The instance painter makes one for every prototype that sets
`impostor_start`, from an atlas it bakes itself -- see
[src/toyengine/instance/README.md](../src/toyengine/instance/README.md)'s *Impostors*.

```yaml
shader: impostor
shader_params: [half_width, height, pivot, views]   # the baked quad, object units, and the atlas's view count
alpha_mode: CUTOUT                                  # the albedo map's alpha is the silhouette
```

It is an OPAQUE-domain shader with no shadow entry points: an impostor does not cast.

## Tessellation and displacement

Any `MeshRenderer` can subdivide on the GPU near the camera (Unity's tessellation option): each
triangle splits until its edges are about `tess_edge_pixels` on screen, up to `tess_max_factor`
times per edge, and is drawn as authored past `tess_max_distance` metres.

```yaml
- type: MeshRenderer
  mesh_path: my_grid
  material: { base: materials/sand, texture_displacement: textures/dunes_height.png, displacement_scale: 0.9 }
  tessellation: true
  tess_edge_pixels: 6
  tess_max_factor: 16
  tess_max_distance: 60
```

What moves the new vertices: the material's displacement map (along the normal) and its surface
shader's vertex hook (water's waves, foliage's sway, deep snow). Shadows tessellate the same way.
Start from a mesh with some density of its own (the cap is 64 splits per edge) and real 0..1 UVs.
Water too: set it on the WaterBody's MeshRenderer (`water_quality` low / medium gate it off, see
`toyengine/water/water_settings.h`). `scenes/rendering/tess_demo` shows both; `tools/gen_displacement_maps.py` makes height maps.

## Snow

With the weather snowing below freezing, `snow_cover` builds up (and melts when it warms; see
[toyengine/weather](../src/toyengine/weather/README.md)). Two looks follow it:

- **Cover layer** -- every opaque material gathers snow on its open, up-facing surfaces (nothing
  under a roof: the precipitation map decides). `snow: false` on a material opts it out.
  `render.snow_cover_override` forces the amount (scenes without weather, tests).
- **Deep snow** -- `shader: snow` on a ground mesh raises it by up to the weather's
  `snow_max_depth`, and objects carve trenches in it: a `SnowDeformer` component (radius, depth,
  falloff), or every Rigidbody with the weather's `snow_auto_deformers: true`. Falling snow fills
  trenches back in. Give that renderer tessellation so the 10 cm trench cells have vertices.
  Gameplay reads the same snow through `toy::world::find_snow(scene)->depth_at(xy, ground_z)`.

`scenes/effects/snow_demo` is the bench for both: its weather cycles bare -> snowing -> thaw, a
sled and a ping-ponging sphere plough trenches that fill back in, and the player leaves
footprints. `scenes/effects/weather_demo`'s snow field (x = 80; Preview snow) shows them
alongside the rest of the weather.

## Scene settings

A scene can override config.yaml's `render` and `physics` keys for itself:

```yaml
scene:
  scene_name: night_market
  settings:
    render: { sky_intensity: 0.3, fog_density: 0.06 }
    physics: { gravity: { x: 0.0, y: 0.0, z: -4.0 } }
```

Whichever scene is active runs with config.yaml plus its overrides (render keys apply live,
physics when the scene starts); a scene without them runs with the project's settings. The
layering is done on the documents, so quality presets resolve as if the keys were in
config.yaml. Startup-only render keys (resolution, shadow-map sizes...) can't vary per scene.
In the editor, editing a Render / World / Physics setting while a scene is open writes such an
override -- the row is tinted -- and right-click reverts it or applies it to config.yaml.

`settings.weather` is the scene's weather and time of day (not a config.yaml section): see
[toyengine/weather](../src/toyengine/weather/README.md). While it is enabled it drives the sky,
ambient and fog render keys, which the editor then shows locked.

## UI assets

Game UI is drawn in immediate mode (`libs/uicoopa/uicoopa/immediate/`): a screen declares
itself from the game's state once per frame, so there is no widget tree in a scene and nothing
to bind by name. Two kinds of file support it.

### Panel assets -- `ui/<name>.yaml`

A form: tabs of labelled rows, plus an optional button strip. `toy::ui::PanelScreen` draws it,
so a settings screen or a pause menu needs no C++ at all:

```yaml
title: Settings
anchor: Center
size: [720, 520]
closable: true
tabs:
  - name: Audio
    rows:
      - { kind: slider, label: Master volume, bind: audio.master, min: 0, max: 1 }
      - { kind: toggle, label: Subtitles,     bind: ui.subtitles }
buttons:
  - { label: Close, action: close }
```

Place one in a scene as a component, not a prefab:

```yaml
- type: PanelScreen
  panel: ui/settings
```

Row kinds are `label`, `slider`, `toggle`, `int`, `combo`, `button`, `separator` and `spacer`.
A row's `bind` key reads and writes `toy::io::UserSettings`, which persists between sessions;
a game that wants a row to drive something of its own registers a provider for that key
(`PanelScreen::bindings().provide()`) and the row goes through it instead. A `button` row
reports its `action` through `bindings().on_action()`.

Anything a row list cannot express -- a HUD, a hotbar, an inventory, a nameplate -- is a C++
`toy::ui::ImmScreen` subclass instead (`toyengine/ui/README.md`), which is a single `draw()`
override. The engine ships `DemoHud`, `WorldLabel`, `ScreenHint` and `PanelScreen`.

### Placement overrides -- `ui/<screen_name>.tune.yaml`

A C++ screen states a default box for each panel it draws. An entry here overrides that
default by name, so a HUD can be moved and resized without touching the `.cpp`:

```yaml
vitals:
  anchor: TopLeft     # TopLeft TopCenter TopRight MiddleLeft Center
  pos:  [24, 24]      # MiddleRight BottomLeft BottomCenter BottomRight
  size: [300, 76]
```

`pos` is in UI space (+Y **down**) and moves the box, not the anchor, so a right- or
bottom-pinned panel insets with a negative component. `ui/demo_hud.tune.yaml` is the worked
example. Every key is optional; a missing file just means the code defaults are used.

### UI themes -- `ui/themes/<name>.yaml`

The look of every panel, button, slider and field (the widget `Style`: metrics and colours),
plus the roles only a game knows -- which colour health is, what an empty inventory slot looks
like (the `bars`, `slots`, `feedback` and `world` sections). `game_dark` ships. A screen picks
one with `theme_ref: ui/themes/game_dark`; `.yaml` is optional and `ui/themes/` is implied, so
`game_dark` names the same file. Edit them in the editor's **Themes** tab. These are game
assets; the editor's own chrome themes live in `editor/themes/`.

`scenes/ui/ui_demo` is the showcase: a C++ HUD, an authored panel and world-space plates over a
small scene, with `HealthDriver` owning and drawing its own health value.
