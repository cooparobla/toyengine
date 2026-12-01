/**
 * @file road_field.h
 * @brief Whether a point of a generated map is on a road, and which class of one.
 *
 * The fourth of the per-point queries, beside `WaterField`, `BiomeField` and `CaveField`, and it
 * exists for the same reason they do. `MapEdge::road` is one flag per Delaunay edge -- the right
 * grain for the town pass, which reasons about cells -- but a consumer meshing the ground samples
 * far finer than a cell, and a road is 3 to 10 metres wide where a cell is sixty. Asked per edge,
 * a road is either a whole cell wide or absent; asked per point, it is a carriageway of its own
 * real width running where `MapRoad::points` actually goes.
 *
 * ### Why the width cannot come from the height mesh
 *
 * `pass_valleys.h` says it plainly of rivers: the narrowest feature the Voronoi control mesh can
 * express is about a cell across. A river therefore gets a `channel_cut()` applied to the
 * *sampled* surface rather than an edit to cell heights, and a road -- two orders of magnitude
 * narrower than a cell -- has to work the same way. This query is the road's counterpart of that
 * cut: it answers per sample, over the smoothed centreline the road layer strokes, so the roadway
 * in the ground and the ribbon drawn over it register instead of drifting apart at every bend.
 *
 * ### Topology
 *
 * Both branches are here, chosen by `MapGraph::is_sphere()`, exactly as `WaterField::at()`
 * chooses: `distance_to_segment()`'s 3D overload measures a chord on a globe, and at the scale of
 * a carriageway the chord and the arc differ by far less than a tile. Nothing else differs --
 * `PassRoads` already pushes every smoothed point back onto the shell, so a run's polyline is on
 * the surface whichever topology produced it.
 *
 * ### Thread safety
 *
 * Built once on the owner thread; afterwards every member is read-only and `at()` is `const`, so
 * any number of bake jobs may sample concurrently. Neither copyable nor movable, because the
 * index borrows from the graph -- the same reasoning as the other three fields.
 */

#ifndef COOPA_MAPS_ROAD_FIELD_H
#define COOPA_MAPS_ROAD_FIELD_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <coopa/maps/map_config.h>
#include <coopa/maps/map_data.h>

namespace coopa {
namespace maps {

/**
 * @struct RoadSample
 * @brief What the road network is doing at one point of the map.
 */
struct RoadSample {
    /** @brief The class of the nearest run, or `None` when no road is in reach at all. */
    RoadClass road_class = RoadClass::None;
    /** @brief Distance to that run's centreline, in grid units. */
    double distance = 0.0;
    /** @brief Half the carriageway's width there, in grid units -- the class's own width. */
    double half_width = 0.0;
    /**
     * @brief The point is under the deck of a water crossing.
     *
     * A road follows a Delaunay edge and a river the dual Voronoi edge, so the two cross by
     * construction and the road pass can say where a run bridges without any geometry. This is
     * that crossing's deck and not the whole run: it is set within half the channel plus the
     * carriageway of where the road meets the river, and clear on the rest of the same run. A
     * consumer that bakes a roadway into the ground needs it to leave the crossing alone -- the
     * deck is above the water, and grading there would fill the channel -- while still paving
     * the carriageway either side.
     *
     * A road running INTO a water cell does not set this. That is per point, from the water under
     * the point, which is the consumer's own decision and finer than a run can express.
     */
    bool bridge = false;

    /** @brief Whether the point is on the carriageway itself. */
    bool on_road() const { return road_class != RoadClass::None && distance <= half_width; }
};

/**
 * @class RoadField
 * @brief The per-point road query; see the file doc for the rule it applies.
 */
class RoadField {
public:
    /**
     * @param graph  The generated map. Must outlive the field.
     * @param config The config it was generated with.
     */
    RoadField(const MapGraph& graph, const MapConfig& config) : graph_(graph) {
        build_(graph, config);
    }

    RoadField(const RoadField&) = delete;
    RoadField& operator=(const RoadField&) = delete;

    /** @brief Whether the map has any roads at all; `at()` always answers `None` when it has not. */
    bool empty() const { return segments_.empty(); }

    /**
     * @brief The road at a point.
     *
     * @param center The cell containing `p` -- the caller already had to find it, and it is what
     *               keeps this cheap: only the segments filed under that cell are scanned.
     * @param p      The point, in the graph's own frame.
     * @param min_half_width Least half-width any carriageway is answered at, in grid units. A
     *               consumer sampling the ground coarser than a road is wide passes its own
     *               resolution here, exactly as it does to `WaterField::at()` for a channel: a
     *               trail narrower than the sample spacing otherwise lands on a tile centre only
     *               here and there, which is a dotted line of road rather than a road. The index
     *               needs nothing for this -- a segment is already filed under every cell within
     *               its length plus the cell's full reach, which is a far larger margin than any
     *               sampling floor.
     * @return The nearest run's class, distance and width, or a `None` sample.
     */
    RoadSample at(const MapCenter& center, const MapPoint& p,
                  double min_half_width = 0.0) const {
        RoadSample out;
        const std::size_t index = static_cast<std::size_t>(center.index);
        if (segments_.empty() || index >= cells_.size()) return out;

        const Bucket& bucket = cells_[index];
        double best = 0.0;
        const Segment* winner = nullptr;
        for (std::uint32_t i = 0; i < bucket.count; ++i) {
            const Segment& s = segments_[refs_[bucket.first + i]];
            const double d = graph_.is_sphere() ? distance_to_segment(p, s.a, s.b)
                                                : distance_to_segment(p.x, p.y, s.a, s.b);
            // Nearest by how far INTO the carriageway the point is, not by raw distance: a trail
            // whose centreline is closer must not win over a highway the point is actually
            // standing on, or a crossroads reads as the narrower of the two roads meeting there.
            //
            // The sampling floor is deliberately NOT applied here. It raises every candidate to
            // the same width, which compresses exactly the differences this comparison turns on
            // and hands a crossroads to whichever centreline is nearer -- the outcome the rule
            // above exists to prevent. The floor widens what the winner ANSWERS with; it does not
            // choose the winner.
            const double reach = d - s.half_width;
            if (winner == nullptr || reach < best) {
                best = reach;
                winner = &s;
                out.distance = d;
            }
        }
        if (winner == nullptr) return out;
        out.road_class = winner->road_class;
        out.half_width = std::max(winner->half_width, min_half_width);
        out.bridge = winner->bridge;
        return out;
    }

private:
    /** @brief One straight piece of a run's centreline, with the width it carries. */
    struct Segment {
        MapPoint a;
        MapPoint b;
        double half_width = 0.0;
        RoadClass road_class = RoadClass::Trail;
        bool bridge = false;
    };

    /** @brief A cell's slice of `refs_`, as `WaterField`'s pool index is laid out. */
    struct Bucket {
        std::uint32_t first = 0;
        std::uint32_t count = 0;
    };

    /** @brief One water crossing of a run: where its deck is, and how far the deck reaches. */
    struct Crossing {
        MapPoint at;
        double radius = 0.0;
    };

    /**
     * @brief Files every segment under every cell whose polygon it could reach into.
     *
     * Two passes, count then fill, so the whole index is two flat vectors rather than a vector of
     * vectors -- `at()` runs once per baked tile and a map has millions of those.
     *
     * A segment is filed under a cell when the cell's site is within the segment's own length
     * plus the cell's reach plus the carriageway's half-width. That is deliberately generous: a
     * point near a cell's rim must still find a road running just outside it, or a carriageway
     * would be clipped at every Voronoi boundary it crosses.
     */
    void build_(const MapGraph& graph, const MapConfig& config) {

        // A settlement's own lanes, not just the network between settlements. `MapTown::streets`
        // is the fan the town pass fronts its buildings onto -- the thing that makes a cluster
        // of plots read as a town rather than as a camp -- and a consumer baking roadway wants
        // them in the ground for exactly the same reason it wants the highways.
        //
        // Narrower than any road class, by `street_width_m`: a lane inside a town is a smaller
        // thing than the trail that reaches it, and the two should not read alike.
        const double street_half = meters_to_grid(config, config.towns.street_width_m) * 0.5;
        if (config.enable_towns && street_half > 0.0) {
            for (const MapTown& town : graph.towns) {
                for (const MapStreet& street : town.streets) {
                    // Classed as a trail because that is what a lane IS to anything reading the
                    // class -- the narrowest, least trafficked thing the roadway vocabulary has.
                    segments_.push_back(
                        Segment{street.from, street.to, street_half, RoadClass::Trail, false});
                }
            }
        }

        std::vector<Crossing> crossings;
        for (const MapRoad& run : graph.roads) {
            if (!config.enable_roads || run.points.size() < 2) continue;
            const double half = road_width_for(config, run.road_class) * 0.5;

            // Where this run's decks are. A road follows the Delaunay edge `d0`-`d1` and a river
            // the dual Voronoi edge, so the crossing is the midpoint between the two sites -- and
            // the corner-cutting the run was smoothed with leaves that midpoint ON the
            // centreline, because the limit curve of Chaikin's scheme is a quadratic B-spline and
            // one passes through the midpoint of every leg of its control polygon. Only the sites
            // themselves move. The deck reaches half the channel either side of that point plus
            // the carriageway's own half-width; a segment within that reach is on the deck, and
            // every other segment of the run is ordinary carriageway.
            //
            // A road ENTERING a water cell is deliberately not a crossing here. A consumer baking
            // a roadway decides that per point, from the water under the point -- which is both
            // finer than a per-run flag can be and the reason a causeway's dry approach should be
            // paved right up to the waterline.
            crossings.clear();
            for (const EdgeId id : run.edges) {
                const std::size_t e = static_cast<std::size_t>(id);
                if (e >= graph.edges.size()) continue;
                const MapEdge& edge = graph.edges[e];
                if (edge.river <= 0) continue;
                if (edge.d0 == k_invalid_id || edge.d1 == k_invalid_id) continue;
                const MapPoint& d0 = graph.centers[static_cast<std::size_t>(edge.d0)].point;
                const MapPoint& d1 = graph.centers[static_cast<std::size_t>(edge.d1)].point;
                // Projected back onto the shell: the chord's midpoint sits inside a globe by the
                // sagitta, which at a half-cell is the same order as a trail's half-width.
                crossings.push_back(Crossing{
                    graph.on_surface(MapPoint{(d0.x + d1.x) * 0.5, (d0.y + d1.y) * 0.5,
                                              (d0.z + d1.z) * 0.5}),
                    river_width(config, edge.river) * 0.5 + half});
            }

            for (std::size_t i = 1; i < run.points.size(); ++i) {
                const MapPoint& a = run.points[i - 1];
                const MapPoint& b = run.points[i];
                bool bridged = false;
                for (const Crossing& crossing : crossings) {
                    const double d = graph.is_sphere()
                                       ? distance_to_segment(crossing.at, a, b)
                                       : distance_to_segment(crossing.at.x, crossing.at.y, a, b);
                    if (d <= crossing.radius) {
                        bridged = true;
                        break;
                    }
                }
                segments_.push_back(Segment{a, b, half, run.road_class, bridged});
            }
        }
        if (segments_.empty()) return;

        cells_.assign(graph.centers.size(), Bucket{});
        for (std::size_t pass = 0; pass < 2; ++pass) {
            if (pass == 1) {
                std::uint32_t total = 0;
                for (Bucket& bucket : cells_) {
                    bucket.first = total;
                    total += bucket.count;
                    bucket.count = 0;
                }
                refs_.resize(total);
            }
            for (std::size_t ci = 0; ci < graph.centers.size(); ++ci) {
                const MapCenter& cell = graph.centers[ci];
                double reach = 0.0;
                for (const CornerId corner : cell.corners) {
                    if (corner == k_invalid_id) continue;
                    reach = std::max(reach,
                                     cell.point.distance_to(
                                         graph.corners[static_cast<std::size_t>(corner)].point));
                }
                for (std::size_t si = 0; si < segments_.size(); ++si) {
                    const Segment& s = segments_[si];
                    const double mid_x = (s.a.x + s.b.x) * 0.5;
                    const double mid_y = (s.a.y + s.b.y) * 0.5;
                    const double mid_z = (s.a.z + s.b.z) * 0.5;
                    const double half_len = s.a.distance_to(s.b) * 0.5;
                    if (cell.point.distance_to(MapPoint{mid_x, mid_y, mid_z}) >
                        half_len + reach + s.half_width) {
                        continue;
                    }
                    if (pass == 0) {
                        ++cells_[ci].count;
                    } else {
                        refs_[cells_[ci].first + cells_[ci].count++] =
                            static_cast<std::uint32_t>(si);
                    }
                }
            }
        }
    }

    const MapGraph& graph_;
    std::vector<Segment> segments_;
    std::vector<Bucket> cells_;
    std::vector<std::uint32_t> refs_;
};

} // namespace maps
} // namespace coopa

#endif // COOPA_MAPS_ROAD_FIELD_H
