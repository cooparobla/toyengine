/**
 * @file terrain_water_mesh.h
 * @brief The water surface over a chunk of a SMOOTH terrain.
 *
 * The tile path has its own builder (`build_chunk_water()` in terrain_chunk.h): one quad per
 * flooded tile, inset under the terrace it fills, with a skirt tucked under the banks. A smooth
 * terrain needs the same *result* -- still and flowing meshes a WaterBody can take -- from
 * different ground, because it has no terraces and no walls for a shoreline to meet.
 *
 * ### Where the shoreline comes from
 *
 * Nowhere in particular: the surface is emitted flat at the water's level across every wet tile
 * **and `skirt_tiles` further**, and the terrain itself hides whatever lies under it. So the
 * visible waterline is exactly where the ground crosses the level -- the terrain's own slope is
 * the beach, and a gentle shore gives a wide one for free. That is the whole reason this is a
 * different builder rather than a parameter on the other: the tile path has to *choose* which
 * way a fractional shoreline rounds, and this one never faces the question.
 *
 * The skirt's own outer corners stay flat at the water's level everywhere their own ground is
 * still underwater -- the terrain already draws over them there -- and are tucked a few
 * centimetres under that ground only once it has risen to meet the surface
 * (`k_smooth_skirt_clearance` / `k_smooth_skirt_max_drop` in the .cpp, the same shape as
 * `build_chunk_water()`'s lip), so the polygon edge itself is always buried right at the point it
 * meets the bank, not ramped down to it. `TerrainParams::water_skirt_tiles` is how far it has to
 * reach to stay that way on a gentle beach. `grade_water_shore()`
 * (terrain_water.h) is the bed's side of the same job: together they are what keeps the water's
 * own `edge_fade_depth` / `shore_foam_depth` fed a real gradient instead of a cliff.
 *
 * ### Why two chunks agree on their shared edge
 *
 * Every corner's height and depth is the mean over the wet tiles that TOUCH that corner, read
 * from the field by global tile coordinate -- widening the search exactly `skirt_tiles` past the
 * nearest wet tile, never by which chunk is asking. Two chunks meeting at an edge therefore
 * average the same tiles and write the same value, so their meshes meet exactly and no seam
 * opens -- the same guarantee the tile path gets from its one-tile pad.
 */

#ifndef TOYENGINE_WORLD_TERRAIN_WATER_MESH_H
#define TOYENGINE_WORLD_TERRAIN_WATER_MESH_H

#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>

#include <toyengine/world/terrain_chunk.h>
#include <toyengine/world/terrain_field.h>

namespace toy {
namespace world {

/**
 * @brief Converts `TerrainParams::water_skirt_tiles` (metres) to the tile-count radius
 *        `build_smooth_chunk_water()` actually widens by, at `tile_size` metres per tile.
 *
 * A bare tile count would double the apron's real-world reach wherever `tile_size` doubles --
 * `height_sub 2` on a 1 m source grid gives 2 m tiles, which is what grew
 * `unified_terrain_demo`'s heightmap apron into a visible overlap past the real shoreline. At
 * least 1, so a skirt is never asked to widen by nothing.
 */
inline int skirt_tiles_from_metres(float metres, float tile_size) {
    const float safe_tile_size = tile_size > 0.0001f ? tile_size : 0.0001f;
    return std::max(1, static_cast<int>(std::lround(metres / safe_tile_size)));
}

/**
 * @brief Builds a smooth terrain chunk's water surfaces, chunk-local, ready for
 *        toy::water::WaterBody::set_geometry().
 *
 * @param field        The terrain, in `TerrainMode::Heightmap`. A Tiles field builds nothing
 *                     here -- `build_chunk_water()` is its path.
 * @param chunk        Which chunk, in chunk coordinates.
 * @param chunk_tiles  Tiles per chunk edge.
 * @param wave_scale_river Wave height multiplier over a river (TerrainParams::river_wave_scale);
 *                     still water is always 1.
 * @param skirt_tiles  How far past the wet tiles the surface runs, in TILES (at least 1) -- the
 *                     caller converts TerrainParams::water_skirt_tiles, which is metres, at this
 *                     field's own tile_size so the apron's physical reach does not change with it.
 * @param still        Receives the sea and lakes.
 * @param flowing      Receives the rivers.
 * @param still_lava   Receives the standing bodies a column marks as lava, kept apart from
 *                     `still` so they can be given their own material. Null discards them.
 */
void build_smooth_chunk_water(const TerrainField& field, glm::ivec2 chunk, int chunk_tiles,
                              float wave_scale_river, int skirt_tiles, ChunkWaterData& still,
                              ChunkWaterData& flowing, ChunkWaterData* still_lava = nullptr);

} // namespace world
} // namespace toy

#endif // TOYENGINE_WORLD_TERRAIN_WATER_MESH_H
