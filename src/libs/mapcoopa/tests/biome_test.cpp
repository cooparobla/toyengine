/**
 * @file biome_test.cpp
 * @brief Biome classification: the on-disk names, the classifier's decision table, water
 *        cells always reading as water, and the habitability table's hard exclusions.
 *
 * Not tested: how many distinct biomes a given map happens to reach, or the tuned habitability
 * values themselves -- both are tuning, not contract. Temperature, which feeds the classifier,
 * is climate_test.
 */

#include <coopa/testing/test.h>

#include "support/map_fixtures.h"

#include <coopa/maps/biome.h>

using namespace mapcoopa_test;

COOPA_TEST_SUITE("biome");

COOPA_TEST(biome_name_round_trips) {
    for (std::size_t i = 0; i < k_biome_count; ++i) {
        const Biome biome = static_cast<Biome>(i);
        ASSERT_TRUE(biome_from_name(biome_name(biome)) == biome);
    }
    // Maps saved by the original generator spelled this one wrong.
    ASSERT_TRUE(biome_from_name("temperate_decidious_forest") == Biome::TemperateDeciduousForest);
    ASSERT_TRUE(biome_from_name("not_a_biome") == Biome::Ocean);
}

COOPA_TEST(classify_biome_table) {
    // Water and shore states short-circuit the climate diagram.
    ASSERT_TRUE(classify_biome(0.9, 0.9, 0.5, false, true, false) == Biome::Ocean);
    ASSERT_TRUE(classify_biome(0.5, 0.5, 0.5, false, false, true) == Biome::Beach);

    // A water cell is `Ice` or `Lake` and nothing else, at any elevation and any moisture --
    // see `water_cells_always_get_a_water_biome` for why that matters. A shallow lake must not
    // come back `Marsh`, nor a high one `Ice`.
    ASSERT_TRUE(classify_biome(0.05, 0.5, 0.5, true, false, false) == Biome::Lake);
    ASSERT_TRUE(classify_biome(0.9, 0.5, 0.5, true, false, false) == Biome::Lake);
    ASSERT_TRUE(classify_biome(0.5, 0.5, 0.5, true, false, false) == Biome::Lake);
    ASSERT_TRUE(classify_biome(0.05, 0.9, 0.9, true, false, false) == Biome::Lake);
    // Frozen on temperature alone, which already carries the altitude lapse rate.
    ASSERT_TRUE(classify_biome(0.5, 0.5, 0.1, true, false, false) == Biome::Ice);
    ASSERT_TRUE(classify_biome(0.05, 0.5, 0.1, true, false, false) == Biome::Ice);

    // Wetlands are *land*: low, wet ground beside the water, never a water cell itself.
    ASSERT_TRUE(classify_biome(0.05, 0.9, 0.5, false, false, false) == Biome::Marsh);
    ASSERT_TRUE(classify_biome(0.05, 0.9, 0.9, false, false, false) == Biome::Swamp);
    ASSERT_TRUE(classify_biome(0.05, 0.9, 0.3, false, false, false) == Biome::BorealWetland);
    // Low but dry is not a wetland, and frozen ground is permafrost not marsh.
    ASSERT_TRUE(classify_biome(0.05, 0.4, 0.5, false, false, false) != Biome::Marsh);
    ASSERT_TRUE(classify_biome(0.05, 0.9, 0.1, false, false, false) != Biome::Marsh);
    // A warm wet shore is mangrove; a frozen one is tundra.
    ASSERT_TRUE(classify_biome(0.5, 0.8, 0.9, false, false, true) == Biome::Mangrove);
    ASSERT_TRUE(classify_biome(0.5, 0.5, 0.1, false, false, true) == Biome::Tundra);

    // Same elevation and moisture, different latitude -- the whole point of classifying in
    // three dimensions rather than two.
    const double elevation = 0.45;
    const double moisture = 0.6;
    ASSERT_TRUE(classify_biome(elevation, moisture, 0.1, false, false, false) == Biome::Snow);
    ASSERT_TRUE(classify_biome(elevation, moisture, 0.3, false, false, false) == Biome::Taiga);
    ASSERT_TRUE(classify_biome(elevation, moisture, 0.5, false, false, false)
                == Biome::TemperateDeciduousForest);
    ASSERT_TRUE(classify_biome(elevation, moisture, 0.9, false, false, false)
                == Biome::TropicalSeasonalForest);

    // Climate extremes reach the new entries.
    ASSERT_TRUE(classify_biome(0.9, 0.3, 0.05, false, false, false) == Biome::Glacier);
    ASSERT_TRUE(classify_biome(0.2, 0.05, 0.1, false, false, false) == Biome::ColdDesert);
    ASSERT_TRUE(classify_biome(0.2, 0.3, 0.3, false, false, false) == Biome::Steppe);
    ASSERT_TRUE(classify_biome(0.2, 0.4, 0.9, false, false, false) == Biome::Savanna);
    ASSERT_TRUE(classify_biome(0.9, 0.6, 0.5, false, false, false) == Biome::AlpineMeadow);
    ASSERT_TRUE(classify_biome(0.05, 0.05, 0.9, false, false, false) == Biome::SaltFlat);
    ASSERT_TRUE(classify_biome(0.9, 0.05, 0.9, false, false, false) == Biome::VolcanicField);
}

/**
 * @brief A cell with water in it is classified as water, on every map.
 *
 * The layer a reader actually looks at is coloured by *biome*, not by `MapCenter::water`, so
 * those two disagreeing is a visible defect however sound the underlying data is. A low water
 * cell classed `Marsh` or a high one `Ice` -- dark green and near-white -- makes a river that
 * ends in a shallow lake end in what reads as forest, and a lake you cannot see is
 * indistinguishable from no lake at all.
 *
 * Asserted over a generated map rather than on the classifier alone because the two can
 * disagree through the *arguments*: `PassBiomes` passes `land_height()`, so the thresholds are
 * fractions of the land range, and that rescale can push most lakes under a land threshold such
 * as a marsh cut-off. A table test on `classify_biome()` would not see it.
 */
COOPA_TEST(water_cells_always_get_a_water_biome) {
    const MapGraph& graph = shared_world().graph();

    std::size_t water_cells = 0;
    for (const MapCenter& center : graph.centers) {
        if (!center.water) {
            // And the converse: dry land never claims a water biome.
            ASSERT_TRUE(center.biome != Biome::Ocean && center.biome != Biome::Lake
                        && center.biome != Biome::Ice);
            continue;
        }
        ++water_cells;
        ASSERT_TRUE(center.biome == Biome::Ocean || center.biome == Biome::Lake
                    || center.biome == Biome::Ice);
        ASSERT_TRUE(center.ocean == (center.biome == Biome::Ocean));
    }
    ASSERT_TRUE(water_cells > 0);

    // Which is what makes this true: every river empties into a cell whose *colour* is water.
    ASSERT_TRUE(!graph.rivers.empty());
    for (const MapRiver& river : graph.rivers) {
        const MapCorner& mouth = graph.corners[static_cast<std::size_t>(river.corners.back())];
        bool into_water = false;
        for (const CenterId center_id : mouth.touches) {
            const MapCenter& center = graph.centers[static_cast<std::size_t>(center_id)];
            into_water = into_water
                || center.biome == Biome::Ocean || center.biome == Biome::Lake
                || center.biome == Biome::Ice;
        }
        ASSERT_TRUE(into_water);
    }
}

/**
 * @brief The habitability table's hard exclusions, and full coverage of the enum.
 *
 * The town and road passes both read this one table, so a zero here means nothing is built and
 * no road is routed cheaply through it.
 */
COOPA_TEST(biome_habitability_excludes_the_uninhabitable) {
    ASSERT_TRUE(biome_habitability(Biome::Ocean) == 0.0);
    ASSERT_TRUE(biome_habitability(Biome::Lake) == 0.0);
    ASSERT_TRUE(biome_habitability(Biome::Ice) == 0.0);
    ASSERT_TRUE(biome_habitability(Biome::Glacier) == 0.0);
    ASSERT_TRUE(biome_habitability(Biome::Scorched) == 0.0);
    ASSERT_TRUE(biome_habitability(Biome::VolcanicField) == 0.0);

    // Every value is in range, and the switch covers the whole enum -- a biome added without a
    // case would fall through to the 0.0 return and be silently uninhabitable.
    std::size_t habitable = 0;
    for (std::size_t i = 0; i < k_biome_count; ++i) {
        const double value = biome_habitability(static_cast<Biome>(i));
        ASSERT_TRUE(value >= 0.0 && value <= 1.0);
        if (value > 0.0) ++habitable;
    }
    ASSERT_TRUE(habitable > 0);
}

COOPA_TEST(biome_profile_names_round_trip) {
    for (std::size_t i = 0; i < k_biome_profile_count; ++i) {
        const BiomeProfile profile = static_cast<BiomeProfile>(i);
        ASSERT_TRUE(biome_profile_from_name(biome_profile_name(profile)) == profile);
    }
    ASSERT_TRUE(biome_profile_from_name("not_a_profile") == BiomeProfile::Temperate);
}

COOPA_TEST(barren_profile_classifies_on_elevation_and_heat) {
    const auto barren = [](double elevation, double temperature) {
        return classify_biome(elevation, 0.0, temperature, false, false, false,
                              BiomeProfile::Barren);
    };
    ASSERT_TRUE(barren(0.1, 0.4) == Biome::BasaltPlain);   // the maria floor the basins
    ASSERT_TRUE(barren(0.9, 0.4) == Biome::Bare);          // bright highlands
    ASSERT_TRUE(barren(0.5, 0.9) == Biome::Scorched);      // the sun-facing extreme
    ASSERT_TRUE(barren(0.5, 0.4) == Biome::Regolith);      // everything between
    // Any water a config leaves on is frozen solid under vacuum.
    ASSERT_TRUE(classify_biome(0.1, 0.0, 0.9, true, false, false, BiomeProfile::Barren)
                == Biome::Ice);
}

COOPA_TEST(volcanic_profile_runs_on_the_activity_axis) {
    const auto volcanic = [](double elevation, double temperature) {
        return classify_biome(elevation, 0.0, temperature, false, false, false,
                              BiomeProfile::Volcanic);
    };
    ASSERT_TRUE(volcanic(0.05, 0.5) == Biome::LavaField);     // lava floods the basins
    ASSERT_TRUE(volcanic(0.9, 0.5) == Biome::Scorched);       // peaks scorched clean
    ASSERT_TRUE(volcanic(0.5, 0.9) == Biome::VolcanicField);  // hottest open ground
    ASSERT_TRUE(volcanic(0.5, 0.6) == Biome::BasaltPlain);    // the middle
    ASSERT_TRUE(volcanic(0.5, 0.2) == Biome::SulfurFlat);     // the cool deposits
}

COOPA_TEST(glacial_profile_freezes_the_world_through) {
    const auto glacial = [](double elevation, double temperature) {
        return classify_biome(elevation, 0.0, temperature, false, false, false,
                              BiomeProfile::Glacial);
    };
    ASSERT_TRUE(glacial(0.1, 0.3) == Biome::Ice);       // lowland ice sheets
    ASSERT_TRUE(glacial(0.9, 0.3) == Biome::Glacier);   // glacier heights
    ASSERT_TRUE(glacial(0.5, 0.3) == Biome::Snow);      // snowfields between
    ASSERT_TRUE(glacial(0.5, 0.8) == Biome::Bare);      // rock only where warmest
}

COOPA_TEST(cryogenic_profile_keeps_its_liquid_and_sorts_its_ground_by_fallout) {
    const auto cryo = [](double elevation, double temperature, bool water, bool ocean) {
        return classify_biome(elevation, 0.0, temperature, water, ocean, false,
                              BiomeProfile::Cryogenic);
    };
    // The branch that separates this profile from `Glacial`, and the reason it cannot simply be
    // Glacial turned colder: a basin here holds a liquid that is stable at this temperature, so
    // it stays a basin. Glacial would have frozen both of these into ice at their own surface.
    ASSERT_TRUE(cryo(0.1, 0.1, true, true) == Biome::Ocean);
    ASSERT_TRUE(cryo(0.1, 0.1, true, false) == Biome::Lake);

    // Dry ground, sorted by what settles on it. The coldest keeps volatile frost whatever its
    // height, the heights are scoured back to the ice they are made of, and everything else is
    // the organic fallout that gives the world its colour.
    ASSERT_TRUE(cryo(0.1, 0.1, false, false) == Biome::NitrogenFrost);   // the caps
    ASSERT_TRUE(cryo(0.9, 0.1, false, false) == Biome::NitrogenFrost);   // cold beats height
    ASSERT_TRUE(cryo(0.9, 0.6, false, false) == Biome::IceBedrock);      // scoured heights
    ASSERT_TRUE(cryo(0.4, 0.6, false, false) == Biome::TholinDune);      // the dune seas
    ASSERT_TRUE(cryo(0.1, 0.6, false, false) == Biome::TholinDune);      // and the lows

    // None of the three is habitable, and none of them is reachable any other way.
    ASSERT_TRUE(biome_habitability(Biome::TholinDune) == 0.0);
    ASSERT_TRUE(biome_habitability(Biome::IceBedrock) == 0.0);
    ASSERT_TRUE(biome_habitability(Biome::NitrogenFrost) == 0.0);
}

COOPA_TEST(infernal_profile_sorts_by_height_because_heat_tells_it_nothing) {
    const auto infernal = [](double elevation, double temperature) {
        return classify_biome(elevation, 0.0, temperature, false, false, false,
                              BiomeProfile::Infernal);
    };
    // The distinction from `Barren`, which is the profile this would otherwise be: air thick
    // enough to carry heat everywhere leaves a nearly flat temperature field, so ELEVATION has
    // to do the sorting. The same height gives the same ground whether it is the hottest part
    // of the world or the coolest.
    ASSERT_TRUE(infernal(0.1, 0.2) == Biome::SaltFlat);   // the lows baked out
    ASSERT_TRUE(infernal(0.1, 0.9) == Biome::SaltFlat);   // and heat does not change that
    ASSERT_TRUE(infernal(0.9, 0.2) == Biome::Bare);       // the heights keep their rock
    ASSERT_TRUE(infernal(0.9, 0.9) == Biome::Bare);
    ASSERT_TRUE(infernal(0.5, 0.5) == Biome::BasaltPlain);  // the resurfaced middle
    ASSERT_TRUE(infernal(0.5, 0.9) == Biome::Scorched);     // the hottest ground still shows

    // A basin on a world whose water boiled off is the salt it left, not a sea -- the opposite
    // of `Cryogenic`, where a basin keeps its liquid, and of `Glacial`, where it freezes.
    ASSERT_TRUE(classify_biome(0.1, 0.0, 0.5, true, true, false, BiomeProfile::Infernal)
                == Biome::SaltFlat);
}

COOPA_TEST(sooty_profile_is_dark_at_every_elevation_and_keeps_its_lakes) {
    const auto sooty = [](double elevation, double temperature, bool water, bool ocean) {
        return classify_biome(elevation, 0.0, temperature, water, ocean, false,
                              BiomeProfile::Sooty);
    };
    // The two things `Barren` -- the profile this would otherwise be -- gets wrong on a world
    // coated in its own soot. First: a basin here holds a liquid that is stable at this
    // surface's temperature, so it stays a basin rather than freezing at its own surface.
    ASSERT_TRUE(sooty(0.1, 0.5, true, true) == Biome::Ocean);
    ASSERT_TRUE(sooty(0.1, 0.5, true, false) == Biome::Lake);

    // Second: NOTHING it returns is bright. `Barren` crowns its heights with `Bare`, which bakes
    // to pale stone and makes half such a world white; every surface below bakes to basalt or
    // ash. That is the whole content of this profile, so it is what the test says.
    for (double elevation : {0.05, 0.3, 0.6, 0.85, 0.99}) {
        for (double temperature : {0.1, 0.5, 0.75, 0.95}) {
            const Biome biome = sooty(elevation, temperature, false, false);
            ASSERT_TRUE(biome == Biome::Scorched || biome == Biome::VolcanicField ||
                        biome == Biome::BasaltPlain);
        }
    }
    ASSERT_TRUE(sooty(0.9, 0.5, false, false) == Biome::Scorched);      // scoured heights
    ASSERT_TRUE(sooty(0.4, 0.9, false, false) == Biome::VolcanicField); // the warm middle
    ASSERT_TRUE(sooty(0.4, 0.3, false, false) == Biome::BasaltPlain);   // and the plain
}

COOPA_TEST(temperate_profile_is_untouched_by_the_new_set) {
    // The default profile must never reach the reduced-profile biomes: every existing map was
    // classified by the temperate diagram, and the new enumerators exist beyond its reach.
    for (double elevation : {0.05, 0.3, 0.7, 0.95}) {
        for (double moisture : {0.0, 0.3, 0.6, 0.9}) {
            for (double temperature : {0.1, 0.3, 0.5, 0.8}) {
                const Biome biome =
                    classify_biome(elevation, moisture, temperature, false, false, false);
                ASSERT_TRUE(biome != Biome::Regolith && biome != Biome::BasaltPlain
                            && biome != Biome::LavaField && biome != Biome::SulfurFlat);
            }
        }
    }
}
