# toyengine

**A modern C++20 / Vulkan 3D game engine with a Blender-style editor.**

toyengine pairs a full-resolution deferred PBR renderer with rigid-body and cloth physics,
dynamic water, streamed procedural terrain, an interactive UI toolkit, and a native editor
that writes exactly the files the game loads. It runs on Linux and macOS (Apple Silicon,
via MoltenVK).

![A campfire at dusk: flames, lit smoke, embers, a torch trail and scattered mushrooms](docs/images/particles_demo.jpg)

<table>
  <tr>
    <td><img src="docs/images/water_demo.jpg" alt="Lake with Gerstner waves, shoreline foam, a flowing river and buoyant crates"></td>
    <td><img src="docs/images/fog_demo.jpg" alt="Volumetric spotlights in stage haze, a lantern halo and drifting ground mist"></td>
  </tr>
  <tr>
    <td align="center"><sub><b>water_demo</b>: waves, foam, a flowing river, buoyant crates</sub></td>
    <td align="center"><sub><b>fog_demo</b>: global fog, local volumes, volumetric light</sub></td>
  </tr>
  <tr>
    <td><img src="docs/images/ssr_demo.jpg" alt="Screen-space reflections across mirror, glossy and rough floor strips"></td>
    <td><img src="docs/images/water_demo_underwater.jpg" alt="Underwater fog, caustics and Snell's window"></td>
  </tr>
  <tr>
    <td align="center"><sub><b>ssr_demo</b>: Hi-Z screen-space reflections from mirror to rough</sub></td>
    <td align="center"><sub><b>water_demo</b>'s deep pool from below: absorption, caustics, Snell's window</sub></td>
  </tr>
  <tr>
    <td><img src="docs/images/terrain_demo.jpg" alt="Streamed procedural tile terrain"></td>
    <td><img src="docs/images/physics_demo.jpg" alt="Rigid-body physics arena"></td>
  </tr>
  <tr>
    <td align="center"><sub><b>terrain_demo</b>: a procedural world streamed in chunks around the camera</sub></td>
    <td align="center"><sub><b>physics_demo</b>: bounciness, friction, stacking, hinges, triggers</sub></td>
  </tr>
  <tr>
    <td><img src="docs/images/cloth_demo.jpg" alt="XPBD cloth draped over a moving ball"></td>
    <td></td>
  </tr>
  <tr>
    <td align="center"><sub><b>cloth_demo</b>: XPBD cloth draped over a moving ball</sub></td>
    <td></td>
  </tr>
</table>

## The editor

![toyengine_editor with fog_demo in Full Render and a stage spotlight selected](docs/images/editor/readme_editor.jpg)

`toyengine_editor` embeds the real engine, so its **Full Render** viewport *is* the game's
renderer. It looks and feels like Blender (keymaps, gizmos, modes, outliner) and uses a
Unity-style component model:

- **Scenes and object assets.** Hierarchy, inspector, gizmos, play / pause / step in place.
  Prefab-like object assets are instanced with `prefab:`.
- **Mesh modelling.** Edit Mode has extrude, inset, bevel, loop cut and slide, bridge,
  subdivide (including Catmull-Clark), mirror and UVs. Sculpt Mode has draw, smooth, inflate,
  grab and flatten brushes, with symmetry.
- **Material lookdev.** A shader ball, studio lighting and a turntable.
- **Render and project settings,** applied live.
- **Build** makes a standalone, signed game for this platform (a `.app` on macOS, a folder on
  Linux) in a **Development** or **Shipping** profile. See [Shipping a game](#shipping-a-game).
- Snapshot undo, hot-reloading themes and a console.

Everything it saves is plain YAML in your project's `assets/` folder, so you can hand-edit,
diff and merge it. See [src/editor/README.md](src/editor/README.md) for the full tour.

## Features

### Rendering
- **Deferred PBR pipeline.** G-buffer plus Cook-Torrance lighting with directional, point and
  spot lights, an environment and sky, and texture maps (albedo, normal, roughness, metallic, AO).
- **Shadows.** Cascaded directional shadows with texel-scaled bias, cascade blending and a far
  fade; many shadowed point and spot lights in one atlas, chosen by screen importance, with
  static casters cached per light; soft PCF, optional PCSS and single-ray screen-space contact
  shadows.
- **Screen-space effects.** Hi-Z SSR with temporal accumulation, traced SSGI colour bleed and
  GTAO-style SSAO with an Unreal-like temporal filter. The G-buffer carries per-object motion
  vectors, so the AO resolve and TAA follow moving objects instead of trailing behind them.
- **Transparency and refraction.** A forward pass for blended materials, with screen-space
  refraction and Fresnel.
- **SDF raymarching.** Signed-distance-field shapes that cast shadows and mix freely with meshes.
- **Volumetrics and fog.** Raymarched local volumes with shadowed light shafts, plus global
  height fog.
- **Post-processing.** Bloom, auto exposure, colour-grading LUTs, physically based depth of
  field, tilt-shift, and anti-aliasing (TAA, SMAA or FXAA).
- **Quality presets.** Per-feature tiers in `assets/config.yaml`. Every feature has a master
  switch, and "off" really costs nothing.
- **GPU and CPU profiler.** `PROFILE=1` writes per-feature timings to CSV, and an on-screen
  stats overlay (F3, or `debug.overlay` in `config.yaml`) shows FPS, pass timings, draw,
  physics and memory stats live.
- **Optional stylisation.** Banded cel lighting, outlines, ordered dithering and palette
  quantisation are available when a project wants them.

### Simulation
- **Rigid-body physics** ([physxcoopa](src/libs/physxcoopa)). Box, sphere, capsule and mesh
  colliders, physics materials, hinge, ball and cone-twist joints, triggers, collision layers,
  and kinematic movers and controllers. Raycasts, shape sweeps, overlaps and penetration
  queries take one `QueryFilter` (layer mask, triggers, an ignored body, a predicate).
- **Characters** ([src/toyengine/scene](src/toyengine/scene/README.md)). `CharacterController` walks a
  capsule with collide-and-slide, steps, slope limits, jumps, moving platforms and pushing, and
  can move by animation root motion. The camera follows it in a colliding third-person orbit or
  in first person.
- **Ragdolls.** `Ragdoll` turns an animated rig into jointed physics bones that go limp on demand
  and blend back into animation.
- **Cloth.** XPBD cloth that collides with the world and renders as a shaded, shadow-casting
  mesh.
- **Water** ([src/toyengine/water](src/toyengine/water/README.md)):
  - Lakes and oceans with Gerstner waves. The same wave math runs in the shader and in a CPU
    surface query, so gameplay and visuals agree.
  - Rivers whose current comes from the mesh's own slope and bends around obstacles.
  - Shoreline and contact foam, and ripple rings from anything crossing the surface.
  - `Buoyancy` makes any rigid body float, bob on waves and drift with the current.
  - Underwater, you get fog, absorption, caustics and Snell's window.
- **Procedural terrain** ([src/toyengine/world](src/toyengine/world/README.md)):
  - A seeded [mapcoopa](src/libs/mapcoopa) world with elevation, biomes and rivers.
  - Meshed in chunks on the job system and streamed around the camera.
  - Tile shapes are mesh assets, so the look changes with one line of YAML.

- **Particles** ([src/toyengine/particles](src/toyengine/particles/README.md)):
  - Unity-style modules: emission rate and bursts, shapes, forces, curl-noise turbulence,
    colour/size over life, ground collision and sub emitters.
  - Blender-style mesh emission from faces, vertices or edges, oriented to the surface, plus a
    hair-like scatter mode that places instanced meshes or surface-aligned cards over a mesh.
  - Simulated on the job system; rendered as sorted, instanced quads in the transparent pass,
    with soft depth fades and HDR glow.
  - Procedural sprites with a stylized look: flame, smoke puff, spark, ring, star and leaf.

- **Weather and time of day** ([src/toyengine/weather](src/toyengine/weather/README.md)):
  - A clock moves the sun and moon, and the sky blends through day, twilight and night palettes.
  - Weather conditions (clear, rain, storm, fog, snow, sandstorm...) blend smoothly into each
    other on a fixed, random or cycling schedule. Each condition drives the sky, ambient light,
    fog, the sun, wind and lightning.
  - Runtime rain, snow, mist and dust effects follow the camera, drift with the wind and fade
    with the blend.
  - Any component can read the weather (`toy::weather::current()`) or subscribe to its signals.
    `WeatherReactor` switches lamps, fires and effects with no code.
  - The whole thing is edited per scene in the editor's World tab.

### UI and scenes
- **UI toolkit** ([uicoopa](src/libs/uicoopa)). Panels, text, buttons, sliders, progress bars,
  layouts and masks. Use it as a crisp screen-space HUD, or on world-space canvases that
  billboard or sit in 3D and stay clickable.
- **Data-driven scenes.** YAML scenes, object assets and shared material assets. Every loader
  also reads binary `.caml`, so a packaged project needs no path rewriting.
- **Components.** Cameras (orbit, fly, tracking, first person), movers, skinned meshes, a
  multithreaded job system and named input actions.
- **Animation** ([src/toyengine/anim](src/toyengine/anim/README.md)). Keyframed and
  procedural clips with crossfades, timeline events (footsteps), root motion, and two-bone,
  look-at and foot-placement IK.
- **Async scene loading** ([src/toyengine/core](src/toyengine/core/README.md)). The next scene builds
  in the background behind a fade or a loading screen with a progress bar; `SceneLink` doors
  change levels with no code.
- **Save games** ([src/toyengine/save](src/toyengine/save/README.md)). Named slots in the player's data
  folder with a sidecar for slot menus, atomic writes, encoded in shipping builds. The engine
  decides where saves go; the game decides what is in them, through save/load signals, per-object
  `ISaveable` components keyed by `SaveId`, and version migrations. F5 / F9 quick-save and load.

### Audio
- **Mixer and 3D sound** ([sfxcoopa](src/libs/sfxcoopa)). WAV and MP3 clips, buses
  (Master > Music / SFX / UI), binaural panning, distance falloff and doppler.
- **Scene components.** `AudioSource` (2D or positioned, `play_on_start`, loop) and
  `AudioListener`. Without a listener, the main camera hears. `VolumeBinding` connects a
  settings-menu slider to a bus and remembers the player's choice.
- **Music** ([music_player.h](src/toyengine/audio/music_player.h)). Equal-power crossfades between
  tracks, playlists that hand off on their own as a track ends, pause/resume fades, and a
  push/pop stack for temporary tracks (zones, boss fights) that resumes the music underneath
  where it stopped. Music carries over scene changes. Scene side: `MusicPlaylist`, `MusicZone`,
  `MusicOnSignal`, `MusicStatusText`; code side: `engine.audio().music().play("battle", 1.5f)`.
- **Demo.** `audio_demo`: the music system, 3D sources around the listener (compass beacons, an
  orbiting doppler drone, distance rolloff, head-locked pings) and UI sounds.
- **From code.** `engine.audio().play_oneshot("audio/hit.wav")`, `set_bus_volume()` and
  `pause_all()`. UI sounds (`UiSoundPlayer`) share the same mixer.
- Headless runs and tests use a null device, so they never take over the sound card.

## Getting started

This walks you from a fresh clone to your own project running its first scene.

### 1. Clone

The coopa libraries live in [`src/libs/`](src/libs/), committed in this repository, so a plain clone
is a complete checkout:

```bash
git clone git@github.com:cooparobla/toyengine.git
cd toyengine
```

### 2. Build the engine, editor and hub

**Linux.** You need the Vulkan loader and headers, `glslc`, GLFW, OpenSSL, CMake and a C++20
compiler. On Debian/Ubuntu:

```bash
sudo apt install cmake g++ pkg-config libvulkan-dev glslc libglfw3-dev libssl-dev libzstd-dev \
    vulkan-validationlayers   # optional, for debug builds
```

zstd is downloaded if missing. The first configure needs network access (meshoptimizer, SMAA).
If `glslc` isn't found, configure only warns and the build has no shaders, so check for
`GLSLC` in the configure output.

**macOS (Apple Silicon).** Run `tools/setup_macos.sh` once. It installs MoltenVK, the Vulkan
loader, validation layers, `glslc` and GLFW through Homebrew.

Then, on either platform:

```bash
./build.sh
```

This builds the demo player (`build/toyengine`), the editor (`build/toyengine_editor`) and the
project launcher (`build/toyengine_hub`), configuring `build/` on the first run. `./build.sh
tests` builds the test runners, `./build.sh editor` (or any CMake target name) builds just one,
and `./build.sh --help` lists the rest. It keeps the job count at 4, which is what a 16 GB
machine survives; `cmake -B build && cmake --build build -j` does the same thing by hand.

On macOS, `tools/toyhub app` also installs a **toyengine Hub** app in `~/Applications` that
launches this build.

### 3. Create a project in the hub

```bash
./build/toyengine_hub
```

Click **New project** and fill in:

- **Name**: the project's folder name, in snake_case (`My Game` becomes `my_game`).
- **Location**: the folder to create it in.
- **Engine**: choose **Linked to a local toyengine checkout** and leave it pointing at this
  clone. The project then builds against your working tree, so nothing needs pushing first.
  (**Pinned** clones the engine at a pushed commit instead, which makes a project reproducible
  on any machine. See [Projects](#projects).)

The hub creates `<location>/<name>` from the [project template](templates/project/), links the
engine into it, and lists it:

![The toyengine hub listing a new linked project](docs/images/getting_started_hub.jpg)

### 4. Build it and run the starter scene

Click **Open**. A project that has never been built is built first, with the output streaming
into the hub's log drawer. That first build compiles the engine, so it takes a few minutes.
The project's own editor then opens. On first open it creates the project's `assets/`, with a
starter scene, `main`: a camera, a sun, a ground plane and a cube.

![The editor on a new project's starter scene](docs/images/editor/getting_started_editor.jpg)

Press **Play** (the ▶ in the top bar) to run the scene inside the editor, using the game's own
renderer. To run the game itself, use the project's scripts:

```bash
cd <location>/my_game
./run.sh            # the game, on its default scene (assets/scenes/main)
./editor.sh         # the editor again, without the hub
./build.sh          # rebuild the game and editor from the command line
```

From here, add scenes and objects in the editor and C++ components in `src/`. After changing
`src/`, use **Build > Refresh** (**Shift+Ctrl+B**) in the editor to rebuild the game and the
editor. [Projects](#projects) describes the project layout, and
[Shipping a game](#shipping-a-game) covers making a standalone build.

## Exploring the engine repo

The engine repository runs on its own, with one demo scene per area in [`assets/scenes/`](assets/scenes/)
(`<area>/<name>_demo/`).

### Run a demo

```bash
./build/toyengine                  # the default scene from assets/config.yaml (character_demo)
./build/toyengine particles_demo   # or any scene under assets/scenes/ by name
./build/toyengine path/to/scene.yaml
```

| Scene | What it shows |
|---|---|
| `character_demo` | The default: a third-person mannequin (WASD, Space, Shift) on stairs, ramps, platforms and crates; foot IK; F5 / F9 save and load; ragdolls tumbling down stairs, and R to ragdoll the player |
| `ik_character_demo` | The same bench with a fully IK player: clips key only IK targets; a chain spine, two-bone limbs and a look-at head pose every bone |
| `loading_demo` | Doors that load a heavy scene in the background behind a loading screen or a fade |
| `animation_demo` | Clip-driven rigs: an object-hierarchy robot arm, a skinned tentacle, a bouncing ball, two-bone and look-at IK; a field of 50 skinned tentacles behind them |
| `particles_demo` | A campfire at dusk: flames, lit smoke, embers, a torch trail, mesh scatter, 100k GPU sparks |
| `weather_demo` | A hamlet through a fast day and changing weather: rain, fog, storms, lamps at night; a snow field to the east |
| `fog_demo` | Global fog, local fog volumes, volumetric spot and point lights; look toward the sun |
| `shader_demo` | The material and lighting looks side by side: per-material toon (cel) shading against its PBR reference, ringed by stations for emissive/bloom, AO, tessellation, foliage, SSR/SSGI, glass, SDFs, water, triplanar and volumetrics |
| `moebius_demo` | A Jean "Moebius" Giraud pen-and-ink look: toon fills, ink contours and luminance-keyed crosshatching over a desert mesa, a figure, a buggy and a stone arch |
| `ssr_demo` | Screen-space reflections (and SSGI) across mirror, glossy and rough surfaces |
| `sky_demo` | The physical sky and a cloud layer through a full day, moon and stars |
| `clouds_demo` | Low volumetric clouds over a village from a high camera; switch `cloud_type` to flat for toon clouds |
| `motion_blur_demo` | Velocity-buffer motion blur on moving and spinning objects |
| `tess_demo` | Camera-adaptive tessellation: displaced dunes, and a coarse sea that keeps its waves, with buoys |
| `water_demo` | Lake, river, foam, ripples, buoyant crates, a raft and a circling boat; a deep pool for the underwater look |
| `water_stress_demo` | Benchmark: a 1 km ocean, distant lakes and 200 buoyant crates |
| `terrain_demo` | Streamed procedural world in styled, smooth tiles. WASD moves the focus, Tab/Shift change height |
| `heightmap_terrain_demo` | A sculpted 1 km valley: eight splat-painted layers, grass/pines/bushes/boulders, a lake |
| `unified_terrain_demo` | One generated world, three interchangeable terrain flavours (voxel tiles, soft tiles, heightmap) switchable at runtime from a panel |
| `dig_demo` | Runtime terrain editing: left-drag digs the outlined tiles and the sea, a lake or a river runs into them (ctrl raises) |
| `destruction_demo` | Mesh destruction: a box, sphere, barrel, boulder and mushroom broken into Voronoi chunks by dropped weights |
| `physics_demo` | Restitution, friction, stacking, joints, triggers, kinematic platforms |
| `cloth_demo` | XPBD cloth draped over a moving ball |
| `nav_demo` | Navigation: A* over two floors and a 144-mob flow-field crowd |
| `nav_stress_demo` | Benchmark: 246 agents over a 400 m world on hierarchical flow fields |
| `ui_demo` | World-space canvases (a clickable Heal button), a themed nameplate and the game HUD |

Default controls: the mouse orbits the camera (the cursor is captured), the scroll wheel zooms,
and Esc quits.

### Open the editor on the engine repo

```bash
./build/toyengine_editor                       # most recent project, else this repo's assets/
./build/toyengine_editor path/to/project       # any folder containing assets/
./build/toyengine_editor --new-project ~/game  # scaffold a new project with a starter scene
```

### Write a scene by hand

Scenes are a tree of objects with components. The engine is **Z-up**, in metres.

```yaml
scene:
  scene_name: hello
  root_objects:
    - name: camera
      components:
        - type: Transform
          position: { x: 0.0, y: -10.0, z: 6.0 }
          rotation: { x: 68.0, y: 0.0, z: 0.0 }
        - type: Camera
          main: true
          fov: 50.0
    - name: sun
      components:
        - type: Transform
        - type: DirectionalLight
          direction: { x: -0.35, y: -0.45, z: -0.82 }
          cast_shadows: true
    - name: ball
      components:
        - type: Transform
          position: { x: 0.0, y: 0.0, z: 4.0 }
          scale: { x: 0.5, y: 0.5, z: 0.5 }
        - type: MeshRenderer
          mesh_path: sphere
          material: { albedo: { r: 0.8, g: 0.3, b: 0.2 }, roughness: 0.4 }
        - type: SphereCollider
          radius: 1.0
        - type: Rigidbody
          mass: 1.0
```

The scenes in [`assets/scenes/`](assets/scenes/) are heavily commented and are the best
reference for every component. Rendering is configured in
[`assets/config.yaml`](assets/config.yaml), with a comment on every key.

## Projects

A game lives in its own **project** folder, which builds this engine from
`<project>/.libs/toyengine` alongside the project's own C++ and assets.
[Getting started](#getting-started) creates one with the hub; `tools/toyhub` does the same from
the command line:

```sh
tools/toyhub new ~/Games/my_game --link    # or: --ref <pushed commit>; default pins this HEAD
                                           # (toyhub add <folder> adopts an existing folder)
cd ~/Games/my_game
./build.sh                                 # game (build/my_game) + editor (build/my_game_editor);
                                           # later rebuilds: the editor's Build > Refresh
./editor.sh                                # first open creates assets/
./run.sh [scene]                           # HEADLESS=1 MAX_FRAMES=600 ./run.sh for no window
./package.sh dev                           # standalone game: build/dist/development/
./package.sh ship                          # Release, encoded, signed (+ notarized): build/dist/shipping
```

A project contains:

| Path | What |
|---|---|
| `<target>.toy` | The project file (YAML): `target` (the executable name) and `engine:`, which holds `source` (`git@github.com:cooparobla/toyengine.git`), `ref` (the commit, tag or branch the engine is at), `link` (where the engine is: absolute for a checkout shared with other projects, project-relative for one of the project's own) and, for an own engine, `mode` (`worktree` / `own`) and `branch`. |
| `assets/` | The project's content. It sits over this repo's `assets/`, which is the fallback for shaders, fonts, shared meshes and materials. `assets/shaders/*` compile with the engine and gfxcoopa shader headers on the include path. |
| `src/` | C++ compiled into both the game and the editor, so the editor's Play runs it. Register components with `TOY_MODULE` ([`src/toyengine/core/module.h`](src/toyengine/core/module.h)). Describe them to the inspector with `register_component_schema()` under `#if TOY_EDITOR`. `src/main.cpp` replaces the game's `main`. Engine code is a compiled library, so changing it means editing (or forking) the engine checkout. |
| `.libs/toyengine` | Where the build finds the engine. `setup.sh` clones it at `engine.ref`, or symlinks it to `engine.link`. Git-ignored -- never put a checkout you care about here: `clean.sh --all` removes this whole tree. |
| `engine/` | An engine of the project's **own** only: a git worktree of a toyengine checkout, or the project's own clone. `.libs/toyengine` symlinks it. A git checkout in its own right, so it is git-ignored in the project and committed in the engine's history, not the project's. |
| `setup.sh build.sh run.sh editor.sh package.sh clean.sh` | The project's scripts (from [`templates/project/`](templates/project/)). |
| `build_settings.yaml` | Build Settings: product name, version, bundle id, signing. Written by the editor; never shipped. |

There are three ways a project can get its engine, all of them the `engine:` block in its
`.toy` and all materialised by its `setup.sh`:

| Mode | `.toy` | `.libs/toyengine` | Use it when |
|---|---|---|---|
| **linked** | `link:` an absolute path | symlink to that checkout | working on the engine and a game together -- the default. Builds this working tree directly, uncommitted edits in the engine and `src/libs/` included. Every linked project on the machine shares it, so an engine edit for one game is an edit for all of them. |
| **worktree** | `link:` a project-relative path, `mode: worktree`, `branch:` | symlink to a git worktree in the project | the game needs engine changes of its own and the engine checkout is on this machine. `toyhub worktree <dir> [--branch B]` adds `engine/` as a **git worktree** of this checkout on a branch named after the project, so engine work is committed in the engine's own history, pushed and merged like any other branch, and invisible to every other project until it is. A worktree shares the checkout's object store, so it costs no second clone. |
| **own** | `link:` a project-relative path, `mode: own` | symlink to a clone in the project | the project has to build on a machine with no toyengine checkout. `toyhub own <dir> [--ref R]` pulls the project's own clone into `engine/` (from this checkout when there is one, so commits that are not pushed yet come along, with `origin` left pointing at `engine.source`). |

A `.toy` with no `link:` at all is the one remaining shape without an engine of its own: `setup.sh`
clones `engine.ref` into `.libs/toyengine`, and `toyhub upgrade <dir> [--ref R]` re-pins it. The
three modes above are what `toyhub new`/`add` and the hub offer.

Everything a project builds goes into its own `build/`, compiled shaders included
(`build/shaders/`), so building one never writes into the engine checkout or its `build/`.

`toyhub link|worktree|own <dir>` switches between the modes, and the hub offers the same three on
a project row's menu. Switching is one step: the mode the project is in now is dismantled first
-- a clone in `.libs/`, an engine worktree (removed from the checkout that owns it, where its
branch and every commit on it stay), an own clone, an engine a `toyhub` old enough to have
vendored submodules left behind (its worktree, `.gitmodules` stanza, index entry and
`.git/config` section) and a stale `.libs/toyengine` symlink all go, as do `build/` and
`build-*/`, whose CMake cache remembers the old engine path. Uncommitted work in the engine being
removed stops the switch and is named; `--force` throws it away.

An engine of the project's own is deliberately *not* placed at `.libs/toyengine`: that path is
`clean.sh --all`'s to delete and `setup.sh`'s to `git checkout`, either of which would eat
uncommitted engine work. The symlink keeps it in link mode, where `setup.sh` only ever re-runs
`ln`. It is a git checkout in its own right, so the project git-ignores `engine/` and records it
in the `.toy` instead; a fresh clone of the project gets it from `setup.sh`, which clones
`engine.source` at `engine.branch` or `engine.ref`.

When a project's build is broken and it won't open, `toyhub rebuild <dir>` (the hub's
**...** > **Rebuild (clean)**) removes its build output and builds it again. The CMake side is [`cmake/ToyProject.cmake`](cmake/ToyProject.cmake)
(`toyengine_add_project()`). When `.libs/toyengine` is not the top-level build, it adds only the
engine; its own tests and tools are skipped.

### Shipping a game

**Build** in the editor's **Build** menu (or `./package.sh dev|ship`, or
`toyengine_editor <project> --build dev|ship [--out <dir>]`) makes a game that runs from
anywhere. It doesn't need this repo, Homebrew or the Vulkan SDK on the player's machine.

| | Development | Shipping |
|---|---|---|
| Compiled | the editor's own build tree, incrementally | a separate Release tree, `build-ship/`, with `TOY_SHIPPING=ON` |
| Assets | plain YAML | encoded `.caml` (the key can be compiled in) |
| Debug hooks | `HEADLESS`, `SCENE`, `CAPTURE_*`, validation layers... | all off; no screenshot on exit |
| macOS signing | ad-hoc | Developer ID + hardened runtime, notarized and stapled (ad-hoc if no identity is set up) |
| Archive | none | `.zip` (and optionally a `.dmg`) / `.tar.gz` |

What the build contains:
- **macOS.** A `.app`. It bundles GLFW, libcrypto, the Vulkan loader, MoltenVK and its ICD
  manifest under `Contents/Frameworks`, and every library path is rewritten to `@rpath`.
- **Linux.** A folder with `lib/` (`$ORIGIN/lib`) and a launcher. It uses the system's Vulkan
  loader and drivers.
- **Assets.** The project's assets are merged with the engine's runtime files (shaders from
  every library, fonts, UI themes and default sounds).
- **Logs and crashes.** The packaged game writes its log and crash reports to
  `~/Library/Logs/<bundle id>/` (Linux: `$XDG_STATE_HOME`).
- **Player data.** Player settings go in `~/Library/Application Support/<bundle id>/`.

Per-project choices live in `build_settings.yaml` (**Build > Build Settings...**). It holds
the product name, version, bundle id, icon, signing identity and notary profile, and it is
never shipped. To notarize, store your App Store Connect credentials once with
`xcrun notarytool store-credentials <profile>`, then put that profile name in Build Settings.
Builds target the machine you build on. There is no cross-compiling.

### toyengine Hub

`build/toyengine_hub` (source in [`src/hub/`](src/hub/)) is a small launcher that lists, creates, adds,
opens, re-pins and removes projects. It is drawn with the editor's UI and themes
and calls `tools/toyhub` for everything. Build output streams into its log drawer.

- A project's name is always its folder's name. **New project** takes a name and a location and
  creates `<location>/<name>`. **Add** takes any folder. A folder that already has a `.toy` is
  listed as it is. One without a `.toy` is set up as a new project in place, and no existing file
  is overwritten. Both ask for the project's options: the engine (**Pinned** to a commit, or
  **Linked** to any local toyengine checkout) and whether to fetch or link the engine now.
- **Open** opens the project in its editor. A project that has never been built is built
  first, with the output in the log. After that, building is the editor's job: **Build >
  Refresh** (**Shift+Ctrl+B**) rebuilds the game and editor after `src/` changes and offers to
  relaunch the editor.
- The **...** menu has Open in Editor, Reveal in Finder, re-pin or link the engine, and **Remove
  Project...**. Remove asks first, then either moves the folder to the Trash (`toyhub delete`) or
  only removes it from the list.
- Nothing is auto-detected. The hub lists only the projects you created or added through it or
  `toyhub`. The engine checkout itself is never a project.
- The hub keeps its data in `~/.toyengine/`: `projects.yaml` (the list, shared with `toyhub`) and
  `settings.yaml` (its theme, `blender_dark` by default, separate from the editor's).

```sh
cmake --build build --target toyengine_hub && ./build/toyengine_hub
tools/toyhub app        # macOS: ~/Applications/toyengine Hub.app (a launcher for that build)
tools/toyhub install    # ~/.local/bin/toyhub for the CLI
tools/toyhub list       # listed projects (~/.toyengine/projects.yaml)
```

## Testing and headless runs

```bash
ctest --test-dir build -j4                         # engine + editor suites
ctest --test-dir build -L unit -j4                 # the fast tier (also: -L gpu, -R <suite>)
./build/tests/toyengine_tests --list               # suites and their tests
./build/tests/toyengine_tests --suite water_waves  # one suite
./build/tests/toyengine_editor_tests --suite undo_stack
```

Render tests use a never-mapped window, so a full run is invisible on your desktop. You can
also script the engine:

```bash
HEADLESS=1 MAX_FRAMES=600 ./build/toyengine terrain_demo   # benchmark, then save output/frame.png
ONESHOT=1 ./build/toyengine                                # render one frame and exit
HEADLESS=1 PROFILE=1 MAX_FRAMES=600 ./build/toyengine      # per-feature timings -> output/profile.csv
```

`FIXED_DT`, `NO_INPUT`, `CAPTURE_FRAMES`, `SCENE` and `CONFIG` make captures reproducible. See
the docs on `Engine::run()` in [src/toyengine/core/engine.h](src/toyengine/core/engine.h).

## Project layout

```
src/toyengine/
├── core/       Engine, AppConfig, scene loading, branding -- the composition root
├── io/         the leaf utilities every layer may use: runtime paths, the .caml container,
│            YAML read helpers, the user's settings file
├── render/     the render pipeline, its config, profiler, and passes/
├── scene/      gameplay components: camera controller, movers, cloth & skinned renderers
├── world/      streamed procedural tile terrain and heightmap terrain, snow
├── mapgen/     MapGenerator: a mapcoopa MapConfig, the MapGraph it makes, and applying it
├── water/      WaterBody, Buoyancy, WaterSystem
├── weather/    weather conditions, the atmosphere model, the sky
├── env/        local environmental influences: the EnvField every wind reactor samples
├── particles/  ParticleSystem, LightFlicker, the particle simulation
├── fire/       authored flames, and fire that spreads through vegetation
├── instance/   painted object instances: brush-placed props, instanced draws, streamed collision
├── anim/       scene animation: clip states, crossfades, the string-keyed property registry
├── rig/        skeletal animation: RigAsset, the live Rig, SkeletalAnimator, bone-space IK
├── cloth/      garment cloth on an animated rig, blended against its own skinning
├── hair/       hair and fur grown from a scalp mesh's faces, shaped by guide curves
├── curve/      authored Bezier paths: CurveData and every function that reads one
├── nodegraph/  the node-graph machinery itself: types, sockets, validation, evaluation
├── procgraph/  procedural graphs baked into an object subtree, one consumer of nodegraph/
├── audio/      the audio system, buses, music; the components that need them
├── destruct/   Voronoi mesh fracture (pure CPU, no scene or GPU)
├── item/       inventories and hotbars: the model a UI only visualises
├── save/       save slots, ISaveable, the save/load system
├── debug/      the F3 stats overlay and the game-facing watch/text API
└── ui/         UI asset helpers: open/close a screen, UiController widget bindings
src/editor/         toyengine_editor: app & panels, documents & undo, schemas, mesh modelling,
                viewport tools, terrain brushes, build & packaging
src/hub/            toyengine_hub: the project launcher (a GUI over tools/toyhub)
src/tests/          the test suites: engine/ and editor/, each unit / gpu / extended
tools/          asset generators (gen_*.py), toyhub, the icon exporter, profiling helpers
python/         toyproject: a uv project whose library WRITES a project's assets -- the YAML
                and PNG the engine loads. It never talks to the engine
configuration/  root_directory.h.in, the configure_file input that exports PROJ_DIR
templates/      project/: the files `toyhub new` / `toyhub add` create a project from
cmake/          ToyProject.cmake: toyengine_add_project() (game + editor for a project dir)
assets/         config.yaml, scenes, meshes, materials, textures, shaders (every one the engine loads), fonts
docs/           hand-written guides (e.g. ambient lighting); docs/images holds these screenshots
plans/          design records for larger pieces of work
src/libs/           tracked content, committed with the engine: libcoopa (scene graph, assets, jobs),
                gfxcoopa (Vulkan), physxcoopa (physics), sfxcoopa, uicoopa (UI),
                mapcoopa (world gen), caml
```

Each module has its own README with the details.

`src/toyengine/` and `src/editor/` are compiled once, as the static libraries `toyengine::engine` and
`toyengine::editor`. The rule is that **a header declares and its `.cpp` beside it holds the
bodies**, along with the includes only those bodies need — so a game, editor or test source
compiles only its own code, and editing an engine `.cpp` rebuilds that one file and relinks.
The `src/libs/` libraries are header-only.

Three deliberate exceptions:

- **Hot math headers** stay fully inline — `toy_render_math.h`, `particle_math.h`,
  `water_waves.h`, `tile_topology.h` and friends are pure functions over plain data, with no
  Vulkan and no scene, and they are unit-tested directly.
- **Templates and `constexpr`** have to be, as everywhere.
- **`src/hub/`** is header-only, because it has exactly one translation unit (`hub.cpp`).

`src/editor/app/ui/*.inl` is a fourth case and a known wart rather than a convention: panel
declarations are `#include`d inside `EditorApp`'s class body. See
[`src/editor/app/README.md`](src/editor/app/README.md).

## Platform notes

- **macOS.** Use the plain CMake path; `cbuild`/`cplay` are Linux-only workspace tools.
  - Plain `cmake -B build` configures a Release build here. Pass `-DCMAKE_BUILD_TYPE=Debug`
    to get validation layers.
  - MoltenVK has no MAILBOX present mode, so presentation is always FIFO.
  - Seeded worlds are byte-identical to Linux. mapcoopa ships its own libstdc++-exact random
    and sort functions and builds with `-ffp-contract=off`.
- **SMAA lookup textures** are fetched at configure time unless `SMAA_TEXTURES_DIR` points at
  a checkout.
- **Working inside `src/libs/`.** Each library still builds standalone in place, and editing one is
  an ordinary commit in this repository. Each library's own repo at `cooparobla/<lib>` stays its
  home for other consumers; `git subtree push --prefix=src/libs/<lib> <url> main` sends changes
  back to one and `git subtree pull` brings theirs in. A toyengine build compiles every shader -- the libraries' too -- into its own
  `build/shaders/<target>/`, never next to the sources; a library's standalone build still
  compiles in place (and uicoopa's commits its `.spv`).

## Documentation

- Per-module READMEs: [core](src/toyengine/core/README.md), [io](src/toyengine/io/README.md),
  [render](src/toyengine/render/README.md),
  [scene](src/toyengine/scene/README.md), [particles](src/toyengine/particles/README.md),
  [world](src/toyengine/world/README.md), [water](src/toyengine/water/README.md),
  [editor](src/editor/README.md), [assets](assets/README.md).
- [`docs/editor/`](docs/editor/README.md) is the editor's user manual.
- [`docs/`](docs/) holds hand-written guides to specific engine behaviour.
- `.docs/` is the generated HTML API reference, built from in-source docstrings with
  `coopadocs build`.
