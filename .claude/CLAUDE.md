# toyengine -- notes for agents

## Building and testing during changes

The engine (`src/toyengine/`) and editor (`src/editor/`) are static libraries; `src/libs/` is header-only.
A targeted rebuild is cheap, a broad one is not -- keep both rare and narrow.

| Change | Typical rebuild |
|---|---|
| an engine/editor `.cpp` | ~5 s |
| a test `.cpp` | ~10 s |
| a header `engine.h` / `editor_app.h` pulls in | ~2 min (~40 files) |
| everything, clean | ~7.5 min |

**Use ccache.** Both build trees compile the same engine sources (a game project does
`add_subdirectory(.libs/toyengine)`, so `habitat/build/` has its own copy of all ~101 engine
objects), and the widely-included headers -- `toy_render_config.h`, `light_data.h`,
`toy_render_pipeline.h` -- invalidate nearly every TU when touched. ccache turns the second
compile of an unchanged TU into a copy, which is most of what these rebuilds are.

**Setup is already done -- do not redo it.** `max_size = 150G` lives in
`~/.config/ccache/ccache.conf`, which is global and therefore covers every tree, and both live
build trees (`toyengine/build`, `habitat/build`) already carry the launcher. Verify rather than
assume, per tree, in one command:

```bash
grep -m1 CMAKE_CXX_COMPILER_LAUNCHER build/CMakeCache.txt   # want: =ccache
```

If it prints nothing, add the launcher **in place** -- never by wiping the tree:
`cmake -B build -DCMAKE_CXX_COMPILER_LAUNCHER=ccache` reconfigures and keeps every existing
object. A reverted edit, a branch switch, or the same header touched twice then come back from
the cache instead of recompiling. A brand-new tree (a fresh game project) needs the flag on its
very first `cmake -B`, or its ~101 engine objects compile from scratch for nothing.

**Do not read the hit rate as a score.** A long run of misses is the *correct* result while you
edit a widely-included header -- every one of those TUs genuinely changed. Two numbers do mean
something:

```bash
ccache -s                       # after a build: Cache size, Hits/Misses
ccache -s -v | grep -i cleanup  # evictions; -z zeroes the counters
```

| Read | Means |
|---|---|
| `Cache size` approaching `max_size` | about to start evicting -- raise the cap |
| nonzero cleanups | it already evicted objects you will need again. This is what the old 20 GB cap did against ~11 MB objects: 276 cleanups, 5.7% hits. At 150 GB it sits around 25 GB with no cleanups. |
| hit % | nothing on its own -- compare it only between two runs of the *same* work |

**Do NOT try to share one build directory between the engine and a game project.** Each tree
needs its own: `TOY_SHADER_BUILD_DIR` and `GFX_SHADER_OUTPUT_ROOT` point at that tree's
`build/shaders/`, and the runtime resolves `.spv` files there, so two projects sharing a
directory would fight over compiled shaders. ccache is what makes the duplication cheap --
it shares the compiled OBJECTS across every tree while each keeps its own outputs. That is
why `TOY_SHADER_BUILD_DIR` is scoped to `runtime_paths.cpp` instead of being PUBLIC on
`toyengine_engine` (see the comment at its definition): PUBLIC put a per-tree `-D` on every
TU's command line and made them all cache-unique, which defeated sharing entirely.

**Pick ONE tree at the start of the session and iterate there.** `toyengine/build` has the
whole test suite, so engine and editor work belongs there; build a game project's tree
(`habitat/build`) only when you actually need to run or profile that game, and then go back.
Building both for the same change costs two full engine compiles (~101 objects each) for
nothing -- ccache makes the second one a file copy, not free. Switching trees mid-session for
no reason is the single easiest way to turn a 5 s edit-build loop into a 2 min one.

Two things defeat the cache, both avoidable: `touch`ing headers to force a rebuild (the
content is unchanged, so fix the real dependency problem instead), and
`__DATE__`/`__TIME__`-style macros (none here).

**Build only what you will run, always `-j4`** (more jobs has panicked this box):

| You changed | Build |
|---|---|
| `src/toyengine/` | `cmake --build build --target toyengine_tests -j4` (or `toyengine_engine` to just compile) |
| `src/editor/` | `cmake --build build --target toyengine_editor_tests -j4` (or `toyengine_editor_lib`) |
| the game / editor app | `--target toyengine` / `--target toyengine_editor` |

- Never `cmake --build build` with no target while iterating -- that builds every executable.
- `.vscode/settings.json` pins `cmake.parallelJobs` to 4 -- do not delete it. The CMake Tools
  default of `0` is one job per core (20 here), and at ~2 GB per compiler that OOM-kills the
  whole VS Code session, not just the build.
- **Measured 2026-10-24 on the 31 GB / 20-core box: the heaviest TU
  (`src/toyengine/render/toy_render_pipeline.cpp`) peaks at 2.4 GB RSS over ~25 s.** With only a
  2 GB swapfile, `-j20` demands up to ~48 GB and **hard-rebooted the machine twice** -- not a
  graceful OOM kill. `-j6` worst-cases at ~14 GB and leaves ~17-25 GB free; a full
  all-targets build takes ~7.5 min, engine+tests only ~3.5 min. If you must go higher, run
  the build inside a cgroup so an overshoot kills the build and not the session:
  `systemd-run --user --scope -p MemoryMax=20G -p MemorySwapMax=0 cmake --build build -j6 --target ...`
  (`MemorySwapMax=0` is deliberate: fail fast rather than freeze on the tiny swapfile).
- Compile-check one file without linking anything:
  `make -C build src/toyengine/water/water_system.cpp.o`, `make -C build/src/tests engine/gpu/cloth_test.cpp.o`.
  For a **newly added** file this reports success without compiling anything (CMake has not
  globbed it yet) -- confirm the `.o` actually exists before believing it.
- Batch your edits and build once per stage -- see **Stage the work** below for what a stage is.
- Prefer changes in `.cpp` files. Finish all header edits before building -- a header the
  `Engine`/`EditorApp` headers include rebuilds most test files.
- Never `--target clean`, delete `build/`, or reconfigure "to be safe". A new `.cpp` is picked up
  automatically (GLOB_RECURSE CONFIGURE_DEPENDS).

**Stage the work; test at stage boundaries, not after every edit.** A *stage* is a group of
edits that compiles and is worth verifying as a unit -- one component plus its parser and
system, one pass plus its config keys, one editor panel plus its schema rows. Per stage:

1. Make **every** edit in the stage. Headers first, and finish all of them. No builds between.
2. Build once, narrowest target (table above).
3. Test narrowest-first (next section).
4. Only then start the next stage.

Builds and GPU runs are the expensive thing here -- 5 s to 2 min per build, 50-90 s per editor
UI suite -- and a test run tells you nothing durable about code you are about to edit again.
Never build or test after a comment-only, doc-only or README-only change. Never have two stages
in flight: finish and verify stage N before editing for N+1, because a failure spanning two
stages' worth of edits is the hard kind to backtrace.

**Backtracing a failure.** The suite is expected green, so when a stage goes red start from the
assumption that the cause is in *your* edits, and narrow before you change anything:

1. **Read the FIRST error, not the last.** One bad header cascades into hundreds of lines;
   `2>&1 | head -40` is usually the whole story.
2. **Reproduce at the narrowest scope** -- one suite (`--suite <name>`), or one TU
   (`make -C build src/toyengine/<area>/<file>.cpp.o`). If the narrow scope passes, the fault is in
   an interaction, not in that file.
3. **Rule out a stale or mismatched binary before reading any code.** `ctest` never builds, and
   `toyengine_tests` does not build `toyengine_editor_tests`, so a suite can pass or fail from
   an hours-old runner; a header edited mid-build gives an ODR segfault in an *unrelated* test.
   Compare `stat -c %y` on the header, the `.o` and the runner.
4. **Bisect your own stage, not the repo.** Copy the file aside into the scratchpad and revert
   your edits in halves there. Never use git to get back to a baseline -- see rule 0 of the
   global rules.
5. **Name the cause before you fix it.** If you cannot say which edit caused the failure you
   are guessing, and a guess that makes the symptom disappear leaves the bug in place.

**Test the narrowest thing first.** The runners are `build/tests/toyengine_tests` and
`build/tests/toyengine_editor_tests`; a suite is the name in a file's `COOPA_TEST_SUITE("...")`.

1. One suite: `./build/tests/toyengine_tests --suite water_waves` (or
   `ctest --test-dir build -R water_waves`).
2. Unit tier when the suite passes: `ctest --test-dir build -L unit -j8` (~10 s, 152 tests).
3. GPU suites only for systems you touched: `ctest --test-dir build -L gpu -R <system> -j8`.
4. The full suite (`ctest --test-dir build -j8`) once, when the work is finished.
5. `ctest --test-dir build -R no_vulkan` -- instant, and the one that catches a raw Vulkan or
   GLFW name reaching `src/toyengine`, `src/editor`, `src/hub` or `src/tests`. `GFX_LEAK_CHECK`
   defaults ON and all four roots are at zero, so this also fails the *build* on a new one;
   `// gfx-allow-vulkan` is the deliberate escape hatch and nothing under those roots uses it.

   **`-j8` for ctest, not `-j2`.** ctest's `-j` is a weight budget it divides by each test's
   `PROCESSORS`, and every GPU suite declares `PROCESSORS 4` (`src/tests/CMakeLists.txt`), so
   `-j8` runs 8/4 = *two* GPU tests at once -- the number `SLOT gpu:2` already enforces
   machine-wide. `-j2` asked for 2/4 = **one**, which silently serialised the whole GPU tier.
   Measured 2026-11-11 on two editor GPU suites: `-j2` 73.05 s vs `-j8` 38.13 s, a 1.92x
   speedup for ~4% per-test contention at ~412 MB RSS each. Do not raise it past 8 without
   raising `SLOT gpu:2` too, and never confuse it with a build's `-j4`, where `-j` really is
   the process count. See **Never wedge the machine**.

- Run long builds and GPU runs in the background and wait for the completion notice -- don't
  poll. See **Never wedge the machine** below for how, and for the one way that is not allowed.
- **Never edit a header while a build is in flight.** Growing a struct mid-build leaves some
  TUs compiled against the old layout and some against the new, and the ODR mismatch surfaces
  as a segfault in an *unrelated* test (e.g. `toyengine_app_config` crashing inside
  `std::map`'s constructor during `ToyRenderConfig`'s ctor, only ~20 KB deep in the stack --
  so not a stack overflow). Diagnose by comparing `stat -c %y` on the header against the
  `.o` files. Batch edits between builds, as the rule above already says.
- `-L gpu` with no `-R` filter sweeps in every `toyengine_editor_*` UI test; several take
  50-90 s each (~20 min total) and none of them exercise engine systems. Filter to what you
  touched, and keep the full sweep for the end.
- Avoid wait-loops whose own command line matches their own pattern:
  `until ! pgrep -f "cmake --build"` matches the waiter itself and spins forever, and
  `pkill -f "cmake --build"` takes out every sibling waiter too. Match `cc1plus` / `-x cmake`,
  or poll for a sentinel line the build appends to its log.
- Headless only, never a visible window: `HEADLESS=1 MAX_FRAMES=120 ./build/toyengine <scene>`.

## Never wedge the machine

**This box has hard-locked three times.** Not an OOM kill -- a frozen desktop and a power
cycle, losing whatever was unsaved. The arithmetic is why: 31 GB of RAM behind a **2 GB**
swapfile, one compiler TU peaking at 2.4 GB, and one GPU test constructing a full Vulkan device
plus a 20-thread JobEngine. Overcommit here does not degrade, it stops.

Four rules. A `PreToolUse` hook (`tools/claude_build_guard.py`, wired in `.claude/settings.json`)
enforces the first three, because this section existed in prose before and prose was not enough.

1. **Never detach a process.** No `nohup`, no `disown`, no `setsid`, no trailing `&`. A detached
   job outlives the session, so neither you nor the harness can stop it -- four orphaned `ctest`
   sweeps stacked up exactly this way and took the machine down. Use the Bash tool's own
   **`run_in_background: true`**: the harness tracks it, notifies you when it exits, and tears it
   down with the session.

2. **One heavy job at a time.** A build, a test run, or an app run -- never two, and never a
   manual `./build/toyengine*` run while `ctest` is going. Before starting one, if you are not
   certain the machine is idle:

   ```bash
   pgrep -x 'cc1plus|ctest|toyengine_tests|toyengine_edito|toyengine'   # anything = wait
   ```

   `pgrep -x` matches the process NAME. **Never `pgrep -f`** for these -- it matches the command
   line of the shell about to run your own command, so it always "finds" a false positive. Same
   self-match trap the wait-loop bullet above warns about.

3. **`-j4` for builds, `-j8` for ctest, and never a bare `-j`.** The two are not the same unit:
   a build's `-j` is a process count, ctest's is a weight budget divided by `PROCESSORS`. A bare `-j` is one job per core
   (20 here). Measured 2026-10-24: `-j20` demanded ~48 GB and hard-rebooted the box twice; `-j6`
   worst-cases at ~14 GB. If another session might be building too, drop to `-j2`.

4. **Clean up before you walk away.** A sweep you started is yours to finish or stop. If a turn
   ends with one running, say so. If you find an orphan from an earlier session, kill it before
   starting anything.

**Why GPU tests are the expensive ones.** Each constructs an `Engine`: a Vulkan device, render
targets, and a 20-worker JobEngine -- but only ~412 MB of host RSS, so two at once is ~825 MB
against 25 GB free. `ctest -j8` is *two* of those at once (see the `-j` arithmetic above), which
`SLOT gpu:2` caps machine-wide; adding a build or a manual engine run on top is what crosses the
line. The editor UI suites dominate the clock: 32 of them are ~1,940 s of a ~2,110 s total, so
the full sweep is ~35 min serial (~19 min at `-j8`); start it once, at the end, and let it run
alone.

**If the guard blocks you**, it is telling you the machine is busy or the command would outlive
the session. Do not work around it with a different spelling -- wait, or use `run_in_background`.
To disable it deliberately, the human edits `.claude/settings.json` or uses `/hooks`.

---

# The engine is flat-terrain only

**`src/toyengine`, `src/editor`, `src/tests`, `docs/` and `.claude/skills/` must not mention
planets -- not in code, not in a comment, and not in a doc.** `tools/check_core_is_flat.sh` greps
`planet|cube.?sphere` across those five roots and fails on a hit. Run it before you finish any
terrain, render or world work.

**The rule is per line, and it is not "never say planet".** A line passes when it also names
`planetoy`, because pointing at the project that has planets is exactly what these docs should
do -- and the word is how a reader searching for planets finds that pointer. So "planetoy does
it" passes and "set `planet: true`" does not. `docs/` and `.claude/skills/` were added to the
roots because they had been missed: the `create-terrain` skill went on telling authors to write
`planet: true` and `planet_coarse_builds` after the engine stopped parsing them, and an
unparsed YAML key fails **silently**. `assets/` is deliberately not a root -- in the sky and
cloud shaders "the planet" is the atmosphere model's ground sphere, which a flat world pins
fake under the camera, so that is the flat path describing itself.

The world plane is +Z up, and weather, fog, the sky and the streamer's square of chunks are all
written for that one shape. Round worlds are **planetoy**'s -- its own project on its own engine
branch (`~/git/planetoy`, `mode: worktree`). What the engine publishes instead is seams, each
costing a flat terrain one null compare:

| Seam | For |
|---|---|
| `world/chunk_shaper.h` `ChunkShaper` | bending a chunk's geometry off the world plane, on its worker |
| `world/terrain_params.h` `TerrainParams::surface_shader` | the shader a chunk's material asks for -- a terrain parameter, not a sixth policy virtual |
| `assets/shaders/terrain_styled.glsl` `TERRAIN_CURVED` | the shader side of the same bend: a project builds this body with the define, and `uv.y` carries "how far up it faces" instead of a height |
| `world/tile_grid.h` `TileGrid` | a grid topology other than one flat square |
| `world/terrain_system.h` policy virtuals | `stream_()`, `order_chunks_()`, `chunk_job_priority_()`, `relief_of_()`, `after_terrains_()` |
| `world/terrain_yaml.h` `set_terrain_parse_hook()` | terrain keys the engine does not model |
| `mapgen/world_bake.h` `set_world_bake_hook()` | a map bake over a grid other than one flat square |
| `env/world_frame.h` + `Engine::set_world_frame_source()` | which way is up, and how high up you are |
| `Engine::set_sky_state_hook()` / `set_cloud_state_hook()` | the backdrop and the cloud deck |
| `core/module.h` `on_engine_init` / `on_prepare_scene` / `on_render_config` | where a project installs all of it |

`nullptr` **is** the flat world, as `WorldFrame::radius <= 0` is -- there is no `FlatChunkShaper`.

**So when a change seems to want planet knowledge in the engine, it wants a seam instead.** Widen
one of the above, or add one in the same shape (a settable hook with a flat default), and put the
round-world code in planetoy. A comment explaining a branch with "on a planet" is exactly the
knowledge core should not have: say "a world whose up is not +Z", or name the seam.

Two words the gate deliberately does *not* match, because they have unrelated legitimate uses
here: `globe` (a lamp's glass globe; the turntable-vs-trackball distinction) and `sphere`
(`MapGenerator.sphere` is a real mapcoopa topology that stays in core).

# Where does this change go?

A map from "I need to change X" to the files, in order, and the narrowest build + test command.
The section above is still the authority on *how* to build; this one is about *where*.

## 1. In-game content (no C++, no rebuild)

Scenes, materials, meshes, prefabs, UI, particles, terrain, water, animation are **assets** —
YAML and PNG the engine loads directly. Each has a skill; use it rather than hand-writing:

| Want | Skill |
|---|---|
| a scene, level, or a test scene for a feature | `create-scene` (also holds the full component key reference) |
| a material / look | `create-material` · a texture `create-texture` · a palette or LUT `create-palette-or-lut` |
| a mesh, collider mesh, LODs | `create-mesh` · a reusable prop `create-object` |
| terrain | `create-terrain` (tile/voxel) · `create-heightmap-terrain` (sculptable landscape) |
| water, lakes, rivers, buoyancy | `create-water-body` |
| fog, god rays, light shafts | `create-fog-volume` |
| particles, fire, smoke, rain | `create-particle-effect` |
| HUDs, menus, in-world labels | `create-ui` · restyle with `create-ui-theme` |
| clips, rigs, Animator, IK | `create-animation` |
| a custom surface look GLSL can express but PBR can't | `create-surface-shader` |
| physics friction / bounciness | `create-physics-material` |

**The one rule that crosses into C++:** a *new component key* is not an asset change. It needs
section 2.

**Generating assets programmatically** -- a level from a seed, a hundred materials from a table,
a mesh from a formula -- is section 8's Python API rather than a skill. The skills are for
authoring one asset well; the API is for writing many, or for a program outside the repo writing
a project.

## 2. Engine changes

### Adding a component (the full chain)

There is no reflection. Each step is manual, and skipping one fails silently in a different way:

| # | Edit | Skipping it means |
|---|---|---|
| 1 | the component itself in `src/toyengine/<area>/` (header declares, `.cpp` has bodies) | — |
| 2 | a parser in `src/toyengine/scene/register.cpp`, or the area's own `*_yaml.cpp` | the key in scene YAML is silently ignored |
| 3 | the system that updates it, at the right `UpdatePhase` order | it parses but never runs |
| 4 | a `ComponentSchema` in `src/editor/schema/component_schema.cpp`, and -- over ~10 keys -- a layout in `component_sections.cpp` | the inspector shows raw generic widgets, or one flat wall of them |
| 5 | the key table in the `create-scene` skill's `reference/components.md` | the next agent can't find it |
| 6 | a unit test in `src/tests/engine/unit/` | — |

Update order matters: a kinematic body driven at the default `Behaviour` (200) is a frame stale
to physics (100). See `src/toyengine/scene/README.md`'s Conventions.

**A game project's own component** goes through `TOY_MODULE()` (`src/toyengine/core/module.h`) in
its `src/`, never `register.cpp`.

Build: `cmake --build build --target toyengine_tests -j4` · test: `ctest -L unit -j4`.
**Then rebuild `toyengine_editor`** — scenes are played in the editor, and a stale editor
binary silently drops the new component.

### Other engine areas

| Change | Files | README |
|---|---|---|
| terrain (tile or heightmap), snow | `src/toyengine/world/` | [world](../src/toyengine/world/README.md) |
| whole generated worlds -- a `MapGenerator` owns a mapcoopa `MapConfig` and the `MapGraph` it produces, and **applies** it to a terrain, then steps out of the way: from then on the terrain is the authority | `src/toyengine/mapgen/` | [mapgen](../src/toyengine/mapgen/README.md) |
| water, waves, buoyancy | `src/toyengine/water/` | [water](../src/toyengine/water/README.md) |
| weather, sky, atmosphere (the GLOBAL environment) | `src/toyengine/weather/` | [weather](../src/toyengine/weather/README.md) |
| LOCAL environmental influences -- a rotor's downwash, a vent, a sword swing gusting foliage; the `EnvField` every wind reactor samples | `src/toyengine/env/` | [env](../src/toyengine/env/README.md) |
| painted object instances -- brush-placed props, instanced rendering, streamed collision | `src/toyengine/instance/` | [instance](../src/toyengine/instance/README.md) |
| fire -- authored flames (candles, campfires) and fire that SPREADS through vegetation; the first system that permanently consumes world state, hence `reset()` | `src/toyengine/fire/` | [fire](../src/toyengine/fire/README.md) |
| procedural graphs -- a node graph baked into an object subtree (geometry, but also lights, colliders, instances, any component); reads the scene through snapshotted bindings | `src/toyengine/procgraph/` | [procgraph](../src/toyengine/procgraph/README.md) |
| the node-graph machinery ITSELF -- types, sockets, links, validation, compilation, job-parallel evaluation, and no domain knowledge at all. `procgraph/` is one consumer; a new kind of graph is a new consumer, not a change here | `src/toyengine/nodegraph/` | [nodegraph](../src/toyengine/nodegraph/README.md) |
| particles | `src/toyengine/particles/` | [particles](../src/toyengine/particles/README.md) |
| save slots, `ISaveable` | `src/toyengine/save/` | [save](../src/toyengine/save/README.md) |
| audio, music, buses | `src/toyengine/audio/` | [audio](../src/toyengine/audio/README.md) |
| the F3 overlay, `toy::debug::watch()` | `src/toyengine/debug/` | [debug](../src/toyengine/debug/README.md) |
| mesh fracture | `src/toyengine/destruct/` | [destruct](../src/toyengine/destruct/README.md) |
| scene animation -- clip states, crossfades, keyframed and procedural tracks, and the string-keyed property registry that lets an `Animator` drive fields on component types libcoopa never names | `src/toyengine/anim/` | [anim](../src/toyengine/anim/README.md) |
| skeletal animation -- a `RigAsset` skeleton, the live `Rig` pose, `SkeletalAnimator` clips that key BONES rather than objects, bone-space IK, and `BoneAttachment` to ride a bone. Separate from `anim/` because a bone is not an object | `src/toyengine/rig/` | [rig](../src/toyengine/rig/README.md) |
| hair and fur grown from a scalp mesh's faces, shaped by guide curves | `src/toyengine/hair/` | [hair](../src/toyengine/hair/README.md) |
| CLOTHING on an animated rig -- a garment mesh simulated as XPBD cloth, blended against its own skinning by per-vertex channels painted in the editor's Cloth Paint mode. A procedural GRID sheet (flag, dust cover) is physxcoopa's `Cloth` instead | `src/toyengine/cloth/` | [cloth](../src/toyengine/cloth/README.md) |
| an authored Bezier path on an object -- `CurveData` and every function that reads one (arc-length spacing, frames, authoring edits). There is no CurveSystem: nothing runs per frame | `src/toyengine/curve/` | [curve](../src/toyengine/curve/README.md) |
| game interfaces in C++ -- `ImmScreen` on uicoopa's immediate layer, drawn from the game's current state each frame, so there is nothing to bind. YAML-authored screens are the `create-ui` skill | `src/toyengine/ui/` | [ui](../src/toyengine/ui/README.md) |
| inventories and hotbars -- the engine-agnostic model (item definitions, fixed-capacity storage, add/remove/move/merge/swap/split) that a UI only VISUALISES; every mutation routes back through `Inventory` | `src/toyengine/item/` | [item](../src/toyengine/item/README.md) |
| engine lifecycle, scene loading, config | `src/toyengine/core/` | [core](../src/toyengine/core/README.md) |
| paths, the `.caml` container, YAML read helpers, the user's settings file -- the leaf utilities every layer may use. Nothing here includes a `toyengine/` header from outside it, which is also why nothing depends back on `core/` | `src/toyengine/io/` | [io](../src/toyengine/io/README.md) |
| vehicles -- suspension, tyres, drivetrain, steering | `src/libs/physxcoopa/physxcoopa/vehicle/` (header-only; the `Vehicle` component and `install_vehicle_system()` live in that library too, not in `src/toyengine/`) | [vehicle](../src/libs/physxcoopa/physxcoopa/vehicle/README.md) |

## 3. Render changes

See [`src/toyengine/render/README.md`](../src/toyengine/render/README.md) and
[`render/passes/README.md`](../src/toyengine/render/passes/README.md) first — they explain the frame
graph and the startup-fixed-vs-runtime toggle rule, which is the thing most likely to catch you.

| Change | Where |
|---|---|
| **a new config key** | `render/toy_render_config.h` (the field + its doc) → `toy_render_config.cpp` if a `*_quality` tier should set it → `core/config.cpp` (parse) → `src/editor/schema/settings_schema.cpp` (the inspector row) |
| **a new pass** | `render/passes/` for the pass class, then the matching `build_*_passes_()` and `record_*()` in `toy_render_pipeline.cpp` |
| **a new debug channel** | the `DebugView` enum + `parse_debug_view()` in `toy_render_config.h/.cpp`, and `assets/shaders/debug_view.frag` |
| **a surface shader** | register it in `Engine`'s `rc.surface_shaders.add({...})` block (`core/engine.cpp`), with the GLSL in `assets/shaders/`; the `create-surface-shader` skill covers the asset side |
| **shadows, lights** | `render/local_shadow_atlas.*`, `render/shadow_fit.h` (cascade splits, clipmap radii, the frustum fits), the `*_shadow_*` methods in the pipeline |

**Three traps, all of which look like "the shader is broken":**

1. **A `*_quality` tier goes inert the moment `config.yaml` writes one of its keys.** Explicit
   keys win over the preset, by design. Prove a new tier with a low-vs-ultra pixel diff, not by
   reading the parsed config.
2. **Startup-fixed vs runtime.** A toggle that selects *which image a pass reads* is baked into
   a descriptor at construction and cannot change at runtime; one that only changes
   push-constant contents is free per frame. Getting this wrong gives you a toggle that appears
   to do nothing.
3. **Schema defaults must equal engine defaults.** `src/tests/editor/unit/render_settings_schema_test.cpp`
   asserts it field by field.

Build: `--target toyengine_tests -j4` (`toy_render_pipeline.cpp` is the heaviest TU — 2.4 GB, ~25 s).
Test: `ctest -L gpu -R <system> -j4`, filtered.

## 4. Shader changes

```bash
cmake --build build --target toyengine_shaders    # ALWAYS, after any .glsl/.frag/.vert edit
```

**Two traps that cost hours each:**

- **`assets/shaders/` is what loads.** `src/libs/gfxcoopa/assets/shaders/` has same-named files;
  editing only those is a silent no-op for engine shaders. (gfxcoopa's own shaders do live
  there — the shared bodies under `assets/shaders/gfx/` are the ones to watch.)
- **A `.glsl` edit does nothing until the target is rebuilt.** The `.spv` the runtime loads can
  be days stale, and nothing warns you.

Layout: `assets/shaders/*.frag|vert|tesc|tese` are the entry points;
`assets/shaders/gfx/*.glsl` are shared bodies (`*_body.glsl` are included into a pass's entry
point); `assets/shaders/gfx/surface/` is the G-buffer / shadow / transparent backbone that
derived surface shaders hook via `GFX_SURFACE_*` macros.

## 5. Editor changes

Start at [`src/editor/README.md`](../src/editor/README.md) (the developer tour) and
[`src/editor/app/README.md`](../src/editor/app/README.md) (frame flow and the panel arrangement).

| Kind of change | Go to |
|---|---|
| **a viewport tool** — gizmos, modal G/R/S, camera, picking | [`src/editor/viewport/`](../src/editor/viewport/README.md) |
| **a modelling / sculpt / paint operation** | [`src/editor/mesh/`](../src/editor/mesh/README.md) — pure functions over `EditMesh`, unit-tested |
| **a terrain brush** | [`src/editor/terrain/`](../src/editor/terrain/README.md) — pure functions over the terrain data |
| **an instance-painting brush** | [`src/editor/instance/`](../src/editor/instance/instance_brush.h) — pure functions; the mode itself is `src/editor/app/ui/instance_paint.h` |
| **visual presentation** — editor colours, metrics, chrome | `src/editor/app/editor_theme.h`, `src/editor/themes/`, [`src/editor/ui/`](../src/editor/ui/README.md) |
| **a component inspector** — rows, widgets, ranges, defaults, sections | [`src/editor/schema/`](../src/editor/schema/README.md) ← *this is the one people mean by "upgrade the inspector"*. Keys in `component_schema.cpp`, their grouping in `component_sections.cpp`, hand-written blocks in `sections/` via `register_inspector_section()` |
| **a settings screen** (Render / Project Settings) | `src/editor/schema/settings_schema.cpp` |
| **a panel's contents** | `src/editor/app/ui/<panel>.cpp` (+ its `.h` for new members) -- one class per panel |
| **the UI designer** | `src/editor/app/ui/ui_canvas.h` / `.cpp` -- the whole workspace, both its modes: **Panel** (a panel asset: tabs, labelled rows, `toyengine/ui/ui_panel.h`) and **Placement** (a screen's `.tune.yaml`: where each box a C++ `ImmScreen` declares sits). Both are forms over data beside a live preview, so there is no separate canvas-math or gizmo header |
| **the animation timeline** | `src/editor/app/ui/timeline.cpp`, [`src/editor/anim/`](../src/editor/anim/README.md) |
| **documents, undo, YAML access** | [`src/editor/core/`](../src/editor/core/README.md) |
| **build / packaging** | [`src/editor/build/`](../src/editor/build/README.md) |
| **the user manual** | the `editor-user-docs` skill; screenshots come from `src/tests/editor/docs/docs_test.cpp` |

```bash
cmake --build build --target toyengine_editor_lib -j4   # compile-check
cmake --build build --target toyengine_editor -j4       # before ANY manual check
ctest --test-dir build -L unit -j4
ctest --test-dir build -L gpu -R "editor_<area>" -j4    # filtered: these take 50-90 s each
```

**Prefer `src/editor/<module>/` over `src/editor/app/`.** A new operation belongs in a pure,
unit-testable function in `mesh/`, `terrain/`, `viewport/` or `core/`, with the panel doing only
input, layout and undo. That is why those directories carry the editor's test coverage and
`app/ui/` carries almost none.

## 6. Hub changes

See [`src/hub/README.md`](../src/hub/README.md).

| Change | Where |
|---|---|
| a page, dialog, the log drawer | `src/hub/hub_app.h` |
| the project list, hub settings, `~/.toyengine/` | `src/hub/hub_core.h` |
| **what a project operation actually does** | `tools/toyhub` — the shell script the hub drives. The hub must never duplicate project logic. |
| what `toyhub new` creates | `templates/project/` |
| the project COMMAND LINE (`toy` / `toyproject`: `adopt`, `sync`, `doctor`, `worktrees`) | `python/src/toyproject/cli/`, and section 8 — it delegates every engine operation to `tools/toyhub` rather than restating one |

```bash
cmake --build build --target toyengine_hub -j4
HEADLESS=1 MAX_FRAMES=30 HUB_SCREENSHOT=/tmp/hub.png HUB_PAGE=projects ./build/toyengine_hub
```

## 7. Running a game headlessly

```bash
HEADLESS=1 MAX_FRAMES=120 ./build/toyengine <scene>
```

Useful env vars: `FIXED_DT` (0 makes captures byte-identical), `NO_INPUT=1`,
`CAPTURE_FRAMES` / `CAPTURE_RING`, `PROFILE`, `TOY_VALIDATION=0` (the Vulkan validation layer
badly skews CPU profiles in dev builds).

## 8. The project CLI and asset API (`python/`)

[`python/`](../python/README.md) is a uv project shipping two things under one name: the
**command line** that sets up and manages projects (`toy`, and `toyproject` for the same
command), and the **library** that writes a project's assets -- the YAML and PNG the engine
loads. A project is self-contained in its `assets/` tree apart from its own C++, so the library
can author a game's whole content with nothing compiled. Neither half talks to the engine: no
bindings, no embedded interpreter, and nothing under `src/` imports it.

```bash
cd python && uv sync                       # once; creates python/.venv
uv run pytest                              # ~250 tests, ~0.2 s -- no C++ build involved
uv run --project python tools/gen_prototype_grid.py    # a generator, from the engine root
uv run --project python toy doctor habitat             # the CLI, from the engine root
```

From a game project, `bin/toypy` and `bin/toyproject` reach it through `.libs/toyengine/python`,
so every project on the machine shares the one environment.

**The CLI delegates; it never restates.** Creating a project and moving its engine between the
three modes (`linked`, `worktree`, `own`) is `tools/toyhub`'s, which the GUI hub drives too, so
`toy new`, `copy`, `link`, `worktree`, `own`, `upgrade` and the run/build commands all shell out
to it. The CLI's own commands are the ones nothing else does: `toy sync` (a project's
scripts came from `templates/project/` at creation and `toyhub new` / `add` never overwrite an
existing file, so they go stale silently), `toy doctor`, `toy worktrees` and `toy projects`
(also `list`). `toy adopt <dir>` composes them into "make this folder a current project",
re-runnably, and `toy update [dir... | --all]` into "bring it current": `toyhub upgrade` moves
each engine forward as its mode allows, then the scripts are synced and the doctor run. An engine worktree can be
based on any ref -- `toy new mygame --worktree --base planetoy` branches a project's engine off
planetoy's engine work; a base only on the remote is fetched and taken as `origin/<base>`.

| Change | Where |
|---|---|
| **a new CLI command** | `python/src/toyproject/cli/manage.py` (projects) or `cli/assets.py` (assets). If `tools/toyhub` already does the work, add it to `PASSTHROUGH` (name -> its `--help` line) instead of writing it again |
| **which project files a `sync` owns** | `POLICY` in `python/src/toyproject/template.py` -- `MANAGED` (the engine refreshes it) vs `SEED` (written once, the project's after that). `tests/test_cli.py` fails if a new `templates/project/` file has no entry |
| **a new project check** | `python/src/toyproject/doctor.py` -- one function per question, each naming the command that closes it |
| **a new asset kind, or a typed builder for one** | `python/src/toyproject/assets/`, and `ASSET_DIRS` in `project.py` for its directory and suffix |
| **the YAML spelling of anything** | `python/src/toyproject/yamlwrite.py` -- but read its docstring first: the layout and the number formats match the committed assets deliberately, and changing one rewrites every regenerated asset |
| **a `tools/` generator** | port it onto the API while you are there (`gen_water_grid_mesh.py` and `gen_prototype_grid.py` are the worked examples); `tools/mesh_yaml.py` stays standalone for the nine that still import it under a bare `python3` |
| **a project's executables** | `templates/project/bin/` -- new projects get it. The six root `.sh` files stay at the root: `toyhub` and `hub_core.h` exec them by those exact paths |

**Two traps:**

1. **A misspelled component key is silent.** There is no reflection -- every key is parsed by
   hand in C++ -- so the API cannot validate one, and the engine ignores what it does not know.
   The authority is the `create-scene` skill's `reference/components.md`.
2. **The float format is a parameter, not a default to ignore.** The tree genuinely holds two
   spellings (`-1.0` and `-1`), and using the wrong one for an existing asset is a whole-file
   diff. `python/tests/test_mesh_matches_committed.py` regenerates a committed mesh byte for
   byte to hold that line.
