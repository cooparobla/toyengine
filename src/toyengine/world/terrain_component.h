/**
 * @file terrain_component.h
 * @brief The scene-authored `TileTerrain` component (formerly `Terrain`, still accepted): what
 *        mapcoopa world to generate, which tile set to build it from, how to tile it, and the
 *        runtime state the streaming system drives.
 *
 * One of these on a SceneObject turns that object into the root of a streamed tile world. The
 * world is STORED (`field`, a TerraData in a `.terra` file): mapcoopa bakes it once from the
 * `generator:` settings, and from then on it is edited -- in the editor's Tile Mode, or by
 * gameplay -- and the generator only matters on a Regenerate. It
 * carries no per-frame logic of its own -- toy::world::TerrainSystem owns that (see
 * terrain_system.h for why the policy lives in a system rather than in update()). What lives
 * here is everything a scene author writes, plus the long-lived state that outlives any one
 * frame: the generator, the sampler, the baked tile library and the chunk table.
 *
 * Example YAML:
 * @code
 * - type: TileTerrain
 *   tile_set: objects/terrain/tileset_round    # THE template: tileset_voxel for blocks
 *   tiles: terrain/terrain.terra               # the stored data (default terrain/<object>.terra)
 *   kind_tile_sets: { stone: objects/terrain/tileset_rock }   # optional, per surface kind
 *   generator: { seed: 7, sea_level: 0.3 }    # mapcoopa keys; the rest is mapcoopa's standard map
 *   world_tiles: 512                          # the map rasterised to 512 x 512 tiles (0: cells x tiles_per_grid_unit)
 *   height_scale: 16.0
 *   water: { clarity: 2.0, foam_amount: 0.8 } # WaterBody keys for the sea, lakes and rivers
 *   chunk_size: 32
 *   view_radius: 2
 *   collision: true
 *   material:
 *     texture_albedo: textures/terrain_atlas.png
 *     texture_metallic_roughness: textures/terrain_atlas_mr.png
 * @endcode
 *
 * A **tile set** is an object asset (`tile_set: true`, assets/objects/terrain/tileset_*.yaml)
 * with one child per TilePiece, named by piece, each carrying the MeshRenderer for that piece
 * (see tile_topology.h). It is the terrain's whole shape: a rounded set and the square voxel
 * set go through the same mesher, so changing `tile_set` is all it takes to change the form.
 * The material (palette atlas) is separate. Paths resolve the ordinary way -- against the
 * loading scene's directory first, then the registered search roots.
 */

#ifndef TOYENGINE_WORLD_TERRAIN_COMPONENT_H
#define TOYENGINE_WORLD_TERRAIN_COMPONENT_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <coopa/scene/scene_object.h>

#include <gfxcoopa/engine/components/mesh_renderer.h>

#include <optional>

#include <coopa/debug/logger.h>
#include <coopa/job/engine.h>
#include <coopa/job/handle.h>
#include <coopa/maps/map_config.h>   // MapConfig, for the authored `generator:` block above

#include <toyengine/world/terrain_chunk.h>
#include <toyengine/world/terrain_field.h>
#include <toyengine/world/terrain_water.h>
#include <toyengine/water/water_body.h>
#include <toyengine/scene/view_camera.h>

namespace toy {
namespace world {

struct HeightmapTerrainRuntime;

/// The per-tile view of an applied map (toyengine/mapgen/terrain_sampler.h). Only named here by
/// shared_ptr, so a terrain's header stays clear of mapcoopa.
class TerrainSampler;
/// How a terrain's tiles are laid out. See tile_grid.h.
class TileGrid;

/// Which face of a column an edit moves; see tile_edit.h, where it is defined and where the
/// edit that takes it lives. Declared rather than included: pulling tile_edit.h in here would
/// make `tile_raise` and its four siblings visible in every translation unit that touches a
/// terrain, and the editor's own same-named forwards (editor/terrain/tile_brush.h) then become
/// ambiguous at every call site in its Tile Mode.
enum class TileSurface : std::uint8_t;

/// Only named here by raw pointer (see TerrainComponent::set_streaming_system()), so a terrain's
/// header stays clear of the streaming policy it is driven by.
class TerrainSystem;

/**
 * @enum ChunkState
 * @brief Where a chunk is in the sample -> mesh -> upload -> draw pipeline.
 */
enum class ChunkState : std::uint8_t {
    Queued,   /**< @brief Wanted, not yet submitted (this frame's submissions were spent). */
    Meshing,  /**< @brief A job is building its geometry and its GPU mesh on a worker thread. */
    Live,     /**< @brief Published, in the scene tree and drawing. */
    Dormant,  /**< @brief Out of range but kept whole, detached from the tree (see TerrainChunk::parked). */
    Retiring  /**< @brief Out of range; waiting for its job and the GPU to let go. */
};

/**
 * @struct TerrainChunk
 * @brief One chunk's lifetime state, from "wanted" to "drawing" to "let go of".
 */
struct TerrainChunk {
    ChunkCoord   coord;
    ChunkState   state = ChunkState::Queued;

    /** @brief The meshing job's group handle. Valid only in Meshing; must be close()d exactly once. */
    coopa::job::JobHandle job;

    /**
     * @brief The job's inputs and output buffer -- see ChunkBuildJob.
     *
     * A shared_ptr, and captured BY VALUE into the job, so a chunk retired mid-flight leaves the
     * job writing into a buffer that outlives the chunk entry rather than into freed memory.
     */
    std::shared_ptr<ChunkBuildJob> build;

    /** @brief The GPU mesh, kept alive here (an AssetHandle only ever hands out a const Mesh*). */
    std::shared_ptr<coopa::gfx::engine::data::Mesh> mesh;

    /** @brief The SceneObject carrying this chunk's Transform + MeshRenderer (+ MeshCollider), and its water
     *         children; null until Live. */
    coopa::scene::SceneObject* object = nullptr;

    /**
     * @brief Its tiles were edited since it was sampled: rebuild. A Live chunk keeps drawing
     *        while the rebuild meshes (it goes to Meshing with its object kept), and the new mesh
     *        replaces it in one frame -- no hole.
     */
    bool stale = false;

    /**
     * @brief It has come inside `collision_radius` with no collider: build one, and only one.
     *
     * Kept apart from `stale` because the two want different work. Edited tiles invalidate
     * everything the chunk is -- its surface, its LOD levels, its water -- so `stale` re-meshes
     * and republishes the lot. Crossing the collision threshold invalidates nothing: the chunk
     * goes on drawing exactly what it is drawing, and all that is missing is a collision mesh.
     * The job raised for this one therefore builds that alone (ChunkBuildJob::collision_only)
     * and the collider is added to the object already on the tree -- no GPU upload, no
     * published asset, no new SceneObject, and nothing for the renderer's per-renderer state
     * (motion vectors, LOD hysteresis) to lose.
     *
     * Re-meshed rather than remembered: holding every loaded chunk's welded CPU geometry
     * against the chance of a later collider costs hundreds of megabytes across a view radius,
     * and the mesher is a worker's business either way.
     */
    bool wants_collision = false;

    /**
     * @brief This chunk's published mesh was built WITHOUT its native tile geometry.
     *
     * See ChunkBuildJob::coarse_only. Set from the finished job at the publish, so it describes
     * what is actually on the GPU rather than what was last asked for.
     */
    bool coarse = false;

    /**
     * @brief What the detail policy currently wants; `coarse != this` on a Live chunk is a rebuild.
     *
     * Kept apart from `stale` for the same reason `wants_collision` is: the two mean different
     * things about urgency. `stale` means the TILES changed, so what the chunk is drawing is
     * wrong and the rebuild cannot be deferred. This means the CAMERA moved, so what the chunk
     * is drawing is merely coarser or finer than ideal -- which is safe to leave for a frame,
     * and must be, because a zoom crosses the threshold for hundreds of chunks at once.
     */
    bool want_coarse = false;

    /**
     * @brief The frame `coarse` last changed, so a camera drifting on the threshold cannot
     *        re-mesh the same chunk every few frames.
     *
     * A dead band alone is not enough: a slow zoom crosses any band, however wide, in one frame
     * and then crosses back. This is the dwell that turns that into one rebuild instead of a
     * stream of them. Maintained by whichever streaming policy promotes and demotes chunks
     * (TerrainSystem::stream_()).
     */
    std::uint64_t detail_frame = 0;

    /** @brief Bumped per upload; part of the published mesh's asset id, so a rebuild's new mesh never collides with the old one still in its grace period. */
    std::uint32_t mesh_serial = 0;

    /**
     * @brief The tallest column (ChunkMeshData::max_steps) this chunk was last meshed at.
     *
     * Copied from the build job's output on every upload (TerrainSystem::upload_finished_chunks_()),
     * so a streaming policy's visibility cull can bound how far THIS chunk's own peak stays
     * visible from, instead of one global margin sized to the tallest column in the world.
     */
    std::int32_t max_steps = 0;

    /**
     * @brief chunk_water_hash() of the surfaces this chunk's water children were built from.
     *
     * A rebuild swaps the terrain mesh in the frame it lands, so the ground never blinks -- but
     * a water child is a bare WaterBody that toy::water::WaterSystem bakes and publishes over
     * the following frame or two, so re-creating one WOULD blink, and a chunk crossing
     * `collision_radius` rebuilds for a collider while its lakes and rivers are untouched.
     * Matching this against the new build's hash is what lets such a rebuild carry the baked
     * water children over instead (TerrainSystem::take_chunk_water_()). 0 = no water.
     */
    std::uint64_t water_hash = 0;

    /**
     * @brief A Dormant chunk's SceneObject, held off the tree rather than destroyed.
     *
     * The whole chunk survives in here -- its GPU mesh, its published asset (the MeshRenderer
     * still holds the handle, so nothing unloads), its water children and its collider -- so
     * coming back into range is an add_child() and nothing else. Null in every other state,
     * where `object` is owned by the terrain's SceneObject instead.
     */
    std::unique_ptr<coopa::scene::SceneObject> parked;

    /** @brief Frame this chunk was last in range; the Dormant set is evicted oldest first. */
    std::uint64_t last_used_frame = 0;

    /**
     * @brief Whether this chunk currently satisfies the collision request (`collision_radius`).
     *
     * True from the moment it is submitted with collision on -- including for an empty chunk,
     * which satisfies the request with no collider because it has no geometry -- and false again
     * once the collider has been taken away. Comparing it with what the radius wants is what
     * decides between a rebuild (inward) and a component removal (outward), and reading it as
     * "has a MeshCollider" instead would make an empty chunk rebuild itself for ever.
     */
    bool has_collision = false;

};

/**
 * @struct StreamCentre
 * @brief The latched chunk the loaded region is centred on.
 *
 * The centre must be a *step* function of where the camera is, not a continuous one. The
 * candidate it is fed moves every frame -- a camera viewing the terrain from afar is streamed
 * around what it LOOKS at, and that point sweeps tens of metres across the ground for a few
 * degrees of yaw. Following it directly drops and rebuilds whole rings for a camera that never
 * moved. See latch_stream_centre().
 */
struct StreamCentre {
    ChunkCoord   centre{};          /**< What the region is centred on now. */
    ChunkCoord   candidate{};       /**< The candidate `held` frames of agreement are counting. */
    std::int32_t held  = 0;         /**< Consecutive frames `candidate` has been asked for. */
    bool         valid = false;     /**< False until the first centre is adopted. */
};

/** @brief Frames a new candidate must hold before the region moves to it (see StreamCentre). */
inline constexpr std::int32_t k_recentre_frames = 6;

/**
 * @brief Advances a latched stream centre by one frame and returns the centre to stream around.
 *
 * Pure, so the policy can be tested without a camera. Three cases, in order:
 *
 *  - **No centre yet**, or the candidate is half a view away (a teleport, a scene load, or just
 *    a camera moving faster than the latch): adopt it at once. Past half the radius the region
 *    no longer comfortably covers the camera, and lagging further would mean holes ahead.
 *  - **The candidate is the current centre**: nothing to do, and the count resets -- so a
 *    candidate that flickers between two chunks never accumulates a move.
 *  - **Anything else**: adopt only once the same candidate has been asked for
 *    `k_recentre_frames` consecutive frames.
 *
 * @param state       The latch, advanced in place.
 * @param candidate   The chunk this frame would like to centre on.
 * @param view_radius The loaded radius, in chunks; half of it is the jump taken at once.
 * @return The centre to stream around this frame.
 */
inline ChunkCoord latch_stream_centre(StreamCentre& state, const ChunkCoord& candidate,
                                      std::int32_t view_radius) {
    const std::int32_t jump = std::max<std::int32_t>(1, view_radius / 2);
    if (!state.valid || chunk_distance(candidate, state.centre) >= jump) {
        state.centre    = candidate;
        state.candidate = candidate;
        state.held      = 0;
        state.valid     = true;
        return state.centre;
    }
    if (candidate == state.centre) {
        state.candidate = candidate;
        state.held      = 0;
        return state.centre;
    }
    if (candidate == state.candidate) {
        if (++state.held >= k_recentre_frames) {
            state.centre = candidate;
            state.held   = 0;
        }
    } else {
        state.candidate = candidate;
        state.held      = 1;
    }
    return state.centre;
}

/**
 * @class TerrainComponent
 * @brief Scene-authored terrain configuration, and the world state built from it.
 */
class TerrainComponent : public coopa::scene::Component {
public:
    using SkinnedMeshSource = coopa::gfx::engine::data::SkinnedMeshSource;

    /**
     * @brief Out of line, not inline, on purpose.
     *
     * `runtime` is a unique_ptr to a type this header only forward-declares, and an inline
     * constructor has to be able to destroy already-built members if a later one throws -- which
     * needs that type complete. Defining both here would put the system's header on every
     * translation unit that merely constructs a terrain.
     */
    TerrainComponent();

    /**
     * @brief Cancels and WAITS FOR every in-flight chunk job before letting anything go.
     *
     * Not optional, and not merely tidy. A ChunkBuildJob borrows raw pointers to this
     * component's sampler and tile library (see terrain_chunk.h), so a job still queued or
     * running when this object is destroyed would dereference freed memory -- the classic
     * shutdown-race that only ever reproduces on a fast machine. Waiting here is what makes
     * "the sampler outlives every job that reads it" true rather than aspirational.
     *
     * Closing the handles matters too: coopa::job::JobEngine asserts at shutdown that every
     * handle it handed out was closed, so a scene torn down mid-stream would otherwise end in
     * a leaked-slot warning.
     *
     * Safe by construction in toy::core::Engine, whose `jobs_` is declared first and therefore
     * destroyed last -- after the SceneManager that owns this component.
     */
    ~TerrainComponent() override;

    /**
     * @brief The component's name: always `"Terrain"`, whichever mode it is in.
     *
     * One C++ type serves both modes, under one name. `TileTerrain` and `HeightmapTerrain`
     * remain scene-YAML parser aliases (toyengine/scene/register.cpp) so every existing scene
     * keeps loading untouched; this is what a freshly authored or re-saved terrain is called.
     */
    std::string type_name() const override { return "Terrain"; }

    /**
     * @brief Which model this terrain carries its shape in -- the one switch the rest reads.
     *
     * `Tiles` uses `params`, `tile_set` and the stored `.tiles`; `Heightmap` uses `geometry`,
     * `layers` and the PNG sidecars. The fields of the other mode are inert, not invalid.
     */
    TerrainMode mode = TerrainMode::Tiles;

    // ------------------------------------------------------------------
    // Authored configuration -- everything a scene YAML sets.
    // ------------------------------------------------------------------

    /** @brief How the generated world is cut into tiles and chunks. */
    TerrainParams params;

    /**
     * @brief Which camera this follows -- the one the host renders the scene from by default.
     *
     * `use_main_camera: false` plus `camera: <object name>` points it at a camera of its own,
     * for a view that should stream around something other than the player (a chase camera, a
     * map view). See toyengine/scene/view_camera.h.
     */
    toy::scene::CameraRef camera_ref;

    /**
     * @brief The mapcoopa settings a bake generates the world with -- AUTHORED values (see
     *        coopa::maps::derived_config(), applied at bake time).
     *
     * Starts as default_generator() -- the map a bare `mapcoopa` run makes, in mapcoopa's natural
     * terrain model -- and the
     * scene's `generator:` block holds mapcoopa's own config keys for whatever differs
     * (map_yaml.h's names; older scenes' flat keys -- `seed`, `shape`, `sea_level`... -- still
     * load into it). Only a bake reads it: the tiles are the world from then on.
     */
    /**
     * @brief The `generator:` block this terrain was authored with, as parsed.
     *
     * Not what generates: a toy::mapgen::MapGeneratorComponent owns generation and is
     * synthesised beside the terrain from this block (toyengine/scene/register.cpp). The field
     * is kept because the editor's World Generator reads it back to tell when a re-parse has
     * landed, and it is written to the scene file as the terrain's own key.
     */
    coopa::maps::MapConfig generator;

    // --- The tile set: the template every column is built from (see tile_topology.h) ---

    /** @brief The default tile set: an object asset path, e.g. `objects/terrain/tileset_round`. */
    std::string tile_set = k_default_tile_set;

    /** @brief Per-kind tile-set overrides, indexed by TileKind; empty = use `tile_set`. */
    std::array<std::string, k_tile_kind_count> kind_tile_sets;

    /** @brief The stock voxel (square block) tile set; also what a terrain without `tile_set` uses. */
    static constexpr const char* k_default_tile_set = "objects/terrain/tileset_voxel";

    /**
     * @struct StyleEntry
     * @brief One distinct tile set the terrain uses (the library's "style"), resolved by the
     *        parser from `tile_set` + `kind_tile_sets` (or the legacy `styles:` map).
     */
    struct StyleEntry {
        std::string name;                  /**< For log lines: the set's path or legacy style name. */
        std::string prefix;                /**< The tile-set object path (or a legacy mesh prefix). */
        bool        round_kind_corners = true; /**< The tile set's own `round_kind_corners`. */
    };

    /** @brief The distinct tile sets, in first-use order; style 0 is the default. */
    std::vector<StyleEntry> styles;

    /**
     * @brief The style each surface kind's cells are shaped with, by style index; kinds not
     *        listed take `default_style`.
     */
    std::array<int, k_tile_kind_count> kind_styles = {-1, -1, -1, -1, -1, -1, -1,
                                                     -1, -1, -1, -1, -1, -1};

    /** @brief The style for kinds `kind_styles` leaves unassigned (-1 entries). */
    int default_style = 0;

    // --- Collision ---

    /** @brief Give every live chunk a static MeshCollider of its own drawn surface. */
    bool collision = true;

    /** @brief physics_materials/<name>.yaml for the chunk colliders (optional). */
    std::string physics_material;

    /** @brief Material every chunk's MeshRenderer is given; the atlas lives here. */
    coopa::gfx::engine::components::PBRMaterial material;

    /**
     * @brief The surfaces this terrain can wear, and the vocabulary both modes name them in.
     *
     * A heightmap tile blends them by the splat weights painted over it; a tiles-mode tile names
     * one per face through its 4-bit surface nibble. So a brush, a scatter mask and a gameplay
     * query all mean one index, whichever mode they are looking at. Empty in Tiles mode means
     * the built-in set (`builtin_tile_layers()` in tile_types.h), which is what makes a tile
     * world with no `layers:` look as it always has.
     *
     * At most `k_terrain_layer_count`; only the first `k_heightmap_layer_count` can be painted
     * by weight, which is what two RGBA8 splat maps hold.
     */
    std::vector<TerrainLayer> layers;

    /**
     * @brief The layers this terrain actually wears.
     *
     * `layers` when a scene authored any, and the built-in tile set otherwise -- which is what an
     * empty list MEANS on a tile world, not an absence. Anything resolving a layer must go
     * through here rather than reading `layers` directly, or a tile terrain that never wrote the
     * key looks like it has no surfaces at all.
     */
    const std::vector<TerrainLayer>& effective_layers() const;

    /** @brief The index of the layer called `name`, or -1 if this terrain has no such layer. */
    int layer_index(const std::string& name) const;

    /**
     * @brief How the terrain's water looks and behaves -- the `water:` block, the same keys as a
     *        WaterBody (waves, foam, clarity, flow...). Every chunk's water surfaces copy it
     *        (water::copy_water_settings()); rivers take it with calmer waves.
     */
    water::WaterBody water_look = default_water_look();

    /**
     * @brief Radial gravity at the terrain's surface, m/s^2, pulling toward its centre; 0 adds
     *        none.
     *
     * Only a terrain whose streaming policy installs a physics gravity source from it does
     * anything with this -- the built-in flat policy does not, so it is inert unless a project
     * overrides `TerrainSystem::after_terrains_()` (world/terrain_system.h).
     */
    float gravity = 9.81f;

    /** @brief The terrain's stock water look: small waves for a world of one-metre tiles. */
    static water::WaterBody default_water_look();

    // ------------------------------------------------------------------
    // Streaming -- Tiles mode only. Heightmap mode streams by distance alone
    // (HeightmapTerrainSystem); these knobs are inert on it.
    // ------------------------------------------------------------------

    /**
     * @brief Chunk meshing jobs submitted per frame.
     *
     * A pacing knob, not a limit on parallelism: `max_chunks_in_flight` is what actually bounds
     * how much work is outstanding, and the jobs themselves run on every worker.
     */
    int max_chunk_jobs_per_frame = 16;

    /**
     * @brief Chunks allowed to be meshing at once; 0 means twice the JobEngine's worker count.
     *
     * This, rather than a per-frame submission count, is what keeps a teleport from queueing the
     * whole world at once -- and what keeps the worker pool fed, which a small per-frame count
     * cannot do: four submissions a frame leave a twenty-worker engine idle while the camera
     * waits two seconds for its ground.
     */
    int max_chunks_in_flight = 0;

    /**
     * @brief Owner-thread milliseconds a frame may spend publishing finished chunks.
     *
     * A time slice, because the work is not per chunk: attaching a chunk costs a scene insert, a
     * published asset, its water children's first bake and (near the camera) a physics
     * re-gather, and those differ by an order of magnitude between a chunk of open sea and a
     * chunk of cliff. At least one chunk always lands, so the stream can never stall.
     *
     * Wall clock, so how many chunks a *transient* (a teleport, a first load) spreads over how
     * many frames is machine-dependent. The settled region is not: the same chunks end up
     * loaded either way, so a scripted capture that waits for the world to come up is as
     * reproducible as it ever was.
     */
    float upload_budget_ms = 1.5f;

    /**
     * @brief Chunks within which a chunk is given a MeshCollider; 0 means every loaded chunk.
     *
     * Collision is the most expensive thing a chunk carries: a welded triangle mesh with
     * adjacency and a BVH, a megabyte or two of it, and a `PhysicsSystem::refresh()` whose
     * re-gather is linear in every collider in the scene. Ground a few hundred metres away
     * pays all of that for contacts that never happen. Raise it past where your physics
     * actually is -- a body resting on a chunk outside this radius has no ground.
     */
    int collision_radius = 4;

    /**
     * @brief Chunks kept whole after leaving view, to be re-attached if the camera comes back.
     *
     * Turning round at a chunk boundary, or walking back ten metres, otherwise re-meshes,
     * re-uploads, re-bakes the water and rebuilds the collider BVH of ground that was complete
     * a moment ago. A parked chunk costs its GPU mesh (a megabyte or two); 0 disables the tier.
     */
    int dormant_chunks = 32;

    /**
     * @brief Build a chunk's native tile geometry only while it is near enough to draw it, and
     *        the coarsest `field` tier otherwise.
     *
     * For a world that never evicts a chunk -- small enough to be seen whole, so everything
     * stays resident. Every chunk's full voxel geometry is otherwise built at load and kept for
     * the life of the scene, even though when the world is held whole in frame not one pixel of
     * it is ever drawn. That is most of such a world's memory and most of its load time:
     * measured at 1024 tiles per face and `chunk_size: 64`, 2.6 GB of resident chunk mesh and
     * 4 s of meshing.
     *
     * With this on, a chunk past the finest `field` tier's `screen_size` is built coarse (see
     * ChunkBuildJob::coarse_only) and promoted to a full build as the camera approaches, with a
     * dead band and a dwell so a drifting camera cannot churn it. Rebuilds share the ordinary
     * chunk budget, so a promotion near the camera naturally beats a demotion on the limb.
     *
     * Off by default: it changes what the terrain holds in memory, and its water, colliders and
     * visibility cull all behave the same either way, so a scene opts in. Requires at least one
     * `field` tier in `lods:`, `collision: false` -- a collider must be the chunk's real shape,
     * not a quantised stand-in that changes with the camera -- and a `shaper` that returns true
     * from `ChunkShaper::allows_coarse_builds()`.
     */
    bool coarse_builds = false;

    /**
     * @brief The shape of this terrain's world, or null for the flat Z-up world.
     *
     * Set by whatever parsed the terrain -- a project that curves its world installs its own
     * here, and the engine leaves it null. Held by `shared_ptr<const>` because every in-flight
     * chunk build reads it from a worker thread (see chunk_shaper.h), and the component may be
     * destroyed while those jobs drain.
     */
    std::shared_ptr<const ChunkShaper> shaper;

    /**
     * @brief How this terrain's tiles are laid out, or null for one flat grid under X and Y.
     *
     * Set by whatever parsed the terrain, beside `shaper`. Held by `shared_ptr<const>` because
     * a queued water settle outlives the edit that started it and may outlive this component
     * (see world/tile_grid.h and WaterSettle::topology).
     */
    std::shared_ptr<const TileGrid> topology;

    // ------------------------------------------------------------------
    // Heightmap mode's authored half (`mode: heightmap`). Inert in Tiles mode.
    // ------------------------------------------------------------------

    /** @brief Metres covered, x and y. */
    glm::vec2 heightmap_size{64.0f};
    /** @brief Metres at a normalised height of 1 -- the vertical scale of the height plane. */
    float heightmap_height = 64.0f;
    /** @brief Height samples per side (one more than the tile count at `height_sub` 1). */
    int heightmap_resolution = 129;
    /** @brief Layer (splat) texels per side. */
    int heightmap_splat_resolution = 512;
    /** @brief Metres per chunk edge -- the streaming, drawing and collision unit. */
    float heightmap_chunk_size = 32.0f;
    /**
     * @brief Height samples per TILE edge; 1 means the tile's own `steps` IS the ground (a
     *        terraced read, no height plane at all) -- Heightmap mode defaults to 2 so it always
     *        gets one, matching every scene authored before this field existed. Raising it is
     *        what "sub-resolution determines detail" means for a hand-sculpted smooth world:
     *        `heightmap_resolution: 129` with `height_sub: 8` is sixteen one-metre-apart tiles,
     *        eight samples each.
     */
    int height_sub = 2;

    /**
     * @brief A heightmap/splat PNG to import on first bake (`import: { height: ..., layer0:
     *        ..., layer1: ... }`), one-shot like a mapcoopa bake -- once the import lands and
     *        the field is saved, a later load reads the `.terra` file and never imports again.
     *        Empty means no import; `sync_field()` is what actually performs it.
     *
     * Any source PNG works regardless of its own resolution (terra_image.h resamples), which is
     * the point: an exported DEM, a World Machine heightmap, or a hand-painted splat set can all
     * be dropped in without matching this terrain's grid exactly.
     */
    std::string import_height_path;
    std::string import_layer0_path; /**< @brief Layers 0-3's splat PNG (RGBA8, one channel each). */
    std::string import_layer1_path; /**< @brief Layers 4-7's splat PNG. */

    /**
     * @brief One-shot water fill: every basin whose bed lies under `fill_water_level` takes
     *        water at that level, once, on the same never-baked field the PNG import above
     *        fires on.
     *
     * Water is per-tile data (TerraCell::water_kind / water_level), not a file, so until this
     * existed the only ways to put a lake on a heightmap terrain were painting it in Terrain
     * Mode or letting a MapGenerator bake write it -- neither of which a hand-authored,
     * headless scene can use. A separate planar WaterBody is NOT a substitute: it is a flat
     * sheet that knows nothing about the bed, so it is occluded wherever the terrain happens to
     * sit above it, and it has no shoreline (see `shore_clearance` and `water_skirt_tiles`,
     * which only apply to the terrain's own water).
     *
     * The level is in the terrain's own LOCAL height space -- metres above the terrain object's
     * origin, the same space as TerraCell::water_level and TerraData::ground_at_tile(), running
     * 0..`height`. It is NOT a world Z: a terrain offset in Z by its Transform (as a scene does
     * to put a pan at world 0) would then silently produce no water at all, because no tile's
     * bed compares below a world-space level.
     */
    bool        fill_water = false;        /**< @brief Whether fill_water_level is set at all. */
    float       fill_water_level = 0.0f;   /**< @brief The water SURFACE, absolute metres. */
    std::string fill_water_kind = "lake";  /**< @brief WaterKind: `lake` | `ocean` | `river`. */

    /**
     * @brief Screen-space tessellation of the shared chunk patch: detail near the camera.
     */
    struct Tessellation {
        bool  enabled = true;
        float edge_pixels = 8.0f;     ///< Target triangle edge on screen: detail falls off with distance by itself.
        float max_factor = 64.0f;     ///< Cap on splits per patch edge (clamped to the device's limit).
        float max_distance = 0.0f;    ///< "Detail distance": beyond, the base patch only. 0 = min(view_distance, 2000 m).
    } tessellation;

    /// Quads per chunk side before tessellation (the far-away shape). 0 = automatic: 4 with
    /// tessellation (it adds the near detail), 32 on a device without.
    int patch_resolution = 0;

    /// Chunks are kept only within this many metres of the camera. < 0 (`auto`, the default):
    /// the main camera's far clip -- everything it could draw; frustum culling does the rest.
    /// A number is a hard cap: a top-down or close-camera game where only nearby ground is ever
    /// seen, or a very large terrain, never pays for far chunks (draws, shadows, gather).
    float view_distance = -1.0f;

    int  layer_texture_size = 1024; ///< Texels per side every layer texture is resized to.
    bool deep_snow = false;         ///< Deep snow (and its trenches) piles on flat ground when it snows.
    bool puddles = true;            ///< Rain gathers in hollows.
    bool cast_shadows = true;

    std::vector<std::string> layer_albedo_paths; ///< Resolved per layer (empty = none).
    std::vector<std::string> layer_normal_paths;

    /** @brief World position of the grid's (0, 0) corner at height 0 (the owner's position). */
    glm::vec3 origin() const;

    /** @brief Runtime state HeightmapTerrainSystem attaches; opaque here. */
    std::unique_ptr<HeightmapTerrainRuntime> runtime;

    /**
     * @brief Metres past which a chunk stops casting shadows (MeshRenderer::shadow_max_distance);
     *        0 leaves every loaded chunk in every cascade. Shared with Tiles mode.
     */
    float shadow_distance = 0.0f;

    /**
     * @brief Heightmap mode only: owner-thread milliseconds a frame may spend spawning chunks
     *        and refreshing their water.
     *
     * Unlike Tiles mode, nothing in HeightmapTerrainSystem is jobified (see its file comment):
     * spawning a chunk and rebuilding its water both run on this thread, so a teleport across a
     * big terrain -- or the first frame after switching INTO heightmap mode, when every chunk in
     * view is missing at once -- must spread across frames itself rather than paying for all of
     * them in one. At least one chunk always lands, so the stream can never stall (mirrors
     * `upload_budget_ms`'s rule above, Tiles mode's equivalent).
     */
    float chunk_budget_ms = 2.0f;

    // ------------------------------------------------------------------
    // Runtime state -- driven by TerrainSystem, not by scene YAML.
    // ------------------------------------------------------------------

    // ------------------------------------------------------------------
    // The stored data (terra_data.h, terra_store.h).
    // ------------------------------------------------------------------

    /**
     * @brief The `.terra` file, as authored (`tiles:` in Tiles mode, `data:` in Heightmap mode);
     *        default `terrain/<object>.terra` beside the scene.
     */
    std::string data_file;

    /**
     * @brief The terrain itself: shape, layers, water, biome and climate, in the one vocabulary
     *        every meshing style reads. Shared through TerraStore, so re-parsing the component
     *        keeps the live (possibly unsaved) data. Attached by the parser and by sync_field();
     *        edit through it -- write cells, then mark_tiles_dirty() -- and the touched chunks
     *        re-mesh.
     */
    TerrainField field;

    /**
     * @brief Brings `field` in step with this terrain's authored shape, in whichever mode it is.
     *
     * Idempotent, and cheap when nothing moved: it touches TerraStore only when the computed
     * geometry has actually drifted from what `field` already carries.
     */
    void sync_field();

    /** @brief The field plus this terrain's world origin -- what GroundProbe and scatter read. */
    TerrainFieldView field_view() const;

    /**
     * @brief Bakes the world when the tiles need it (first use with no file, or a Regenerate):
     *        generates the mapcoopa map off the calling thread, then fills the tiles from it.
     *        Idempotent; a terrain whose tiles loaded from a file never generates anything.
     *
     * @param jobs The shared JobEngine, or null to run inline on the calling thread.
     */
    /**
     * @brief Remembers the job engine, for draining chunk jobs in the destructor.
     *
     * Generating a world is toy::mapgen::MapGeneratorComponent's; this is only the handle the
     * chunk pipeline needs, and it outlives any bake by the whole life of the scene.
     */
    void set_jobs(coopa::job::JobEngine* jobs) { jobs_ = jobs; }

    /**
     * @brief Remembers the TerrainSystem ticking this terrain, so the destructor can tell it to
     *        forget this pointer before it dangles (see TerrainSystem::forget_terrain()).
     */
    void set_streaming_system(TerrainSystem* system) { streaming_system_ = system; }

    /**
     * @brief Advances a bake: builds the sampler from a finished map, runs the bake job, and
     *        hands the result to the tiles.
     *
     * @return True on the frame the baked tiles land.
     */


    /** @brief True while a bake (map generation + fill) is in flight. */
    /**
     * @brief True while a map is being generated for this terrain, or applied to it.
     *
     * Set by toy::mapgen::MapGeneratorSystem. The terrain reports its own state without knowing
     * what produces it, which is what lets the editor show "Regenerating..." unchanged.
     */
    bool baking() const { return baking_; }

    /** @brief Set by the map generator system while it works on this terrain. */
    bool baking_ = false;

    /** @brief True once there is data and the tile sets are baked -- i.e. chunks can build. */
    bool is_ready() const { return !field.empty() && library_.is_baked(); }

    /** @brief The map sampler from the last bake (built once a bake has run this session). */
    /**
     * @brief The map last applied to this terrain, or null if none ever was.
     *
     * Shared with the toy::mapgen::MapGeneratorComponent that applied it, so gameplay can read
     * the world behind the ground -- biomes, regions, countries, rivers, settlements -- long
     * after the bake. A terrain sculpted or imported rather than generated simply has none.
     */
    std::shared_ptr<const TerrainSampler> applied_map;

    // --- Gameplay queries (world space; owner thread) ---

    /** @brief The tile under a world position, or false off the terrain. */
    bool tile_at(const glm::vec3& world, glm::ivec2& tile) const;
    /** @brief The stored cell under a world position (biome, temperature...), or null. */
    const TileCell* record_at(const glm::vec3& world) const;
    /** @brief World height of the ground under a world position (the bed, under water). */
    float height_at(const glm::vec3& world) const;

    /**
     * @brief The state of the chunk covering a world position, or nothing where no chunk
     *        covers it (off the terrain, or a chunk the streamer has let go of).
     *
     * @param world A world-space position; its z is ignored.
     * @return The chunk's ChunkState, or std::nullopt.
     */
    std::optional<ChunkState> chunk_state_at(const glm::vec3& world) const;

    // --- Runtime editing (tile_edit.h, tile_water.h; owner thread) ---

    /**
     * @brief Raises (or lowers) the ground of `rect` by `delta` steps and lets the water follow.
     *
     * The ground moves at once; the water is queued (water_settles) and spreads over the next
     * frames at `water_settle_budget` tiles each, because a hole dug beside the sea floods as
     * far as the basin runs -- thousands of tiles, and a chunk rebuild for each chunk they
     * touch. Spread over frames it is a bounded cost, and the water is *seen* to run in.
     *
     * @return The tiles changed this instant -- not counting water still to arrive.
     */
    IRect raise_tiles(const IRect& rect, int delta);

    /** @brief Sets the ground of `rect` to `steps` (under water, the bed); water follows as above. */
    IRect set_tile_height(const IRect& rect, int steps);

    /** @brief Paints `rect`'s surface kind (and, with `side`, the matching wall kind). */
    IRect paint_tiles(const IRect& rect, TileKind kind, bool side = true);

    /**
     * @brief raise_tiles() around a world position: the square of `radius_tiles` either side of
     *        the tile under `world`.
     *
     * @return False when `world` is off the terrain.
     */
    bool raise_at(const glm::vec3& world, int radius_tiles, int delta);

    /**
     * @brief raise_tiles() for a world with enclosed spaces in it: moves the one surface of each
     *        column of `rect` that lies at `height_steps`, through the spans (tile_edit.h).
     *
     * What a runtime tool calls when the ground it is editing may have rock over it -- or BE the
     * rock over something. Breaking through is allowed: a roof milled through opens the space
     * under it to the sky, a floor raised into its ceiling closes it. The open sheet is queued
     * exactly as raise_tiles() queues it; water sealed inside a span is clamped, not settled.
     *
     * @return The tiles changed this instant -- not counting water still to arrive.
     */
    IRect raise_tile_surface(const IRect& rect, float height_steps, TileSurface surface, int delta);

    /**
     * @brief raise_tile_surface() around a pick: the square of `radius_tiles` either side of the
     *        tile `hit` landed on, moving the surface the hit itself names.
     *
     * Takes the hit rather than a world position, which raise_at() has to: a hit already knows
     * which of a column's surfaces was aimed at, and on a grid that is not a plane a position
     * alone cannot be turned back into a height. The brush is clipped by the layout, exactly as
     * raise_at() clips one.
     *
     * @return False when the hit is off the terrain, or when nothing moved.
     */
    bool raise_surface_at(const TileHit& hit, int radius_tiles, int delta);

    /**
     * @brief Casts a world-space ray at the tile columns; the hit is in the terrain's own space
     *        (TileHit). A flat world marches the grid; a `topology` marches its own surface.
     *
     * What a digging tool picks with -- and it works with no colliders, which a terrain drawn
     * for its own sake tends not to have.
     */
    bool raycast_tiles(const glm::vec3& origin, const glm::vec3& dir, float max_t, TileHit& hit) const;

    /**
     * @brief The four world-space corners of a tile RANGE's top face, anticlockwise -- what a
     *        hover outline or a placement preview is drawn from.
     *
     * Follows the ground: under a `topology` the corners are four points on its surface, not a
     * flat quad.
     * The height is the range's middle tile's, so an outline over a slope sits on it rather
     * than hovering at one end.
     *
     * @param rect   The tiles to outline (a single tile is a 1 x 1 rect).
     * @param lift   Metres to raise the corners off the surface, so the line is not coplanar
     *               with the ground it outlines.
     * @return False when the range is off the terrain.
     */
    bool tile_outline(const IRect& rect, std::array<glm::vec3, 4>& corners, float lift = 0.0f) const;

    /**
     * @brief Settles in flight, drained by TerrainSystem a budget at a time (see raise_tiles()).
     *
     * Several can be live at once -- digging again before the last flood finished simply queues
     * another, and they share the frame's budget in order.
     */
    std::deque<WaterSettle> water_settles;

    /** @brief Tiles of water the settles may move per frame, over all of them. */
    int water_settle_budget = 256;

    /**
     * @brief Whether a world position is on a chunk that is streamed in.
     *
     * What gameplay content placed on the ground -- a corpse, a dropped item, a spawned camp --
     * should key its lifetime to: it is exactly "this ground is loaded, drawing and collidable
     * (or a frame from being so)". A Queued or Meshing chunk counts, since a Live chunk being
     * rebuilt passes through Meshing while still drawing; a Dormant or Retiring one does not --
     * it is out of range, off the scene tree, and has no ground left to stand on.
     *
     * @param world A world-space position; its z is ignored.
     * @return True if that chunk is loaded.
     */
    bool chunk_loaded_at(const glm::vec3& world) const;

    /** @brief The tile revision TerrainSystem has applied to the chunk table. */
    std::uint64_t applied_tile_revision = 0;

    /** @brief The latched centre of the loaded region (see latch_stream_centre()). */
    StreamCentre stream_centre;

    /**
     * @brief A build job to fill in, from the pool if one is free.
     *
     * Pooled for the capacity, not the object: a chunk's pad, vertex and index buffers are a
     * couple of megabytes between them, and a streaming camera submits several chunks a frame.
     */
    std::shared_ptr<ChunkBuildJob> take_build_job();

    /**
     * @brief Offers a finished job back to the pool. Keeps it only if nothing else holds a
     *        reference -- a cancelled job may still be running, and its buffers are its own.
     */
    void recycle_build_job(std::shared_ptr<ChunkBuildJob> job);

    /** @brief The baked tile sets; read concurrently by chunk jobs once is_ready(). */
    const TileMeshLibrary& library() const { return library_; }

    /** @brief The chunk table, keyed by chunk coordinate. Owned by TerrainSystem. */
    std::unordered_map<ChunkCoord, TerrainChunk>& chunks() { return chunks_; }

    /** @brief The chunk table, for read-only inspection. */
    const std::unordered_map<ChunkCoord, TerrainChunk>& chunks() const { return chunks_; }

    /** @brief The asset handle for one tile-set piece; set by the "TileTerrain" scene parser. */
    void set_style_piece_source(std::size_t style, TilePiece piece,
                                coopa::asset::AssetHandle<SkinnedMeshSource> handle);

    /**
     * @brief Bakes the loaded tile-set pieces into the library, once every one has settled.
     *
     * Deliberately NOT done from a worker: an AssetHandle is a view onto a slot the
     * AssetManager mutates, so it is only safe to dereference on the owner thread. Everything
     * a chunk job touches is copied out of those handles here (see tile_mesh_library.h).
     *
     * @return True on the frame the library becomes baked; false while still waiting.
     */
    bool poll_tile_sets();

    /**
     * @brief Keeps a retired chunk's collision mesh alive a while: the physics world, or an
     *        async navmesh bake, may still read the shape it snapshotted. Owned by TerrainSystem.
     */
    void retire_collision(std::shared_ptr<const coopa::physx::geometry::TriangleMesh> mesh, std::uint64_t frame);

    /** @brief Drops retired collision meshes older than `frame - keep_frames`. */
    void release_retired_collision(std::uint64_t frame, std::uint64_t keep_frames);

private:
    /// Bakes every loaded piece and maps kinds onto styles. A piece that failed to load is
    /// reported once and left to TileMeshLibrary::finish_styles()'s fallbacks.
    void bake_styles_();

    /// A world position in the terrain object's own space (where the tiles live).
    glm::vec3 to_local_(const glm::vec3& world) const;
    /// Starts a settle over `changed` and queues it for TerrainSystem to spend the budget on.
    void queue_settle_(const IRect& changed);

    coopa::debug::Logger logger_; /**< Named "terrain": the tile sets and the chunk pipeline log through it. */
    coopa::job::JobEngine* jobs_ = nullptr; /**< Non-owning; only for draining jobs in the destructor. */
    TerrainSystem* streaming_system_ = nullptr; /**< Non-owning; only to forget this pointer in the destructor. */
    bool warned_no_tile_set_ = false; /**< Latches the "tile set failed" message to one line. */

    TileMeshLibrary library_;

    std::vector<std::array<coopa::asset::AssetHandle<SkinnedMeshSource>, k_tile_piece_count>> style_sources_;

    std::unordered_map<ChunkCoord, TerrainChunk> chunks_;

    /// Free build jobs, kept for their buffers' capacity (take_build_job()).
    std::vector<std::shared_ptr<ChunkBuildJob>> job_pool_;
    /// Jobs the pool holds at most; past this a returned job is simply dropped.
    static constexpr std::size_t k_job_pool_max = 8;

    /// Collision meshes of retired chunks, with the frame they retired on (retire_collision()).
    std::deque<std::pair<std::uint64_t, std::shared_ptr<const coopa::physx::geometry::TriangleMesh>>> retired_collision_;
};

/**
 * @brief Whether the chunk at `coord` should carry a MeshCollider, with the region centred on
 *        `centre` (see TerrainComponent::collision_radius).
 *
 * A `topology` that collides everywhere has no radius: such a world is small and walked all
 * over, and a ring there would only mean ground solid in front of you and not behind.
 *
 * @param terrain The terrain, for `collision` and `collision_radius`.
 * @param coord   The chunk in question.
 * @param centre  The chunk the loaded region is centred on.
 */
bool terrain_wants_collision(const TerrainComponent& terrain, const ChunkCoord& coord,
                             const ChunkCoord& centre);

} // namespace world
} // namespace toy

#endif // TOYENGINE_WORLD_TERRAIN_COMPONENT_H
