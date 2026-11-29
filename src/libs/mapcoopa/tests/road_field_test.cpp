/**
 * @file road_field_test.cpp
 * @brief `RoadField`: the per-point road query, on a flat map and on a globe.
 *
 * What a consumer baking a roadway into the ground depends on, and therefore what this pins: that
 * a point ON a run's centreline reads as that run's class, that one a carriageway's width away
 * does not, that the width is the class's own, and that a crossroads answers with the road the
 * point is actually standing on rather than whichever centreline happens to be nearer.
 */

#include <coopa/testing/test.h>

#include <cmath>
#include <cstdlib>
#include <vector>

#include <coopa/maps/map_presets.h>
#include <coopa/maps/road_field.h>

#include "support/map_fixtures.h"

using namespace mapcoopa_test;

COOPA_TEST_SUITE("road_field");

namespace {

/** @brief The cell containing a point, by brute force -- a test may be slow, a bake may not. */
const MapCenter& nearest_cell(const MapGraph& graph, const MapPoint& p) {
    std::size_t best = 0;
    double d = 1e30;
    for (std::size_t i = 0; i < graph.centers.size(); ++i) {
        const double e = graph.centers[i].point.distance_to(p);
        if (e < d) { d = e; best = i; }
    }
    return graph.centers[best];
}

/** @brief A globe at `planet_demo`'s scale, settled enough to have a network. */
MapConfig settled_globe() {
    MapConfig c = world_config(315546511);
    c.topology = MapTopology::Sphere;
    c.grid_size = 40;
    c.shape.shape = MapShape::Archipelago;
    c.sea_level = 0.45;
    c.towns.town_count = 15;
    c.towns.min_spacing_m = 333.0;
    c.roads.hub_count = 36;
    c.roads.hub_min_spacing_m = 333.0;
    return derived_config(c);
}

} // namespace

COOPA_TEST(a_map_with_nobody_on_it_has_an_empty_field) {
    MapConfig config = road_config();
    config.enable_roads = false;
    // Towns too: a settlement's own streets are roadway as far as this field is concerned, so
    // a world with towns and no road network still has lanes in it.
    config.enable_towns = false;
    MapGenerator generator(config, maps_logger());
    generator.generate();
    const RoadField field(generator.graph(), config);
    ASSERT_TRUE(field.empty());
    // And answers rather than crashing, which is what lets a consumer hold one unconditionally.
    const MapPoint p = generator.graph().centers.front().point;
    const RoadSample s = field.at(generator.graph().centers.front(), p);
    ASSERT_TRUE(s.road_class == RoadClass::None);
    ASSERT_TRUE(!s.on_road());
}

COOPA_TEST(a_point_on_a_centreline_is_on_that_road) {
    const MapConfig config = road_config();
    MapGenerator generator(config, maps_logger());
    generator.generate();
    const MapGraph& graph = generator.graph();
    const RoadField field(graph, config);
    ASSERT_TRUE(!field.empty());

    std::size_t checked = 0;
    for (const MapRoad& run : graph.roads) {
        const double half = road_width_for(config, run.road_class) * 0.5;
        ASSERT_TRUE(half > 0.0);
        for (std::size_t i = 1; i < run.points.size(); ++i) {
            // The midpoint of a segment, which is the one place on it that cannot be shared with
            // the next run along: an endpoint is a junction, and a junction legitimately belongs
            // to whichever road is widest there.
            const MapPoint mid{(run.points[i - 1].x + run.points[i].x) * 0.5,
                               (run.points[i - 1].y + run.points[i].y) * 0.5,
                               (run.points[i - 1].z + run.points[i].z) * 0.5};
            const RoadSample s = field.at(nearest_cell(graph, mid), mid);
            ASSERT_TRUE(s.on_road());
            // At a crossroads a wider road wins, so the class here is at least this run's.
            ASSERT_TRUE(s.half_width >= half - 1.0e-12);
            ASSERT_TRUE(s.distance <= s.half_width);
            ++checked;
        }
    }
    ASSERT_TRUE(checked > 50);
}

COOPA_TEST(the_carriageway_ends_where_the_width_says) {
    const MapConfig config = road_config();
    MapGenerator generator(config, maps_logger());
    generator.generate();
    const MapGraph& graph = generator.graph();
    const RoadField field(graph, config);

    // Step away from a centreline, perpendicular to it, and the sample must leave the roadway at
    // its own stated half-width and not before. This is the property a bake needs: a road comes
    // out the number of tiles its class is wide, so a trail and a highway read differently.
    std::size_t tested = 0, left = 0;
    for (const MapRoad& run : graph.roads) {
        for (std::size_t i = 1; i < run.points.size() && tested < 40; ++i) {
            const MapPoint& a = run.points[i - 1];
            const MapPoint& b = run.points[i];
            const double dx = b.x - a.x, dy = b.y - a.y;
            const double len = std::sqrt(dx * dx + dy * dy);
            if (len < 1.0e-6) continue;
            const double nx = -dy / len, ny = dx / len;
            const MapPoint mid{(a.x + b.x) * 0.5, (a.y + b.y) * 0.5, 0.0};
            const RoadSample on = field.at(nearest_cell(graph, mid), mid);
            if (!on.on_road()) continue;

            // Just inside, and comfortably outside.
            const MapPoint inside{mid.x + nx * on.half_width * 0.5,
                                  mid.y + ny * on.half_width * 0.5, 0.0};
            const MapPoint outside{mid.x + nx * on.half_width * 4.0,
                                   mid.y + ny * on.half_width * 4.0, 0.0};
            ASSERT_TRUE(field.at(nearest_cell(graph, inside), inside).on_road());
            const RoadSample off = field.at(nearest_cell(graph, outside), outside);
            ++tested;
            // A carriageway is narrow -- a 10 m highway is 0.17 grid units, so four half-widths
            // is a third of a cell -- and a third of a cell away can genuinely still be roadway:
            // the next bend of the same run, or a road crossing at a junction. So this is a
            // majority property, not a guarantee, and the sample is still required to NAME a
            // road either way, which is what a verge grade reads.
            ASSERT_TRUE(off.road_class != RoadClass::None);
            if (!off.on_road()) ++left;
        }
    }
    ASSERT_TRUE(tested > 10);
    // The overwhelming majority: if the width were being ignored entirely, none would leave.
    ASSERT_TRUE(left * 4 >= tested * 3);
    maps_logger().info("carriageway edge: " + std::to_string(left) + " of " +
                       std::to_string(tested) +
                       " perpendicular steps of four half-widths leave the roadway");
}

COOPA_TEST(a_globes_roads_are_found_on_its_shell) {
    const MapConfig config = settled_globe();
    MapGenerator generator(config, maps_logger());
    generator.generate();
    const MapGraph& graph = generator.graph();
    ASSERT_TRUE(graph.is_sphere());
    const RoadField field(graph, config);
    ASSERT_TRUE(!field.empty());

    // The same check as the flat case, through the 3D distance branch. A field that silently fell
    // back to the 2D overload would measure a chord's projection and lose every road running
    // near a pole, where x and y barely change along it.
    std::size_t on = 0, total = 0;
    for (const MapRoad& run : graph.roads) {
        for (std::size_t i = 1; i < run.points.size(); ++i) {
            const MapPoint mid{(run.points[i - 1].x + run.points[i].x) * 0.5,
                               (run.points[i - 1].y + run.points[i].y) * 0.5,
                               (run.points[i - 1].z + run.points[i].z) * 0.5};
            // The midpoint of a chord sits just inside the shell; a bake samples ON it, so push
            // it back out the way `PassRoads` pushes its own smoothed points.
            const MapPoint p = graph.on_surface(mid);
            ++total;
            if (field.at(nearest_cell(graph, p), p).on_road()) ++on;
        }
    }
    ASSERT_TRUE(total > 100);
    // Not every midpoint: a run's own corner-cutting can leave a segment midpoint a touch wide
    // of the carriageway on a tight bend. The overwhelming majority is the property.
    ASSERT_TRUE(on * 10 >= total * 9);
    maps_logger().info("globe road field: " + std::to_string(on) + " of " +
                       std::to_string(total) + " segment midpoints on a carriageway");
}

COOPA_TEST(a_bridged_run_is_reported_as_bridged) {
    const MapConfig config = road_config();
    MapGenerator generator(config, maps_logger());
    generator.generate();
    const MapGraph& graph = generator.graph();
    const RoadField field(graph, config);

    // A consumer baking a roadway must leave a crossing alone, so it has to be able to see one.
    std::size_t bridged_runs = 0, reported = 0;
    for (const MapRoad& run : graph.roads) {
        bool bridged = false;
        for (const EdgeId id : run.edges) {
            if (graph.edges[static_cast<std::size_t>(id)].bridge) { bridged = true; break; }
        }
        if (!bridged) continue;
        ++bridged_runs;
        const MapPoint& a = run.points[run.points.size() / 2 - 1];
        const MapPoint& b = run.points[run.points.size() / 2];
        const MapPoint mid{(a.x + b.x) * 0.5, (a.y + b.y) * 0.5, (a.z + b.z) * 0.5};
        if (field.at(nearest_cell(graph, mid), mid).bridge) ++reported;
    }
    ASSERT_TRUE(bridged_runs > 0);
    ASSERT_TRUE(reported == bridged_runs);
}

COOPA_TEST(a_settlements_own_streets_are_roadway_too) {
    // The lanes a town's buildings front onto are what make a cluster of plots read as a town,
    // and a consumer baking roadway into the ground wants them for the same reason it wants the
    // highways. They are narrower than any road class, which is what keeps the two distinct.
    MapConfig config = road_config();
    config.enable_roads = false;   // leave ONLY the streets, so this cannot pass on a highway
    MapGenerator generator(config, maps_logger());
    generator.generate();
    const MapGraph& graph = generator.graph();
    const RoadField field(graph, config);

    std::size_t streets = 0;
    for (const MapTown& town : graph.towns) streets += town.streets.size();
    ASSERT_TRUE(streets > 0);
    ASSERT_TRUE(!field.empty());

    const double half = meters_to_grid(config, config.towns.street_width_m) * 0.5;
    std::size_t on = 0, total = 0;
    for (const MapTown& town : graph.towns) {
        for (const MapStreet& street : town.streets) {
            const MapPoint mid{(street.from.x + street.to.x) * 0.5,
                               (street.from.y + street.to.y) * 0.5,
                               (street.from.z + street.to.z) * 0.5};
            ++total;
            const RoadSample s = field.at(nearest_cell(graph, mid), mid);
            if (!s.on_road()) continue;
            ++on;
            // A lane is exactly `street_width_m` across, whatever the road classes are.
            //
            // NOT narrower than a trail, despite what `street_width_m`'s own doc says: the
            // shipped defaults are a 4 m street against a 3 m trail, so the comment and the
            // numbers disagree. Pinned to the key rather than to the claim, so this test keeps
            // meaning the same thing whichever of the two is eventually corrected.
            ASSERT_TRUE(std::abs(s.half_width - half) < 1.0e-12);
        }
    }
    ASSERT_TRUE(total > 0);
    ASSERT_TRUE(on * 10 >= total * 9);
    maps_logger().info("streets as roadway: " + std::to_string(on) + " of " +
                       std::to_string(total) + " street midpoints on a lane");
}
