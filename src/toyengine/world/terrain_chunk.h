/**
 * @file terrain_chunk.h
 * @brief One chunk of terrain: sampling its columns, assembling them from the tile sets' pieces
 *        into a single vertex/index buffer (and, optionally, a collision mesh), and the
 *        bookkeeping the streamer wraps around that.
 *
 * The meshing functions here are **pure**: they read a sampler and a baked tile library, and
 * write a ChunkMeshData. No Scene, no AssetManager, no globals. That is what lets them run on a
 * coopa::job worker (which is where they do run -- see terrain_system.h) and what lets the
 * `world` test group exercise them with no device at all.
 *
 * ### Why the GPU buffers are created here too
 *
 * ChunkBuildJob::run() also builds the chunk's `Mesh` -- on the worker, not on the owner thread.
 * A chunk is 20k-50k vertices, so creating and filling its buffers is two `vmaCreateBuffer`
 * calls and a couple of megabytes of memcpy, and doing that in the frame the chunk lands is a
 * visible hitch. It is safe off-thread by construction, not by luck:
 *
 *   - `coopa::gfx::memory::Allocator` does NOT pass VMA_ALLOCATOR_CREATE_EXTERNALLY_SYNCHRONIZED_BIT,
 *     so VMA synchronises itself, and `vkCreateBuffer` / `vkBindBufferMemory` need no external
 *     synchronisation of their own.
 *   - `Buffer`'s constructor does nothing but `vmaCreateBuffer`, and `Buffer::upload()` is a
 *     memcpy into that allocation's persistent mapping.
 *   - The buffers are private to this job until the owner thread publishes them, so no other
 *     thread -- and no in-flight GPU work -- can be looking at them. A cancelled job's mesh is
 *     destroyed with the job, which is likewise safe: nothing ever drew it.
 *
 * Everything that is genuinely single-owner stays on the owner thread: the AssetManager, the
 * Scene, and the physics world (see terrain_system.h's thread split).
 *
 * ### Exposure, and the one-tile pad
 *
 * A column shows its top always, and a wall only for the steps that stand proud of the
 * neighbour on that side. Testing that at a chunk's edge needs the neighbouring chunk's
 * columns, so sampling covers `(chunk_size + 2)^2` columns -- the chunk plus a one-tile skirt --
 * and meshing only walks the interior. Without the pad, every chunk would assume air beyond its
 * border and wall itself in, and the world would be a grid of visible boxes.
 *
 * The pad is what makes chunks independent: two neighbouring chunks meshed on two different
 * threads, in either order, agree on their shared border because both sampled it.
 */

#ifndef TOYENGINE_WORLD_TERRAIN_CHUNK_H
#define TOYENGINE_WORLD_TERRAIN_CHUNK_H

#include <glm/glm.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>


#include <toyengine/world/terrain_field.h>
#include <toyengine/world/terrain_params.h>
#include <toyengine/world/tile_mesh_library.h>

namespace coopa::physx::geometry {
class TriangleMesh;
}

namespace coopa::gfx::core {
class Device;
}
namespace coopa::gfx::memory {
class Allocator;
}

namespace toy {
namespace world {

/// Sampling a chunk straight from a generated map is the map's side of the bridge
/// (toyengine/mapgen/terrain_sampler.h); only the overload below names it, by reference.
class TerrainSampler;
/// The world's shape, applied to a chunk's finished geometry. See chunk_shaper.h.
class ChunkShaper;
/// How a terrain's tiles are laid out. See tile_grid.h.
class TileGrid;

/**
 * @struct ChunkMeshData
 * @brief A chunk's merged CPU geometry, ready for Mesh::from_arrays().
 *
 * Object-space: positions are relative to the chunk's own origin, not the world's, so the chunk
 * SceneObject's Transform carries the placement and the vertex data stays small and reusable.
 */
struct ChunkMeshData {
    std::vector<coopa::gfx::engine::data::Vertex> vertices;
    std::vector<std::uint32_t>                    indices;

    /**
     * @brief The tallest column this chunk's pad held (its own tiles, not the neighbour skirt),
     *        in steps -- a byproduct of mesh_chunk_styled()'s per-tile walk, not a second pass.
     *        A streaming policy's visibility cull reads this per chunk; see TerrainChunk::max_steps.
     */
    std::int32_t max_steps = 0;

    /** @brief True when there is nothing to draw -- an all-air chunk beyond the map, say. */
    bool empty() const { return vertices.empty() || indices.empty(); }

    void clear();
};

/**
 * @struct ChunkWaterData
 * @brief One kind of a chunk's water surface (still or flowing), ready for
 *        toy::water::WaterBody::set_geometry(): triangle triples, chunk-local.
 */
struct ChunkWaterData {
    std::vector<glm::vec3>     positions;
    std::vector<glm::vec2>     uvs;      /**< Flowing: `u` runs downstream (water_flow_bake.h). */
    /**
     * Water depth (m) under each corner, from the tiles: mean of (surface - bed) over the
     * flooded tiles sharing the corner -- the same tile set the corner's height averages, read
     * from the pad, so two chunks assign their shared edge identical depths. 0 at a skirt corner
     * no flooded tile touches (the shoreline). WaterBody bakes with these instead of raycasts.
     */
    std::vector<float>         depths;
    /**
     * Wave height multiplier (0..1) at each corner: 1 over still water, TerrainParams::
     * river_wave_scale over a river, the mean of the flooded tiles sharing the corner between the
     * two -- the same tiles its height and depth average, so two meshes meeting at a corner scale
     * their waves identically there and never pull it apart.
     */
    std::vector<float>         wave_scales;
    std::vector<std::uint32_t> indices;
    /// A shaped chunk's water is given in its own frame (WaterBody::local_frame): `frame` maps it
    /// to the chunk's space -- local Z out from the centre at the chunk's own centre. Identity, and
    /// unused, on a flat terrain.
    glm::mat4                  frame{1.0f};
    bool                       local_frame = false;
    /**
     * @brief What this surface is made of, as the column fluid code (`k_water_*`).
     *
     * `k_water_still` / `k_water_flowing` is the terrain's OWN fluid -- water on nearly every
     * world, and whatever `TerrainComponent::water_look` names on one whose seas are something
     * else -- while `k_water_lava` is molten rock, the one fluid that stands beside another on
     * the same world (a vent's crater on an otherwise ordinary map). So the column's job is to
     * name a fluid that DIFFERS from the terrain's, and anything it does not name the terrain
     * answers for.
     *
     * Read off the COLUMNS, which is what makes it survive a reload: what fills a basin is
     * stored per tile, so a world opened from its `.terra` carries it exactly as a world that
     * has just been generated does. Deriving it from the generator instead would make the look
     * a property of the moment the world was built, and a terrain that is loaded rather than
     * generated -- which is every terrain, the second time -- would come back as water.
     */
    std::uint8_t               fluid_code = k_water_none;

    /** @brief Whether this surface is molten rock. */
    bool lava() const { return fluid_code == k_water_lava; }

    bool empty() const { return indices.empty(); }
    void clear() {
        positions.clear();
        uvs.clear();
        depths.clear();
        wave_scales.clear();
        indices.clear();
        fluid_code = k_water_none;
    }
};

/**
 * @enum WaterBand
 * @brief Which open band of a column a water build reads.
 *
 * A column has one open band in the ordinary case -- the air over its ground -- and a column
 * with a roof over it has another under every roof. Each band is its own water surface at its
 * own level, so one build pass can only ever describe one of them.
 */
enum class WaterBand : std::uint8_t {
    Outer,          /**< @brief The air over the column's outermost surface. */
    DeepestFlooded  /**< @brief The lowest band under a roof that water stands in. */
};

/**
 * @brief Builds a chunk's water surfaces from its columns: one quad per flooded tile, at
 *        `water_inset` (`river_inset` for a river) under the terrace its water fills to, plus a skirt quad under every dry
 *        tile beside water.
 *
 * Each quad corner takes the mean height of the flooded tiles sharing it, so a river stepping
 * down a terrace becomes a slope and two chunks agree on their shared edge (both read it from
 * the pad). The skirt reaches under the banks: the bank is solid to at least the water's
 * terrace, so the skirt is hidden inside it, and the visible shoreline is wherever the flat
 * surface meets the bank's wall -- the tile set's shape, rounded or square. Still water (sea,
 * lake) and flowing water (river) are separate meshes, sharing their seam's vertices.
 *
 * @param pad     The chunk's columns plus skirt.
 * @param params  The tiling and `water_inset`.
 * @param still   Receives the sea and lakes.
 * @param flowing Receives the rivers.
 * @param band    Which open band to read; `Outer` is the air over the ground, and reproduces
 *                exactly what a world with no roof in it has always built.
 * @param still_lava Receives the still surface of a column-recorded divergent fluid (a crater's
 *                lava pool on an otherwise ordinary world), as its own surface so its boundary
 *                is the flooded tiles' own outline. Null merges it into `still` and flips that
 *                whole surface's `fluid_code`, which paints every basin in the chunk with it.
 */
void build_chunk_water(const ColumnPad& pad, const TerrainParams& params, ChunkWaterData& still,
                       ChunkWaterData& flowing, WaterBand band = WaterBand::Outer,
                       ChunkWaterData* still_lava = nullptr);

/**
 * @brief Samples every column a chunk needs, including its one-tile neighbour skirt, from the
 *        generated map directly (tests; baking goes through TerrainSampler::bake()).
 *
 * @param sampler The built world sampler.
 * @param params  The tiling.
 * @param coord   Which chunk to sample.
 * @param out     Receives `(chunk_size + 2)^2` columns.
 */
void sample_chunk_columns(const TerrainSampler& sampler, const TerrainParams& params,
                                 const ChunkCoord& coord, ColumnPad& out);

/**
 * @brief The same, from a terrain's stored field -- what streaming uses. Owner thread: the job
 *        gets the copy, never the field. Past the grid's edge the edge tiles repeat. Reads
 *        `TileCell::steps` directly (never a fresh quantisation of a height plane), so a field
 *        with a height plane meshes exactly as terraced as its maintained `steps` cache says.
 */
void sample_chunk_columns(const TerrainField& field, const TerrainParams& params, const ChunkCoord& coord,
                          ColumnPad& out, const TileGrid* topology = nullptr);

/**
 * @brief Assembles a chunk's columns from its tile sets' authored pieces, chosen by
 *        neighbourhood (see tile_topology.h). The terrain's one mesher: a rounded set and a
 *        square (voxel) set differ only in the pieces they hand it.
 *
 * A column is shaped by ONE tile set (style), its top kind's, from lip to base: a cliff is one
 * shape all the way down, and its soil and stone bands are colour, not geometry. Per column,
 * in a fixed walk (row-major; top, then lateral faces in `k_lateral_faces` order, each as its
 * right half then its left half, cells top-down), so equal pads produce byte-identical buffers
 * whichever worker meshed them:
 *
 * - **Top**: four classified quadrants where any cardinal is exposed or a quadrant is a convex
 *   corner of its kind against level neighbours (only for a set that rounds kind corners);
 *   every other tile (the overwhelmingly common plateau interior) is merged into flat
 *   rectangles of equal height and kind after the walk.
 * - **Surface blend codes** on every vertex (encode_surface_blend()): which kinds a surface may
 *   show, so terrain_styled.frag can round the corners where two kinds meet and let turf
 *   follow the curve of a lip.
 * - **Walls**: per exposed cell and half, the cap (top cell, with the lip) or plain piece for
 *   its end state. Straight halves are merged along each wall line into runs and stamped as
 *   one stretched strip per run -- most of a cliff is straight, and most of a lip's cost is
 *   its round-over rings. A cap run ending against a taller neighbour's wall ends in the
 *   continue taper, its lip easing out so the two walls meet square.
 * - **Section caps** wherever the next piece across a boundary differs: the cell below where a
 *   wall's end state changes with depth, or the next wall along (a straight or concave end)
 *   where the neighbouring column has another style.
 * - **Feet** under convex halves at a real floor, covering the corner the rounding carved out.
 *
 * @param style_override Library style index to mesh every tile in, instead of each tile's own
 *                        `library.style_of(kind)`. -1 (the default) means "use each tile's own
 *                        style", which is what every ordinary chunk build (LOD 0) wants.
 * @param native_border   With `style_override >= 0`, tiles within this many steps of the chunk's
 *                        rim keep their own style instead of the override -- 0 (the default)
 *                        overrides every tile. Unused when `style_override < 0`.
 */
void mesh_chunk_styled(const ColumnPad& pad, const TileMeshLibrary& library,
                              const TerrainParams& params, ChunkMeshData& out,
                              int style_override = -1, int native_border = 0);

/**
 * @brief Re-meshes a chunk's columns as a quantised heightfield: one flat quad per `stride` x
 *        `stride` block of tiles at that block's tallest column, with vertical walls wherever
 *        two blocks differ. No tile pieces, no lip, no corner rounding.
 *
 * What a `TerrainParams::ChunkLod::field_stride` level is built from. Deterministic in cost (a
 * function of `chunk_size / stride`, not of the terrain's shape) and in output, so two workers
 * meshing equal pads emit byte-identical buffers; and pure, with no simplifier involved, so
 * unlike a `ratio` level this one exists on every chunk. Meshed in face space, so
 * a ChunkShaper bends it unchanged.
 *
 * **Why the seam holds.** A block's height is the tallest column it covers, never the mean, and
 * the chunk's boundary walls descend to the neighbouring chunk's OWN column height read from the
 * pad -- the same value that neighbour sampled. So a chunk's coarse surface only ever sits at or
 * above the ground it stands in for, while its boundary wall reaches down to the neighbour's true
 * height: two chunks drawing different levels overlap along the seam rather than opening a hole,
 * whatever levels they picked. With `native_border >= 1` the rim blocks are single tiles, so the
 * coarse surface additionally matches the true heights exactly where it meets a neighbour.
 *
 * @param stride        Tiles per interior block; clamped to at least 1.
 * @param native_border Tiles of the chunk's rim meshed one block per tile; clamped to
 *                      `chunk_size / 2`.
 */
void mesh_chunk_field(const ColumnPad& pad, const TerrainParams& params, std::int32_t stride,
                      std::int32_t native_border, ChunkMeshData& out);

/**
 * @brief Meshes a chunk as ONE continuous height field: what TileTopRule::Surface draws at LOD 0
 *        (`stride` 1) and at every `field` level (`stride` > 1).
 *
 * A grid corner's height is the plain mean of the four columns around it, and its normal the
 * gradient of that same field, so the surface has no terrace, wall or block anywhere. Every level
 * samples the one corner function, so a coarse level interpolates the fine one exactly at its own
 * vertices and a camera crossing a level boundary sees the shape soften rather than change.
 *
 * **Why the seam holds.** The chunk's rim is meshed at one vertex per tile corner at EVERY
 * stride: only the interior is `stride` tiles to a cell, and the ring between the two is zipped
 * with triangles whose vertices are all corners of one or the other. Two chunks sharing an edge
 * therefore emit the same vertices along it, from the same four columns each, whatever levels
 * they draw -- watertight with no skirt and no overlap, and with no T-junction either.
 *
 * Every triangle is emitted with its OWN three vertices, so it can carry its three corner kinds in
 * one exact code (encode_surface_corners()) and its barycentric weights one-hot in the vertices'
 * `tangent.xyz` -- which is what lets a shader blend kinds smoothly across a triangle instead of
 * switching them per tile. `tangent.w` is 1. The tangent is therefore not a tangent on this mesh;
 * a shader drawing it derives its own frame.
 *
 * @param stride Tiles per interior cell; clamped to `[1, chunk_size]`.
 */
void mesh_chunk_surface(const ColumnPad& pad, const TerrainParams& params, std::int32_t stride,
                        ChunkMeshData& out);

/**
 * @brief Averages `mesh`'s normals across the faces meeting at each position, so a level built
 *        from flat quads shades as a rounded surface instead of a staircase.
 *
 * What `TerrainParams::ChunkLod::smooth` turns on, applied to a re-meshed level before it is
 * welded. Positions, triangles and counts are untouched -- this only rewrites `normal` (and the
 * tangent derived from it), so the level keeps the tallest-column seam rule that lets chunks at
 * different levels overlap rather than crack. Faces are weighted by area, and a position whose
 * faces cancel keeps the flat normal it already had.
 *
 * Call it in the level's own space, before any shaping: shared corners are exact grid values
 * there, and the shaping carries the result through unchanged.
 */
void smooth_field_normals(ChunkMeshData& mesh);

/**
 * @brief A static collision mesh of a chunk's drawn surface (welded, with adjacency and a BVH),
 *        or null for an empty chunk. Pure; run on the chunk's worker.
 */
std::shared_ptr<const coopa::physx::geometry::TriangleMesh> build_chunk_collision(const ChunkMeshData& mesh);

/**
 * @brief Which of a welded chunk's vertices sit on its SEAM with the neighbouring chunks -- one
 *        flag per vertex, 1 on the seam.
 *
 * These are the vertices a coarser level may not move. Chunks pick their level from their own
 * size on screen, so neighbours routinely draw at different levels and only meet without a gap
 * if both still carry the vertices they shared at full density. The seam is the chunk's edge in
 * tile space: `0` and `chunk_size * tile_size` on both axes.
 *
 * The flat world's answer, and so what `build_chunk_lods()` uses when there is no ChunkShaper.
 * A shaper has moved the seam by the time locks are wanted, so it supplies its own
 * (`ChunkShaper::seam_locks()`).
 */
std::vector<std::uint8_t> tile_seam_locks(const TerrainParams& params, const ChunkMeshData& mesh);

/**
 * @brief Appends the chunk's coarser levels to `mesh` and returns its LOD table
 *        ([0] = the full chunk); empty when the terrain has no levels configured.
 *
 * What `ChunkBuildJob::run()` does between welding the chunk and uploading it. A `ratio` level
 * shares LOD 0's vertices and holds its seam (chunk_seam_locks()), so it costs index ranges
 * only and no two chunks can crack against each other whichever levels they draw. A `style`
 * level (`TerrainParams::ChunkLod::style >= 0`) instead re-meshes the chunk's own columns in
 * that style, welds independently, and is appended behind every `ratio` level's vertices
 * (`Mesh::simplify_levels` reads `mesh.indices`' size at entry as LOD 0's extent, so `ratio`
 * levels must build first) -- drawn with its own `vertex_offset`, costing the chunk's full
 * vertex set again. Skipped where a ChunkShaper says so (`allows_style_lods()`): a shaper has
 * to be applied before the weld, which a re-mesh in another tile set has no chance to do.
 *
 * A `field` level (`TerrainParams::ChunkLod::field_stride > 0`) is appended the same way, and is
 * the one re-meshed level a shaped world DOES carry: mesh_chunk_field() works in grid space
 * from the same columns LOD 0 used, so `ChunkShaper::shape()` applies to it unchanged.
 *
 * @param pad     The chunk's columns, needed to re-mesh any `style` or `field` level.
 * @param library The chunk's baked tile library, needed to re-mesh any `style` level.
 * @param skip_field_levels How many of the finest `field` levels `mesh` ALREADY holds, because a
 *        coarse build (ChunkBuildJob::coarse_only) meshed one of them in place of the native
 *        geometry. 0 -- the default, and what every full build passes -- appends every
 *        configured level. Above 0, `table[0]` carries that level's own `screen_size` instead of LOD 0's,
 *        the first `n` `field` levels are not appended again, and `ratio`/`style` levels are
 *        ignored outright (simplifying a quantised field mesh is meaningless, and a shaped
 *        world commonly skips `style` anyway).
 * @param shaper The world's shape, applied to every `field` level this re-meshes; null is the
 *        flat world, which needs no shaping.
 */
std::vector<coopa::gfx::engine::data::MeshLod> build_chunk_lods(const TerrainParams& params,
                                                                const ChunkCoord& coord,
                                                                const ColumnPad& pad,
                                                                const TileMeshLibrary& library,
                                                                ChunkMeshData& mesh,
                                                                int skip_field_levels = 0,
                                                                const ChunkShaper* shaper = nullptr);

/**
 * @brief The finest configured `field` level, or null when the terrain has none.
 *
 * Its `screen_size` is the threshold a coarse build is decided by, and the same number the
 * renderer starts asking for LOD 0 at -- so the two agree by construction rather than by a
 * tuned guess. See ChunkBuildJob::coarse_only.
 *
 * @param params The terrain's params.
 * @return The level, or null.
 */
const TerrainParams::ChunkLod* first_field_lod(const TerrainParams& params);

/**
 * @brief A fingerprint of the two water surfaces a chunk was built with.
 *
 * What a rebuild compares to decide whether it may keep the chunk's existing water children
 * rather than hand back fresh ones -- see TerrainChunk::water_hash. Covers every field
 * WaterBody::set_geometry() is given, plus the local frame.
 *
 * @param still        The chunk's sea and lakes.
 * @param flowing      The chunk's rivers.
 * @param cave_still   The water standing under its roofs, when it has any; null for none.
 * @param cave_flowing The flowing water under them; null for none.
 * @param still_lava   The divergent-fluid surface over the ground, when split out; null for none.
 * @param cave_still_lava The divergent-fluid surface under a roof; null for none.
 * @return 0 when the chunk has no water at all, and otherwise a hash of every surface given.
 */
std::uint64_t chunk_water_hash(const ChunkWaterData& still, const ChunkWaterData& flowing,
                               const ChunkWaterData* cave_still = nullptr,
                               const ChunkWaterData* cave_flowing = nullptr,
                               const ChunkWaterData* still_lava = nullptr,
                               const ChunkWaterData* cave_still_lava = nullptr);

/**
 * @struct ChunkBuildJob
 * @brief Everything one chunk-meshing job needs, plus the buffers it writes into.
 *
 * Bundled into a single heap object so the job's closure is one `shared_ptr` -- small enough to
 * live inside coopa::job::TaskWrapper's 48-byte inline buffer, so submitting a chunk allocates
 * nothing beyond this struct.
 *
 * The shared ownership is also what makes cancellation safe: the streamer may drop its own
 * reference the instant a chunk leaves view, and a job still running writes into a buffer that
 * is still alive because the job itself holds the other reference.
 *
 * The columns are COPIED in (`pad`, sampled on the owner thread at submit), so the tiles may be
 * edited while the job runs. `library` is borrowed: it lives on the TerrainComponent, which
 * outlives every job it submits (the streamer waits for in-flight jobs before letting go).
 */
struct ChunkBuildJob {
    ColumnPad              pad;      /**< The chunk's columns plus its one-tile skirt. */
    const TileMeshLibrary* library = nullptr;
    TerrainParams          params;
    ChunkCoord             coord;
    bool                   collision = false; /**< Also build `collision_mesh`. */
    /**
     * @brief Build `collision_mesh` and stop: no LOD levels, no water, no GPU buffers.
     *
     * What a chunk that is already drawing needs when it comes inside `collision_radius` --
     * see TerrainChunk::wants_collision. Meaningless without `collision`.
     */
    bool                   collision_only = false;
    /**
     * @brief Build only the `field` LOD tiers, skipping the chunk's native tile geometry.
     *
     * That skipped mesh_chunk_styled() pass is nearly the whole of such a chunk's cost: a shaped
     * world forces `max_merge = 1`, so every tile emits its own pieces and its own walls, and the
     * result is resident for as long as the scene runs because such a world never evicts a
     * chunk. For the overwhelming majority of a world held in frame, no pixel ever draws it --
     * the finest `field` tier's `screen_size` is the size at which the renderer starts asking
     * for LOD 0, and most of such a world is far smaller than that.
     *
     * The finest `field` tier becomes the mesh, and therefore LOD 0's buffer region. The
     * renderer needs no changes for that: select_lod() ignores `thresholds[0]` and draws level 0
     * for anything above `thresholds[1]`, so the coarse mesh's own finest tier simply stands in.
     *
     * Water is still built -- it reads the `pad`, not the mesh, so a coarse and a full build of
     * the same columns produce the SAME `water_hash`, which is what lets the publish carry the
     * already-baked WaterBody children across a rebuild instead of blinking every ocean on the
     * world each time a chunk promotes.
     *
     * Meaningless with `collision`: a collider is what the chunk is SHAPED like, and a character
     * walking on a quantised field tier -- a different surface depending on where the camera is
     * -- is worse than no optimisation. TerrainSystem resolves this as `want_coarse &&
     * !collision`, so a `collision: true` terrain behaves exactly as it did before this existed.
     * With no `field` tier configured it falls back to a full build: a degradation, not a failure.
     */
    bool                   coarse_only = false;
    /**
     * @brief The shape of the world this chunk belongs to; null is the flat Z-up world.
     *
     * Borrowed, and read on the worker: the TerrainComponent owns it by
     * `shared_ptr<const ChunkShaper>` and outlives every job it submits. See chunk_shaper.h
     * for why implementations must be immutable.
     */
    const ChunkShaper*     shaper = nullptr;
    /**
     * @brief Where `gpu_mesh`'s buffers are created. Null leaves `gpu_mesh` null and the CPU
     *        arrays for the caller to upload (what the pure `world` unit tests do).
     */
    coopa::gfx::core::Device*      device    = nullptr;
    coopa::gfx::memory::Allocator* allocator = nullptr;
    ChunkMeshData          mesh; /**< The CPU geometry; valid once the job's handle reports complete. */
    /**
     * @brief The chunk mesh's LOD table ([0] = the full chunk), built by run() from
     *        TerrainParams::chunk_lods; empty when the terrain has no levels configured.
     *
     * The levels' indices live in `mesh.indices` behind LOD 0's, so this is a few ranges, not
     * geometry. The renderer picks one per frame from the chunk's size on screen, and the
     * shadow views follow that choice (toy::render::select_lod()).
     */
    std::vector<coopa::gfx::engine::data::MeshLod> lods;
    /** @brief The chunk's GPU mesh, built by run(); null for an empty chunk (or no `device`). */
    std::shared_ptr<coopa::gfx::engine::data::Mesh> gpu_mesh;
    /**
     * @brief chunk_water_hash() of the two surfaces below, taken by run().
     *
     * Here rather than at the publish, because it walks every water vertex and the frame a
     * chunk lands in is reserved for the scene touches alone (see terrain_system.h). What
     * reads it is TerrainChunk::water_hash.
     */
    std::uint64_t water_hash = 0;
    /** @brief The chunk's collider surface, when `collision`; null for an empty chunk. */
    std::shared_ptr<const coopa::physx::geometry::TriangleMesh> collision_mesh;
    ChunkWaterData         water_still;   /**< Output: the sea and lakes over this chunk. */
    ChunkWaterData         water_flowing; /**< Output: the rivers over this chunk. */
    /**
     * @brief Output: the still surface of a column-recorded divergent fluid over this chunk.
     *
     * Its own surface rather than more quads in `water_still`, because a `WaterBody` is one
     * sheet of one fluid: merged, one divergent column repainted the chunk's every basin, and
     * the boundary between the two fluids landed on the chunk's edge instead of the flooded
     * tiles' own outline. Empty on every chunk whose columns all carry the world's own fluid.
     */
    ChunkWaterData         water_still_lava;
    /**
     * @brief Output: the water standing in the deepest flooded band under this chunk's roofs.
     *
     * A sump, in a cave. Its own surfaces rather than more quads in the two above, because a
     * `WaterBody` is one sheet at one level with one set of settings, and a sump's level has
     * nothing to do with the sea's. Empty on every world with no roof in it.
     */
    ChunkWaterData         cave_water_still;
    ChunkWaterData         cave_water_flowing; /**< Output: flowing water under a roof. */
    /** @brief Output: the divergent-fluid surface under a roof, split as `water_still_lava` is. */
    ChunkWaterData         cave_water_still_lava;

    /** @brief The job body: mesh, water, collider, GPU buffers. Touches nothing but this
     *         object, the borrowed const library and (through VMA) the device. */
    void run();

    /**
     * @brief Drops every output but keeps the buffers' CAPACITY, so a pooled job's next build
     *        re-uses the allocation instead of malloc'ing a couple of megabytes again.
     *
     * Only the owner thread, and only once the job has really finished (see
     * TerrainComponent::recycle_build_job()).
     */
    void reset_outputs();
};

/**
 * @brief A chunk's SceneObject position: its minimum corner on a flat world.
 *
 * @param shaper The world's shape, which decides what a chunk's geometry is measured from;
 *        null is the flat world, where it is the chunk's own corner on the grid.
 */
glm::vec3 chunk_origin(const TerrainParams& params, const ChunkCoord& coord,
                       const ChunkShaper* shaper = nullptr);

} // namespace world
} // namespace toy

#endif // TOYENGINE_WORLD_TERRAIN_CHUNK_H
