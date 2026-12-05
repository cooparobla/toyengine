/**
 * @file volcano_surface_field.h
 * @brief Whether a point of a generated map lies on a lava flow, and whether it is molten.
 *
 * The fifth of the per-point queries, beside `WaterField`, `BiomeField`, `CaveField` and
 * `RoadField`, and it exists for the same reason they do: a flow tongue is a few tiles wide
 * where a Voronoi cell is sixty, so asked per cell it is either a whole cell of lava or absent.
 * Asked per point it is the ribbon the vent field actually raised -- the query reads the SAME
 * lattice and hashes as `MapGraph::volcano_field_()`, so the surfaced flow and the ridge under
 * it register exactly.
 *
 * ### Thread safety
 *
 * Built once on the owner thread; afterwards every member is read-only and `at()` is `const`,
 * so any number of bake jobs may sample concurrently. Neither copyable nor movable, because it
 * borrows the graph -- the same reasoning as the other four fields.
 */

#ifndef COOPA_MAPS_VOLCANO_SURFACE_FIELD_H
#define COOPA_MAPS_VOLCANO_SURFACE_FIELD_H

#include <cstdint>
#include <vector>

#include <coopa/maps/map_config.h>
#include <coopa/maps/map_data.h>

namespace coopa {
namespace maps {

/**
 * @class VolcanoSurfaceField
 * @brief Per-point lava-flow query over a generated map's vent lattice.
 */
class VolcanoSurfaceField {
public:
    /**
     * @brief Builds the query for one generated map.
     *
     * The water rings are left empty exactly as `PassVolcanoes` leaves them: they gate the
     * land shaping, which the vent lattice does not read.
     *
     * @param graph The generated map; borrowed, and must outlive this field.
     * @param config The configuration it was generated from.
     */
    VolcanoSurfaceField(const MapGraph& graph, const MapConfig& config)
        : graph_(graph), natural_(config, std::vector<std::uint8_t>{}) {}

    VolcanoSurfaceField(const VolcanoSurfaceField&) = delete;
    VolcanoSurfaceField& operator=(const VolcanoSurfaceField&) = delete;

    /** @brief True when no vent could shed a flow at all. */
    bool empty() const { return natural_.config.volcanoes <= 0.0; }

    /**
     * @brief The flow surface at a point.
     * @param p The point, in grid units (on the globe for a sphere map).
     * @return The strongest covering tongue, or a zero-coverage sample.
     */
    MapGraph::VolcanoSurface at(const MapPoint& p) const {
        return graph_.volcano_surface_(p, natural_);
    }

private:
    const MapGraph& graph_;
    NaturalTerrain natural_;
};

} // namespace maps
} // namespace coopa

#endif // COOPA_MAPS_VOLCANO_SURFACE_FIELD_H
