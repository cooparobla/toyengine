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

COOPA_TEST(only_the_deck_of_a_crossing_is_reported_as_bridged) {
    const MapConfig config = road_config();
    MapGenerator generator(config, maps_logger());
    generator.generate();
    const MapGraph& graph = generator.graph();
    const RoadField field(graph, config);

    // Two sides of one property, and the second is the load-bearing one. A consumer baking a
    // roadway must leave a crossing's deck alone, so it has to see the deck -- but a run is a
    // maximal same-class chain between two junctions, which on a large map is a trunk many cells
    // long. Reported for the whole run, one forded stream would cost that trunk its entire
    // carriageway, which is a network of fragments rather than a network.
    //
    // The deck set is global, not per run. `at()` answers with the nearest carriageway from every
    // run filed under the cell, so where two runs meet a point can stand on one run and under
    // another's deck -- and "under a deck" is the honest answer there.
    std::vector<MapPoint> at;
    std::vector<double> radius;
    for (const MapRoad& run : graph.roads) {
        if (run.points.size() < 2) continue;
        const double half = road_width_for(config, run.road_class) * 0.5;
        for (const EdgeId id : run.edges) {
            const MapEdge& edge = graph.edges[static_cast<std::size_t>(id)];
            if (edge.river <= 0) continue;
            if (edge.d0 == k_invalid_id || edge.d1 == k_invalid_id) continue;
            const MapPoint& d0 = graph.centers[static_cast<std::size_t>(edge.d0)].point;
            const MapPoint& d1 = graph.centers[static_cast<std::size_t>(edge.d1)].point;
            at.push_back(graph.on_surface(MapPoint{(d0.x + d1.x) * 0.5, (d0.y + d1.y) * 0.5,
                                                   (d0.z + d1.z) * 0.5}));
            radius.push_back(river_width(config, edge.river) * 0.5 + half);
        }
    }

    // Every deck reads as bridged.
    std::size_t decks = 0, decks_reported = 0;
    for (std::size_t k = 0; k < at.size(); ++k) {
        ++decks;
        if (field.at(nearest_cell(graph, at[k]), at[k]).bridge) ++decks_reported;
    }

    // And a run that carries a deck keeps the rest of its carriageway. This is the inverse of
    // the defect: the gap's granularity is a SEGMENT, since a segment is on the deck when any
    // part of it reaches one, so the property worth pinning is a share rather than a margin --
    // every bridging run still has clear carriageway, and across all of them the decks are a
    // small minority of the length.
    std::size_t bridging_runs = 0, runs_wholly_bridged = 0;
    std::size_t points_on_bridging_runs = 0, clear_on_bridging_runs = 0;
    for (const MapRoad& run : graph.roads) {
        if (run.points.size() < 2) continue;
        bool carries_deck = false;
        for (const EdgeId id : run.edges) {
            const MapEdge& edge = graph.edges[static_cast<std::size_t>(id)];
            if (edge.river > 0 && edge.d0 != k_invalid_id && edge.d1 != k_invalid_id) {
                carries_deck = true;
                break;
            }
        }
        if (!carries_deck) continue;
        ++bridging_runs;
        std::size_t clear = 0;
        for (const MapPoint& p : run.points) {
            ++points_on_bridging_runs;
            if (!field.at(nearest_cell(graph, p), p).bridge) { ++clear; ++clear_on_bridging_runs; }
        }
        if (clear == 0) ++runs_wholly_bridged;
    }

    maps_logger().info(
        "road decks: " + std::to_string(decks_reported) + " of " + std::to_string(decks) +
        " reported bridged; " + std::to_string(bridging_runs) + " runs bridge something, " +
        std::to_string(clear_on_bridging_runs) + " of " +
        std::to_string(points_on_bridging_runs) + " of their points are clear carriageway, " +
        std::to_string(runs_wholly_bridged) + " runs wholly bridged");

    // Neither half may pass vacuously.
    ASSERT_TRUE(decks > 0);
    ASSERT_TRUE(bridging_runs > 0);
    ASSERT_TRUE(decks_reported == decks);
    // The defect, stated so it cannot come back: not one run loses its whole carriageway to a
    // crossing somewhere along it.
    ASSERT_TRUE(runs_wholly_bridged == 0);
    // And a deck is a gap in a road, not most of one. Measured at 95% clear (372 of 392 points).
    ASSERT_TRUE(clear_on_bridging_runs * 10 >= points_on_bridging_runs * 8);
}

COOPA_TEST(a_road_entering_water_is_not_a_crossing) {
    // A causeway is not a channel. `MapEdge::bridge` covers both -- a river edge and an edge with
    // a water cell at either end -- but only the river is a deck with dry carriageway either side
    // of it. The water itself is refused by a consumer per column, from the water under the
    // column, which is both finer than this field and what paves the approach to the waterline.
    const MapConfig config = road_config();
    MapGenerator generator(config, maps_logger());
    generator.generate();
    const MapGraph& graph = generator.graph();
    const RoadField field(graph, config);

    std::size_t causeway_edges = 0, clear = 0;
    for (const MapEdge& edge : graph.edges) {
        if (!edge.bridge || edge.river > 0) continue;
        if (edge.d0 == k_invalid_id || edge.d1 == k_invalid_id) continue;
        const MapPoint& d0 = graph.centers[static_cast<std::size_t>(edge.d0)].point;
        const MapPoint& d1 = graph.centers[static_cast<std::size_t>(edge.d1)].point;
        const MapPoint mid = graph.on_surface(MapPoint{
            (d0.x + d1.x) * 0.5, (d0.y + d1.y) * 0.5, (d0.z + d1.z) * 0.5});
        ++causeway_edges;
        if (!field.at(nearest_cell(graph, mid), mid).bridge) ++clear;
    }
    maps_logger().info("causeway edges: " + std::to_string(clear) + " of " +
                       std::to_string(causeway_edges) + " report no deck");
    // Not asserted non-empty: whether this fixture routes a road into a water cell at all is the
    // generator's business, and the property is vacuously true when it does not.
    ASSERT_TRUE(clear == causeway_edges);
}

COOPA_TEST(a_sampling_floor_widens_a_carriageway_to_it) {
    // What a consumer sampling coarser than a road is wide depends on. Without it the narrowest
    // class is answered at its true width, lands on a sample point only here and there, and bakes
    // as a dotted line; with it every carriageway is at least the floor and a run is continuous.
    const MapConfig config = road_config();
    MapGenerator generator(config, maps_logger());
    generator.generate();
    const MapGraph& graph = generator.graph();
    const RoadField field(graph, config);

    const double trail_half = road_width_for(config, RoadClass::Trail) * 0.5;
    const double floor = trail_half * 4.0;   // comfortably wider than any class here

    std::size_t probed = 0, widened = 0, reached_further = 0;
    for (const MapRoad& run : graph.roads) {
        for (std::size_t i = 1; i < run.points.size(); ++i) {
            const MapPoint& a = run.points[i - 1];
            const MapPoint& b = run.points[i];
            const MapPoint mid{(a.x + b.x) * 0.5, (a.y + b.y) * 0.5, (a.z + b.z) * 0.5};
            const MapCenter& cell = nearest_cell(graph, mid);
            const RoadSample bare = field.at(cell, mid);
            const RoadSample wide = field.at(cell, mid, floor);
            if (bare.road_class == RoadClass::None) continue;
            ++probed;
            // The floor is what the width reads as, and it never narrows one.
            if (wide.half_width >= floor - 1e-12 && wide.half_width >= bare.half_width) ++widened;
            // And the class is unchanged. The floor is applied to what the winner answers with
            // and not to picking the winner, precisely so a crossroads still reads as the road
            // the point is standing on rather than as whichever centreline is nearer.
            if (wide.road_class == bare.road_class) ++reached_further;
        }
    }
    ASSERT_TRUE(probed > 100);
    ASSERT_TRUE(widened == probed);
    ASSERT_TRUE(reached_further == probed);

    // And the floor REACHES: a point beside the centreline, further out than the carriageway's
    // true half-width but inside the floor, is off the road without it and on the road with it.
    // That is the whole purpose, and probing the centreline itself would not test it -- every
    // run point is on its own carriageway at any width.
    std::size_t beside = 0, brought_on = 0;
    for (const MapRoad& run : graph.roads) {
        if (run.points.size() < 2) continue;
        const double half = road_width_for(config, run.road_class) * 0.5;
        if (!(floor > half)) continue;
        const double offset = (half + floor) * 0.5;   // between the true width and the floor
        for (std::size_t i = 1; i < run.points.size(); ++i) {
            const MapPoint& a = run.points[i - 1];
            const MapPoint& b = run.points[i];
            MapPoint dir{b.x - a.x, b.y - a.y, b.z - a.z};
            const double len = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
            if (len <= 1e-9) continue;
            dir = MapPoint{dir.x / len, dir.y / len, dir.z / len};
            const MapPoint mid{(a.x + b.x) * 0.5, (a.y + b.y) * 0.5, (a.z + b.z) * 0.5};

            // Across the run: on a globe that is the run's direction crossed with the radial, on
            // a plane the plain 2D perpendicular.
            MapPoint side;
            if (graph.is_sphere()) {
                const double r = std::sqrt(mid.x * mid.x + mid.y * mid.y + mid.z * mid.z);
                if (r <= 1e-9) continue;
                const MapPoint up{mid.x / r, mid.y / r, mid.z / r};
                side = MapPoint{dir.y * up.z - dir.z * up.y, dir.z * up.x - dir.x * up.z,
                                dir.x * up.y - dir.y * up.x};
            } else {
                side = MapPoint{-dir.y, dir.x, 0.0};
            }
            const double sl = std::sqrt(side.x * side.x + side.y * side.y + side.z * side.z);
            if (sl <= 1e-9) continue;

            const MapPoint probe = graph.on_surface(MapPoint{mid.x + side.x / sl * offset,
                                                             mid.y + side.y / sl * offset,
                                                             mid.z + side.z / sl * offset});
            const MapCenter& cell = nearest_cell(graph, probe);
            if (field.at(cell, probe).on_road()) continue;   // already on some other road
            ++beside;
            if (field.at(cell, probe, floor).on_road()) ++brought_on;
        }
    }
    maps_logger().info("road sampling floor: " + std::to_string(widened) + " of " +
                       std::to_string(probed) + " widened; " + std::to_string(brought_on) +
                       " of " + std::to_string(beside) + " points beside a carriageway brought on");
    ASSERT_TRUE(beside > 50);
    // Not every one: a point this far out can fall nearer ANOTHER run whose own floor-widened
    // carriageway still does not reach it. The overwhelming majority is the property.
    ASSERT_TRUE(brought_on * 10 >= beside * 9);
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
