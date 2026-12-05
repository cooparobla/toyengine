/**
 * @file biome.h
 * @brief The Whittaker biome taxonomy, its stable string names, and the
 *        temperature x elevation x moisture classifier that assigns one to a map cell.
 */

#ifndef COOPA_MAPS_BIOME_H
#define COOPA_MAPS_BIOME_H

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

namespace coopa {
namespace maps {

/**
 * @enum Biome
 * @brief The terrain classification assigned to every land or water cell.
 *
 * The set and the thresholds that produce it come from Amit Patel's
 * *Polygonal Map Generation* -- a coarse Whittaker diagram indexed by
 * temperature, elevation and moisture. Water, lake and coast cells, and every
 * `BiomeProfile` other than `Temperate`, are handled as special cases before
 * the diagram is consulted.
 *
 * Stored as an enum rather than a `std::string`: the renderer looks a colour up
 * per cell per frame, and a string compare chain of `k_biome_count` `==` tests
 * would be the hot path of that loop. The strings are `biome_name()`'s, for
 * serialisation only.
 */
enum class Biome {
    Ocean,
    Lake,
    Marsh,
    Ice,
    Beach,
    Snow,
    Tundra,
    Bare,
    Scorched,
    Taiga,
    Shrubland,
    TemperateDesert,
    TemperateRainForest,
    TemperateDeciduousForest,
    Grassland,
    TropicalRainForest,
    TropicalSeasonalForest,
    SubtropicalDesert,
    // Appended, never reordered: a biome's position is not its identity, but
    // inserting above would silently reinterpret every palette written by index.
    AlpineMeadow,
    Glacier,
    ColdDesert,
    Steppe,
    Savanna,
    Chaparral,
    Moorland,
    BorealWetland,
    Swamp,
    Mangrove,
    CloudForest,
    Badlands,
    SaltFlat,
    Dunes,
    VolcanicField,
    // The airless and volcanic set, reached through `BiomeProfile` rather than the
    // temperate Whittaker diagram.
    Regolith,
    BasaltPlain,
    LavaField,
    SulfurFlat,
    // The cryogenic set, reached only through `BiomeProfile::Cryogenic`. A world this cold has
    // no soil and no life, so what covers it is sorted by what FALLS on it and what is scoured
    // bare: organic haze fallout in the lows, water ice where the wind has stripped it, and
    // frozen volatiles wherever the ground never warms.
    TholinDune,
    IceBedrock,
    NitrogenFrost
};

/** @brief Number of distinct `Biome` values; the size of any biome-indexed table. */
inline constexpr std::size_t k_biome_count = 40;

/**
 * @enum BiomeProfile
 * @brief Which classification the land consults: the temperate Whittaker diagram, or one of the
 *        reduced diagrams for ground no earthlike climate describes.
 *
 * `Temperate` is the default and is bit-for-bit the classification every existing map was built
 * on. `Barren` is airless rock -- regolith plains, basalt lowlands, bright bare highlands --
 * classified on elevation with temperature deciding the scorched extreme. `Volcanic` is a young
 * hot surface -- lava floods in the basins, basalt and ash over the middle ground, sulphur
 * where the ground runs cooler -- classified on elevation with temperature as the activity axis.
 * `Glacial` is a world frozen through: ice sheets in the lowlands, snowfields over the middle,
 * glacier at the heights, bare rock only where the ground runs warmest.
 */
enum class BiomeProfile {
    Temperate,
    Barren,
    Volcanic,
    Glacial,
    /**
     * @brief Cold enough that the liquid is not water and the bedrock is.
     *
     * Not `Glacial` turned down. A glacial world is a water world that froze, so its classifier
     * ends every basin in ice; this one is a world whose seas are a liquid that water cannot
     * compete with, standing on ground made of the ice a glacial world's seas became. So the
     * water branch goes the other way here -- a basin stays LIQUID -- and the land is sorted by
     * what settles on it rather than by what grows.
     */
    Cryogenic,
    /**
     * @brief Baked: a surface where the water left and the heat never does.
     *
     * Not `Barren` turned up. A barren world is cold rock under vacuum, sorted by what the sun
     * reaches; this one is under air thick enough to carry heat everywhere, so TEMPERATURE
     * barely sorts it at all and elevation does the work -- the lows bake out to salt pans, the
     * middle ground is lava-plain basalt, and only the heights keep bare rock. A basin here is
     * not water, it is where water used to be.
     */
    Infernal,
    /**
     * @brief A surface made of the same dark stuff as the lakes standing on it.
     *
     * Not `Barren` with a different palette, and the difference is the water branch. `Barren`
     * ends every basin frozen, because a world with no air keeps no liquid; here the liquid is a
     * heavy hydrocarbon that is perfectly stable at this surface's temperature, so a basin stays
     * LIQUID -- the same argument `Cryogenic` makes about methane, about a different liquid.
     *
     * Every land surface it returns is dark by construction. There is no bright-heights row,
     * because the thing being sorted is not how much sun a slope gets but how thick a deposit
     * covering the whole world is, and the heights are where it is thinnest rather than absent.
     */
    Sooty
};

/** @brief Number of distinct `BiomeProfile` values. */
inline constexpr std::size_t k_biome_profile_count = 7;

/** @brief Maps a profile to its serialisation name. */
inline std::string_view biome_profile_name(BiomeProfile profile) {
    switch (profile) {
        case BiomeProfile::Temperate: return "temperate";
        case BiomeProfile::Barren:    return "barren";
        case BiomeProfile::Volcanic:  return "volcanic";
        case BiomeProfile::Glacial:   return "glacial";
        case BiomeProfile::Cryogenic: return "cryogenic";
        case BiomeProfile::Infernal:  return "infernal";
        case BiomeProfile::Sooty:     return "sooty";
    }
    return "temperate";
}

/** @brief Resolves a serialisation name back to its profile; unknown names are `Temperate`. */
inline BiomeProfile biome_profile_from_name(std::string_view name) {
    for (std::size_t i = 0; i < k_biome_profile_count; ++i) {
        const BiomeProfile candidate = static_cast<BiomeProfile>(i);
        if (biome_profile_name(candidate) == name) {
            return candidate;
        }
    }
    return BiomeProfile::Temperate;
}

/**
 * @brief Elevation below which land is basin floor: wetland if wet, salt flat if dry.
 *
 * A fraction of the *land* range rather than an absolute height -- `PassBiomes`
 * passes `land_height()`, so 0.12 is the lowest eighth of the ground above the
 * waterline, wherever the waterline happens to sit.
 */
inline constexpr double k_biome_basin_elevation = 0.12;
/** @brief Moisture above which basin floor is waterlogged rather than merely low. */
inline constexpr double k_biome_wetland_moisture = 0.7;
/** @brief Temperature below which the land is permanently frozen. */
inline constexpr double k_biome_frigid = 0.2;
/** @brief Temperature below which the land is boreal. */
inline constexpr double k_biome_cold = 0.4;
/** @brief Temperature above which the land is tropical. */
inline constexpr double k_biome_warm = 0.68;
/** @brief Temperature above which shores grow mangrove and wet basin ground becomes swamp. */
inline constexpr double k_biome_tropical = 0.72;

/** @brief Elevation above which the diagram takes its alpine row. */
inline constexpr double k_biome_alpine_elevation = 0.8;
/** @brief Elevation above which the diagram takes its montane row; below it, the lowland row. */
inline constexpr double k_biome_montane_elevation = 0.6;
/** @brief A lowland reference height. The diagram's rows branch on the two bands above only. */
inline constexpr double k_biome_lowland_elevation = 0.3;

/**
 * @brief Maps a biome to its serialisation name.
 *
 * These `snake_case` names are written into the `.yaml` and are the stable
 * on-disk identity of a biome -- adding a value to `Biome` is safe, renaming
 * one of these strings invalidates every saved map.
 *
 * @param biome The biome to name.
 * @return A `snake_case` identifier, e.g. `"temperate_deciduous_forest"`.
 */
inline std::string_view biome_name(Biome biome) {
    switch (biome) {
        case Biome::Ocean:                    return "ocean";
        case Biome::Lake:                     return "lake";
        case Biome::Marsh:                    return "marsh";
        case Biome::Ice:                      return "ice";
        case Biome::Beach:                    return "beach";
        case Biome::Snow:                     return "snow";
        case Biome::Tundra:                   return "tundra";
        case Biome::Bare:                     return "bare";
        case Biome::Scorched:                 return "scorched";
        case Biome::Taiga:                    return "taiga";
        case Biome::Shrubland:                return "shrubland";
        case Biome::TemperateDesert:          return "temperate_desert";
        case Biome::TemperateRainForest:      return "temperate_rain_forest";
        case Biome::TemperateDeciduousForest: return "temperate_deciduous_forest";
        case Biome::Grassland:                return "grassland";
        case Biome::TropicalRainForest:       return "tropical_rain_forest";
        case Biome::TropicalSeasonalForest:   return "tropical_seasonal_forest";
        case Biome::SubtropicalDesert:        return "subtropical_desert";
        case Biome::AlpineMeadow:             return "alpine_meadow";
        case Biome::Glacier:                  return "glacier";
        case Biome::ColdDesert:               return "cold_desert";
        case Biome::Steppe:                   return "steppe";
        case Biome::Savanna:                  return "savanna";
        case Biome::Chaparral:                return "chaparral";
        case Biome::Moorland:                 return "moorland";
        case Biome::BorealWetland:            return "boreal_wetland";
        case Biome::Swamp:                    return "swamp";
        case Biome::Mangrove:                 return "mangrove";
        case Biome::CloudForest:              return "cloud_forest";
        case Biome::Badlands:                 return "badlands";
        case Biome::SaltFlat:                 return "salt_flat";
        case Biome::Dunes:                    return "dunes";
        case Biome::VolcanicField:            return "volcanic_field";
        case Biome::Regolith:                 return "regolith";
        case Biome::BasaltPlain:              return "basalt_plain";
        case Biome::LavaField:                return "lava_field";
        case Biome::SulfurFlat:               return "sulfur_flat";
        case Biome::TholinDune:               return "tholin_dune";
        case Biome::IceBedrock:               return "ice_bedrock";
        case Biome::NitrogenFrost:            return "nitrogen_frost";
    }
    return "ocean";
}

/**
 * @brief Resolves a serialisation name back to its biome.
 *
 * Accepts `temperate_decidious_forest` as an on-disk alias of the correctly
 * spelled `temperate_deciduous_forest`, so a map file carrying the misspelling
 * still loads.
 *
 * @param name A name previously produced by `biome_name()`.
 * @return The matching biome, or `Biome::Ocean` if the name is unknown.
 */
inline Biome biome_from_name(std::string_view name) {
    for (std::size_t i = 0; i < k_biome_count; ++i) {
        const Biome candidate = static_cast<Biome>(i);
        if (biome_name(candidate) == name) {
            return candidate;
        }
    }
    if (name == "temperate_decidious_forest") {
        return Biome::TemperateDeciduousForest;
    }
    return Biome::Ocean;
}

/**
 * @brief How readily a biome supports settlement and the traffic between
 *        settlements, from 0 to 1.
 *
 * Zero entries are hard exclusions -- nothing is built on open water, ice or
 * scorched rock. Grassland and deciduous forest score highest, which is what
 * pushes settlements onto the temperate middle of a continent rather than its
 * extremes.
 *
 * Lives here beside `classify_biome()` for the same reason: it is a pure table
 * and can be exercised on a list of inputs without building a whole map to
 * reach it. Both the road pass and the town pass read it, so where people live
 * and where the roads between them run cannot disagree about which ground is
 * hospitable.
 *
 * @param biome The biome to weigh.
 * @return Habitability in `[0, 1]`; 0 means nothing is ever built there.
 */
inline double biome_habitability(Biome biome) {
    switch (biome) {
        case Biome::Grassland:                return 1.00;
        case Biome::TemperateDeciduousForest: return 0.90;
        case Biome::Beach:                    return 0.75;
        case Biome::Shrubland:                return 0.65;
        case Biome::TemperateRainForest:      return 0.60;
        case Biome::TropicalSeasonalForest:   return 0.60;
        case Biome::Marsh:                    return 0.35;
        case Biome::Taiga:                    return 0.35;
        case Biome::TropicalRainForest:       return 0.30;
        case Biome::TemperateDesert:          return 0.25;
        case Biome::SubtropicalDesert:        return 0.20;
        case Biome::Tundra:                   return 0.15;
        case Biome::Bare:                     return 0.05;
        // Grazing and grain country, second only to the temperate lowlands.
        case Biome::Savanna:                  return 0.70;
        case Biome::Steppe:                   return 0.60;
        case Biome::Chaparral:                return 0.55;
        case Biome::Moorland:                 return 0.45;
        case Biome::CloudForest:              return 0.45;
        case Biome::Mangrove:                 return 0.40;
        case Biome::Swamp:                    return 0.30;
        case Biome::AlpineMeadow:             return 0.30;
        case Biome::BorealWetland:            return 0.25;
        case Biome::ColdDesert:               return 0.12;
        case Biome::Badlands:                 return 0.10;
        case Biome::Dunes:                    return 0.05;
        case Biome::SaltFlat:                 return 0.03;
        // Nothing is built on open water, ice, bare volcanic rock, or ground with no air over it.
        case Biome::Ocean:
        case Biome::Lake:
        case Biome::Ice:
        case Biome::Snow:
        case Biome::Glacier:
        case Biome::VolcanicField:
        case Biome::Scorched:
        case Biome::Regolith:
        case Biome::BasaltPlain:
        case Biome::LavaField:
        case Biome::SulfurFlat:
        // Nor on ground whose liquid is not water. These three are listed rather than left to
        // the fallthrough so the switch stays exhaustive: a biome with no case here is silently
        // uninhabitable, which is the right answer for exactly these and the wrong one for a
        // biome somebody forgets.
        case Biome::TholinDune:
        case Biome::IceBedrock:
        case Biome::NitrogenFrost:            return 0.0;
    }
    return 0.0;
}

/**
 * @struct BiomeSample
 * @brief One point's terrain state and climate, as `classify_biome()` reads it.
 *
 * The fields a cell-level caller has are a subset of the ones a point-level
 * caller has, so the defaults describe an interior point: no shore nearby and
 * the ground arbitrarily far above any water. `BiomeField` fills every field
 * from its continuous queries; the cell-level overload of `classify_biome()`
 * fills the shore from the binary coast flag.
 */
struct BiomeSample {
    double elevation = 0.0;   /**< @brief Land-relative height in `[0, 1]`; see `land_height()`. */
    double moisture = 0.0;    /**< @brief Normalised wetness in `[0, 1]`. */
    double temperature = 0.0; /**< @brief Normalised warmth in `[0, 1]`; 0 polar, 1 equatorial. */
    /**
     * @brief Heat from under the ground in `[0, 1]`, separate from the climate.
     *
     * Only the profiles that freeze their water read it, and only to decide whether a
     * particular patch of that water is molten instead. See `MapCenter::warmth`.
     */
    double warmth = 0.0;
    bool is_water = false;    /**< @brief True under a lake or the ocean. */
    bool is_ocean = false;    /**< @brief True under the ocean specifically. */
    /** @brief Proximity to open water: 1 at the waterline, fading to 0 inland. */
    double shore = 0.0;
    /** @brief Height of the ground above the nearest water surface, in metres. */
    double relief_m = 1.0e9;
    /** @brief `MapConfig::beach_height_m`: how high a shore may stand and still be beach. */
    double beach_height_m = 6.0;
    /** @brief Which diagram classifies the land; see `BiomeProfile`. */
    BiomeProfile profile = BiomeProfile::Temperate;
};

/**
 * @brief What a frozen profile's water is where something under it is melting the crust.
 *
 * A glacial or airless world's water is ice everywhere, with one exception worth naming: a live
 * volcanic vent beneath it. That is what an ice moon with an ocean under its shell IS -- a
 * frozen lid with open water where the heat comes up -- and without the exception the whole
 * class of world is indistinguishable from a solid snowball. `warmth` is zero on every map that
 * has not set `natural.volcano_warmth`, so this reads as plain `Ice` unless asked otherwise.
 */
inline Biome thawed_(const BiomeSample& sample) {
    /** Half strength: the vent's core melts through, its fringe only thins the ice. */
    if (sample.warmth < 0.5) return Biome::Ice;
    return sample.is_ocean ? Biome::Ocean : Biome::Lake;
}

/**
 * @brief Classifies a point or cell from its terrain state and climate.
 *
 * Water state wins over climate: an ocean cell is `Ocean` at any latitude, an
 * inland water cell is `Ice` or `Lake` and never anything else, and a land cell
 * touching the ocean is a shore. Only the remaining interior land consults the climate
 * diagram.
 *
 * That diagram is three-dimensional -- temperature, then elevation, then
 * moisture. Temperature comes first because latitude is the strongest control
 * on what grows: the same height and rainfall give taiga at the pole and rain
 * forest at the equator. Elevation and moisture alone leave a third of the
 * table unreachable and put deserts at the pole.
 *
 * Lives here rather than inside the biome pass so it can be exercised directly
 * on a table of inputs, without building a whole map to reach it.
 *
 * @param sample The point's terrain state and climate; see `BiomeSample`.
 * @return The assigned biome.
 */
inline Biome classify_biome(const BiomeSample& sample) {
    const double elevation = sample.elevation;
    const double moisture = sample.moisture;
    const double temperature = sample.temperature;

    // --- Barren: airless rock -------------------------------------------------------------
    // No shore band, no wetland, no diagram row that assumes rainfall. Elevation carries the
    // look -- dark basalt floods the basins (the maria look), bright bare rock crowns the
    // heights -- and temperature alone separates the sun-scorched middle ground from regolith.
    // Any water a config leaves on is frozen solid: nothing stays liquid under vacuum.
    if (sample.profile == BiomeProfile::Barren) {
        if (sample.is_water) return thawed_(sample);
        if (elevation < 0.22) return Biome::BasaltPlain;
        if (elevation > 0.78) return Biome::Bare;
        if (temperature > 0.72) return Biome::Scorched;
        return Biome::Regolith;
    }

    // --- Volcanic: a young, hot surface ---------------------------------------------------
    // Lava floods the basins the way the sea floods a temperate map's, the peaks are scorched
    // clean, and in between temperature is the ACTIVITY axis: the hottest ground is open
    // volcanic field, the middle is basalt, and the coolest ground collects sulphur deposits.
    if (sample.profile == BiomeProfile::Volcanic) {
        if (sample.is_water || elevation < 0.14) return Biome::LavaField;
        if (elevation > 0.82) return Biome::Scorched;
        if (temperature > 0.78) return Biome::VolcanicField;
        if (temperature > 0.45) return Biome::BasaltPlain;
        return Biome::SulfurFlat;
    }

    // --- Cryogenic: a world whose seas are not water and whose bedrock is ----------------
    // Three land surfaces, sorted by what arrives on the ground rather than by what grows in
    // it. The haze that gives this world its sky is also the thing that colours it: it rains
    // out as organic sludge, drifts into dune fields, and is stripped off the heights by the
    // same wind that piled it. There is no fourth "plain" surface because on a world coated in
    // its own fallout a plain and a dune field are made of the same stuff.
    //
    // The water branch is the one that separates this from `Glacial`: a basin here holds a
    // liquid that is perfectly stable at this temperature, so it must NOT go through
    // `thawed_()`, whose whole job is to keep a frozen world's water frozen. Freezing a methane
    // sea does not give a colder sea, it gives a missing one.
    if (sample.profile == BiomeProfile::Cryogenic) {
        if (sample.is_water) return sample.is_ocean ? Biome::Ocean : Biome::Lake;
        // The caps, and they are volatile frost rather than the bedrock showing through.
        if (temperature < 0.25) return Biome::NitrogenFrost;
        // Scoured: the heights keep nothing loose, so the ice they are made of is what you see.
        if (elevation > 0.72) return Biome::IceBedrock;
        return Biome::TholinDune;
    }

    // --- Infernal: baked, and sorted by height rather than by heat ------------------------
    // The air on a world like this carries heat from its day side to its night side and from its
    // equator to its poles, so the temperature field is nearly flat and tells you almost nothing
    // about where you are. What is left to sort the ground is ELEVATION: the lows bake out to
    // salt and sulphate pans, the plains are the basalt the resurfacing left, and the heights --
    // the only ground that is genuinely cooler -- keep bare rock.
    if (sample.profile == BiomeProfile::Infernal) {
        // A basin, on a world whose water boiled off: the salt it left behind, not a sea.
        if (sample.is_water || elevation < 0.22) return Biome::SaltFlat;
        if (elevation > 0.80) return Biome::Bare;
        // The hottest ground still shows, it is just not what draws the map.
        if (temperature > 0.82) return Biome::Scorched;
        return Biome::BasaltPlain;
    }

    // --- Sooty: dark at every elevation ---------------------------------------------------
    // The one profile with no bright row in it. Its ground is basalt under a deposit of the same
    // soot its sky is made of, so what elevation sorts is how deep that deposit lies rather than
    // what is underneath it: the heights are scoured back to ash, the warm middle is open
    // volcanic field, and everything else is the basalt plain.
    //
    // The water branch, like `Cryogenic`'s and unlike `Barren`'s, does NOT go through
    // `thawed_()`: the lakes are tar at a temperature tar is liquid at, and freezing them would
    // not give colder lakes but missing ones.
    if (sample.profile == BiomeProfile::Sooty) {
        if (sample.is_water) return sample.is_ocean ? Biome::Ocean : Biome::Lake;
        if (elevation > 0.80) return Biome::Scorched;
        if (temperature > 0.70) return Biome::VolcanicField;
        return Biome::BasaltPlain;
    }

    // --- Glacial: frozen through --------------------------------------------------------
    // Ice sheets flood the lowlands the way lava floods a volcanic world's, snow blankets the
    // middle ground, glacier crowns the heights, and only the warmest ground bares its rock.
    if (sample.profile == BiomeProfile::Glacial) {
        if (sample.is_water) return thawed_(sample);
        if (elevation > 0.8) return Biome::Glacier;
        if (elevation < 0.18) return Biome::Ice;
        if (temperature > 0.6) return Biome::Bare;
        return Biome::Snow;
    }

    if (sample.is_ocean) {
        return Biome::Ocean;
    }
    if (sample.is_water) {
        // Every water cell gets a water biome, without exception. A cell with a
        // `water_level` is a body of water and has to *read* as one: handing a
        // shallow lake `Marsh` or `Swamp`, which are dark greens, would make rivers
        // on the biome and composite layers end in what looks like forest. Ending
        // in a lake you cannot see is indistinguishable from ending nowhere, and
        // "a river ends in water" is worth nothing if the map disagrees. `Marsh`
        // and `Swamp` are what the words mean -- wet *ground*, classified below.
        //
        // Freezing is on temperature alone. An elevation test here would
        // double-count altitude, because `PassTemperature` already applies an
        // altitude lapse rate -- a high lake would be frozen twice over and a cold
        // low one not at all. A tarn in a temperate zone is a lake.
        return temperature < k_biome_frigid ? Biome::Ice : Biome::Lake;
    }
    // The shore band. Graded on two real measures rather than cell adjacency:
    // how close the water is (`shore`, fading to zero inland) and how little the
    // ground has climbed above its surface (`relief_m`). The band is widest at
    // the waterline and pinches out where the ground climbs away -- so a flat
    // shelf carries a wide beach, and a cliff coast none at all, however close
    // the sea is: nothing low enough to be swash lies at its foot.
    if (sample.shore > 0.0 && sample.relief_m < sample.beach_height_m * sample.shore) {
        // A warm, wet shore grows mangrove; a cold one is bare shingle.
        if (temperature > k_biome_tropical && moisture > 0.6) return Biome::Mangrove;
        if (temperature < k_biome_frigid) return Biome::Tundra;
        return Biome::Beach;
    }

    // --- Wetland: waterlogged basin floor ---
    // Ahead of the climate bands because being under water most of the year
    // decides a biome more than latitude does. Moisture is seeded from lakes and
    // rivers, so this lands where it should: the low, wet ground beside water.
    // Frigid is excluded -- below freezing a basin is permafrost, not marsh, and
    // the frigid band below already answers for it.
    if (temperature >= k_biome_frigid && elevation < k_biome_basin_elevation
        && moisture > k_biome_wetland_moisture) {
        if (temperature < k_biome_cold) return Biome::BorealWetland;
        return temperature > k_biome_tropical ? Biome::Swamp : Biome::Marsh;
    }

    // --- Frigid: ice caps, glaciers and cold desert ---
    if (temperature < k_biome_frigid) {
        if (elevation > k_biome_alpine_elevation) return Biome::Glacier;
        if (moisture > 0.5) return Biome::Snow;
        if (moisture > 0.2) return Biome::Tundra;
        return Biome::ColdDesert;
    }

    // --- Cold: boreal ---
    if (temperature < k_biome_cold) {
        if (elevation > k_biome_alpine_elevation) {
            return moisture > 0.4 ? Biome::Snow : Biome::Bare;
        }
        if (elevation > k_biome_montane_elevation) {
            return moisture > 0.5 ? Biome::Taiga : Biome::Moorland;
        }
        if (moisture > 0.7) return Biome::BorealWetland;
        if (moisture > 0.4) return Biome::Taiga;
        if (moisture > 0.2) return Biome::Steppe;
        return Biome::ColdDesert;
    }

    // --- Temperate ---
    if (temperature < k_biome_warm) {
        if (elevation > k_biome_alpine_elevation) {
            if (moisture > 0.5) return Biome::AlpineMeadow;
            if (moisture > 0.25) return Biome::Bare;
            return Biome::Scorched;
        }
        if (elevation > k_biome_montane_elevation) {
            if (moisture > 0.7) return Biome::CloudForest;
            if (moisture > 0.4) return Biome::Shrubland;
            return Biome::TemperateDesert;
        }
        if (moisture > 0.83) return Biome::TemperateRainForest;
        if (moisture > 0.5) return Biome::TemperateDeciduousForest;
        if (moisture > 0.3) return Biome::Grassland;
        if (moisture > 0.16) return Biome::Chaparral;
        return Biome::TemperateDesert;
    }

    // --- Hot / tropical ---
    if (elevation > k_biome_alpine_elevation) {
        if (moisture > 0.5) return Biome::AlpineMeadow;
        if (moisture > 0.2) return Biome::Badlands;
        return Biome::VolcanicField;
    }
    if (elevation > k_biome_montane_elevation) {
        if (moisture > 0.66) return Biome::CloudForest;
        if (moisture > 0.33) return Biome::Savanna;
        return Biome::Badlands;
    }
    if (moisture > 0.75) return Biome::TropicalRainForest;
    if (moisture > 0.5) return Biome::TropicalSeasonalForest;
    if (moisture > 0.3) return Biome::Savanna;
    if (moisture > 0.12) return Biome::SubtropicalDesert;
    return elevation < k_biome_basin_elevation ? Biome::SaltFlat : Biome::Dunes;
}

/**
 * @brief `classify_biome()` from cell-level state, where the shore is a flag.
 *
 * What `PassBiomes` calls: a coast cell is the whole shore band at full
 * strength (`shore = 1`, `relief_m = 0`), rather than a graded distance into
 * it.
 *
 * @param elevation Normalised land-relative height in `[0, 1]`.
 * @param moisture Normalised wetness in `[0, 1]`.
 * @param temperature Normalised warmth in `[0, 1]`; 0 polar, 1 equatorial.
 * @param is_water True if the cell is a lake or ocean.
 * @param is_ocean True if the cell is connected to the map border by water.
 * @param is_coast True if the cell is land bordering an ocean cell.
 * @param profile Which diagram classifies the land; see `BiomeProfile`.
 * @param warmth Heat reaching the cell from below in `[0, 1]`, which thaws a frozen
 *        profile's water; see `thawed_()`. 0 on every map that sets no volcano warmth.
 * @return The assigned biome.
 */
inline Biome classify_biome(double elevation, double moisture, double temperature,
                            bool is_water, bool is_ocean, bool is_coast,
                            BiomeProfile profile = BiomeProfile::Temperate,
                            double warmth = 0.0) {
    BiomeSample sample;
    sample.elevation = elevation;
    sample.moisture = moisture;
    sample.temperature = temperature;
    sample.warmth = warmth;
    sample.is_water = is_water;
    sample.is_ocean = is_ocean;
    sample.shore = is_coast ? 1.0 : 0.0;
    sample.relief_m = is_coast ? 0.0 : sample.relief_m;
    sample.profile = profile;
    return classify_biome(sample);
}

} // namespace maps
} // namespace coopa

#endif // COOPA_MAPS_BIOME_H
