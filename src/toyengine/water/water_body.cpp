#include <toyengine/water/water_body.h>

#include <coopa/scene/scene_object.h>
#include <gfxcoopa/engine/components/mesh_renderer.h>
#include <gfxcoopa/engine/data/mesh.h>
#include <toyengine/water/water_waves.h>

namespace toy {
namespace water {

void WaterBody::set_geometry(std::vector<glm::vec3> positions, std::vector<glm::vec2> uvs, std::vector<uint32_t> indices) {
    set_geometry(std::move(positions), std::move(uvs), std::move(indices), {});
}

void WaterBody::set_geometry(std::vector<glm::vec3> positions, std::vector<glm::vec2> uvs,
                             std::vector<uint32_t> indices, std::vector<float> depths) {
    set_geometry(std::move(positions), std::move(uvs), std::move(indices), std::move(depths), {});
}

void WaterBody::set_geometry(std::vector<glm::vec3> positions, std::vector<glm::vec2> uvs,
                             std::vector<uint32_t> indices, std::vector<float> depths,
                             std::vector<float> wave_scales) {
    geometry_positions    = std::move(positions);
    geometry_uvs          = std::move(uvs);
    geometry_indices      = std::move(indices);
    geometry_depths       = std::move(depths);
    geometry_wave_scales  = std::move(wave_scales);
    mark_dirty();
}

void WaterBody::mark_dirty() {
    baked = false;
    bake_stage = 0;
}

const WaveSet& WaterBody::wave_set() const {
    if (!wave_set_.matches(live_waves())) wave_set_ = WaveSet::from(live_waves());
    return wave_set_;
}

void copy_water_settings(const WaterBody& from, WaterBody& to) {
    to.tile_size = from.tile_size;
    to.waves = from.waves;
    to.wind_response = from.wind_response;
    to.flow_speed = from.flow_speed;
    to.flow_min_speed = from.flow_min_speed;
    to.flow_slope_gain = from.flow_slope_gain;
    to.obstacle_radius = from.obstacle_radius;
    to.wake_length = from.wake_length;
    to.deep_color = from.deep_color;
    to.foam_color = from.foam_color;
    to.foam_amount = from.foam_amount;
    to.shore_foam_depth = from.shore_foam_depth;
    to.edge_fade_depth = from.edge_fade_depth;
    to.ripple_strength = from.ripple_strength;
    to.ripple_scale = from.ripple_scale;
    to.clarity = from.clarity;
    to.underwater_color = from.underwater_color;
    to.underwater_visibility = from.underwater_visibility;
    to.underwater_absorption = from.underwater_absorption;
    to.caustics = from.caustics;
    to.density = from.density;
    to.max_depth = from.max_depth;
    to.fluid = from.fluid;
    to.emissive_color = from.emissive_color;
    to.emissive_strength = from.emissive_strength;
    to.viscosity = from.viscosity;
    to.temperature_c = from.temperature_c;
}

void apply_fluid_preset(WaterBody& body, FluidKind kind) {
    body.fluid = kind;
    if (kind == FluidKind::Water) {
        const WaterBody fresh;
        body.emissive_color = fresh.emissive_color;
        body.emissive_strength = fresh.emissive_strength;
        body.viscosity = fresh.viscosity;
        body.temperature_c = fresh.temperature_c;
        body.deep_color = fresh.deep_color;
        body.foam_color = fresh.foam_color;
        body.foam_amount = fresh.foam_amount;
        body.clarity = fresh.clarity;
        body.underwater_color = fresh.underwater_color;
        body.underwater_visibility = fresh.underwater_visibility;
        body.underwater_absorption = fresh.underwater_absorption;
        body.caustics = fresh.caustics;
        body.density = fresh.density;
        body.waves = fresh.waves;
        body.wind_response = fresh.wind_response;
        body.ripple_strength = fresh.ripple_strength;
        body.ripple_scale = fresh.ripple_scale;
        return;
    }

    // Every preset below starts from water's own defaults and then says only what differs, so a
    // field nobody mentions is water's rather than whatever the body happened to carry. Without
    // this, switching a body from lava to methane left it emitting.
    {
        const WaterBody fresh;
        body.emissive_color = fresh.emissive_color;
        body.emissive_strength = fresh.emissive_strength;
        body.viscosity = fresh.viscosity;
        body.temperature_c = fresh.temperature_c;
        body.caustics = fresh.caustics;
        body.waves = fresh.waves;
        body.wind_response = fresh.wind_response;
    }

    switch (kind) {
        case FluidKind::Water:
            break;   // returned above

        case FluidKind::Lava:
            // The albedo is the COOLED CRUST and the heat arrives as emission, for the same
            // reason the lava tile surface works that way: a body whose own colour was already
            // orange reads as orange water the moment it is in shadow.
            body.deep_color = {0.05f, 0.02f, 0.015f};
            body.emissive_color = {1.0f, 0.32f, 0.06f};
            // Low for the same reason the lava GROUND's is (see terrain_styled.glsl): a lake of
            // this fills a large part of the frame, and at a fire's brightness it saturates to
            // white.
            body.emissive_strength = 1.1f;
            // Opaque within centimetres, so nothing of the bed shows through and the surface
            // carries the whole look. `clarity` is the depth at which it reads ~63% opaque.
            body.clarity = 0.05f;
            // "Foam" on lava is the pale crust that gathers where a flow meets its edge.
            body.foam_color = {0.28f, 0.11f, 0.07f};
            body.foam_amount = 0.55f;
            // Basaltic melt, a little under three times water.
            body.density = 2800.0f;
            body.temperature_c = 1100.0f;
            body.viscosity = 0.88f;
            // Long, low, slow swells rather than chop -- and deaf to the weather, since wind
            // does not raise waves on something this viscous.
            body.waves.amplitude = 0.06f;
            body.waves.wavelength = 14.0f;
            body.waves.steepness = 0.15f;
            body.wind_response = 0.0f;
            body.ripple_strength = 0.08f;
            body.ripple_scale = 0.35f;
            // Submerged in lava nothing is visible at all, and the little that is read is red.
            body.underwater_color = {0.35f, 0.06f, 0.01f};
            body.underwater_visibility = 0.6f;
            body.underwater_absorption = {0.2f, 3.0f, 6.0f};
            break;

        case FluidKind::Methane:
            // The thing to get right is that it is CLEAR and the ground under it is dark, so a
            // sea of it reads as a black mirror rather than as a dark blue sea: nearly all of
            // what you see is the sky reflected off it. Hence a very dark deep colour with a
            // long clarity rather than a mid-blue with a short one.
            body.deep_color = {0.016f, 0.020f, 0.026f};
            body.clarity = 9.0f;
            // Barely any foam: a third of water's surface tension, and nothing dissolved in it
            // to hold a bubble.
            body.foam_color = {0.46f, 0.44f, 0.40f};
            body.foam_amount = 0.2f;
            body.shore_foam_depth = 0.3f;
            body.density = 450.0f;
            body.temperature_c = -179.0f;
            body.viscosity = 0.0f;
            // Half water's density against a seventh of the gravity: the same wind raises waves
            // that are taller and much further apart, and slower.
            body.waves.amplitude = 1.6f;
            body.waves.wavelength = 34.0f;
            body.waves.steepness = 0.22f;
            body.ripple_strength = 0.5f;
            body.ripple_scale = 0.7f;
            body.underwater_color = {0.02f, 0.025f, 0.03f};
            body.underwater_visibility = 30.0f;
            // Almost colourless: it absorbs slowly and evenly, where water eats red first.
            body.underwater_absorption = {0.05f, 0.045f, 0.04f};
            body.caustics = 0.7f;
            break;

        case FluidKind::Ammonia:
            // A melt, not a liquid: part frozen and so pale and scattering rather than clear.
            body.deep_color = {0.31f, 0.36f, 0.39f};
            body.clarity = 1.1f;
            body.foam_color = {0.86f, 0.90f, 0.92f};
            body.foam_amount = 0.8f;
            body.density = 900.0f;
            body.temperature_c = -60.0f;
            // Slushy: it has a direction and creeps along it.
            body.viscosity = 0.45f;
            body.waves.amplitude = 0.3f;
            body.waves.wavelength = 11.0f;
            body.waves.steepness = 0.2f;
            body.wind_response = 0.35f;
            body.ripple_strength = 0.2f;
            body.ripple_scale = 0.8f;
            body.underwater_color = {0.30f, 0.35f, 0.38f};
            body.underwater_visibility = 3.5f;
            body.underwater_absorption = {0.3f, 0.26f, 0.22f};
            body.caustics = 0.25f;
            break;

        case FluidKind::Nitrogen:
            // The clearest fluid here and the coldest: a lake of it is a window onto its own
            // bed, so the colour is almost nothing and the clarity is the longest in the table.
            body.deep_color = {0.05f, 0.07f, 0.09f};
            body.clarity = 14.0f;
            body.foam_color = {0.80f, 0.86f, 0.90f};
            body.foam_amount = 0.35f;
            body.shore_foam_depth = 0.25f;
            body.density = 810.0f;
            body.temperature_c = -196.0f;
            body.viscosity = 0.0f;
            // It boils at a touch of warmth, so the surface is never still -- small, fast chop
            // rather than swell.
            body.waves.amplitude = 0.1f;
            body.waves.wavelength = 3.2f;
            body.waves.steepness = 0.3f;
            body.ripple_strength = 0.6f;
            body.ripple_scale = 2.2f;
            body.underwater_color = {0.06f, 0.09f, 0.12f};
            body.underwater_visibility = 45.0f;
            body.underwater_absorption = {0.03f, 0.03f, 0.028f};
            body.caustics = 1.2f;
            break;

        case FluidKind::Acid:
            // Dense, and the one exotic fluid whose own colour you really do see: it is the
            // sulphur that makes it yellow-green, not the depth.
            body.deep_color = {0.44f, 0.46f, 0.18f};
            body.clarity = 2.4f;
            body.foam_color = {0.90f, 0.92f, 0.66f};
            body.foam_amount = 0.65f;
            body.density = 1830.0f;
            body.temperature_c = 90.0f;
            body.viscosity = 0.3f;
            body.waves.amplitude = 0.22f;
            body.waves.wavelength = 7.0f;
            body.waves.steepness = 0.26f;
            body.wind_response = 0.6f;
            body.ripple_strength = 0.3f;
            body.ripple_scale = 1.4f;
            body.underwater_color = {0.40f, 0.42f, 0.14f};
            body.underwater_visibility = 6.0f;
            body.underwater_absorption = {0.22f, 0.18f, 0.6f};
            body.caustics = 0.4f;
            break;

        case FluidKind::Tar:
            // Opaque, matte and almost motionless. Tar is what `viscosity` was written for: the
            // flow bake still gives it a direction, and at 0.97 it creeps along it.
            body.deep_color = {0.018f, 0.015f, 0.014f};
            body.clarity = 0.03f;
            body.foam_color = {0.16f, 0.13f, 0.11f};
            body.foam_amount = 0.15f;
            body.density = 1200.0f;
            body.temperature_c = 20.0f;
            body.viscosity = 0.97f;
            body.waves.amplitude = 0.03f;
            body.waves.wavelength = 18.0f;
            body.waves.steepness = 0.08f;
            body.wind_response = 0.0f;
            body.ripple_strength = 0.04f;
            body.ripple_scale = 0.25f;
            body.underwater_color = {0.01f, 0.009f, 0.008f};
            body.underwater_visibility = 0.3f;
            body.underwater_absorption = {4.0f, 4.0f, 4.0f};
            body.caustics = 0.0f;
            break;
    }
}

FluidKind fluid_kind_from_name(const std::string& name) {
    for (std::size_t i = 0; i < k_fluid_kind_count; ++i) {
        const FluidKind candidate = static_cast<FluidKind>(i);
        if (name == fluid_kind_name(candidate)) return candidate;
    }
    return FluidKind::Water;
}

const char* fluid_kind_name(FluidKind kind) {
    switch (kind) {
        case FluidKind::Water:    return "water";
        case FluidKind::Lava:     return "lava";
        case FluidKind::Methane:  return "methane";
        case FluidKind::Ammonia:  return "ammonia";
        case FluidKind::Nitrogen: return "nitrogen";
        case FluidKind::Acid:     return "acid";
        case FluidKind::Tar:      return "tar";
    }
    return "water";
}

} // namespace water
} // namespace toy
