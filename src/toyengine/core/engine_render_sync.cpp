/**
 * @file engine_render_sync.cpp
 * @brief Scene state -> render config: the per-frame sync_* family.
 *
 * Each sync_*_render_state_() translates what the scene says (weather, sky, clouds, water,
 * surfaces, particles) into the live ToyRenderConfig, and the restore_* pair puts the config's
 * own values back when the scene stops driving them. Order-sensitive: they run from tick() in
 * the sequence Engine::tick() establishes.
 *
 * A sibling translation unit of engine.cpp -- same Engine class, same header
 * (toyengine/core/engine.h), split by concern.
 */

#include <coopa/debug/logger.h>
#include <glm/gtc/constants.hpp>

#include <toyengine/core/engine.h>

#include <toyengine/env/env_system.h>
#include <toyengine/instance/instance_painter_system.h>

// Implementation needs of this file. engine.h declares only what its own DECLARATIONS need,
// so every TU names what it uses -- see core/README.md's include rule.
#include <gfxcoopa/engine/loaders/mesh_loader.h>
#include <gfxcoopa/engine/loaders/skinned_mesh_source_loader.h>
#include <gfxcoopa/engine/loaders/texture_loader.h>
#include <gfxcoopa/engine/components/register.h>
#include <gfxcoopa/engine/components/camera_component.h>
#include <toyengine/anim/animation_system.h>
#include <toyengine/anim/animation_yaml.h>
#include <toyengine/anim/ik_system.h>
#include <coopa/scene/systems/transform_system.h>
#include <physxcoopa/physx_yaml.h>
#include <physxcoopa/debug/debug_draw.h>
#include <toyengine/core/branding.h>
#include <toyengine/io/user_settings.h>
#include <toyengine/audio/audio_components.h>
#include <sfxcoopa/sfx_yaml.h>
#include <uicoopa/audio/sound_library.h>
#include <toyengine/scene/camera_controller.h>
#include <toyengine/scene/free_mover.h>
#include <toyengine/scene/kinematic_control_system.h>
#include <toyengine/scene/register.h>
#include <toyengine/scene/scene_link.h>
#include <toyengine/world/snow_system.h>
#include <toyengine/world/terrain_system.h>
#include <toyengine/water/water_system.h>
#include <toyengine/particles/particle_system_runner.h>
#include <toyengine/particles/particle_yaml.h>
#include <toyengine/weather/weather_reactor.h>
#include <toyengine/render/visibility.h>
#include <toyengine/save/register.h>
#include <toyengine/world/terrain_component.h>

#include <toyengine/core/boot_splash.h>

#include <toyengine/audio/audio_system.h>
#include <toyengine/render/toy_render_pipeline.h>
#include <toyengine/scene/character_controller.h>
#include <toyengine/scene/kinematic_controller.h>
#include <toyengine/scene/mount.h>
#include <toyengine/weather/wind_system.h>
#include <toyengine/scene/ragdoll.h>
#include <toyengine/scene/rider.h>
#include <toyengine/scene/skinned_mesh_renderer.h>
#include <toyengine/scene/destruction_system.h>
#include <toyengine/scene/terrain_digger.h>
#include <toyengine/scene/turntable.h>
#include <toyengine/world/heightmap_terrain_system.h>

#include <uicoopa/render/icon_library.h>
#include <uicoopa/layout/canvas.h>
#include <toyengine/scene/view_camera.h>

namespace toy {
namespace core {

void Engine::push_view_camera_(coopa::scene::Scene& scene,
                               const coopa::gfx::engine::components::CameraComponent* camera) {
    // Pushed by system NAME rather than by walking every system: these seven are the ones that
    // measure "where is the viewer", and a system that does not is not meant to care.
    static constexpr const char* kViewerRelative[] = {
        "Terrain", "HeightmapTerrain", "Snow", "Water", "Weather", "ViewBlocker", "InstancePainter",
    };
    for (const char* name : kViewerRelative) {
        if (auto* sys = dynamic_cast<toy::scene::ViewCameraAware*>(scene.find_system(name))) {
            sys->set_view_camera(camera);
        }
    }
}

void Engine::sync_view_(coopa::scene::Scene& scene, render::ToyRenderPipeline& pipe,
                        ViewSync& state,
                        const coopa::gfx::engine::components::CameraComponent* camera, float dt,
                        render::FrameProfile* prof) {
    ViewSync* prev_sync = sync_;
    render::ToyRenderPipeline* prev_pipe = active_pipeline_;
    sync_ = &state;
    active_pipeline_ = &pipe;

    push_view_camera_(scene, camera);

    // Before every sync below: the sky, the clouds, the fog and the surface state all read
    // this one frame, so it has to be the same value for all of them within a frame.
    sync_->world_frame = world_frame_source_ ? world_frame_source_(scene)
                                             : env::WorldFrame{};   // no source: flat Z-up world
    sync_water_render_state_(scene);
    sync_weather_render_state_(scene);
    sync_sky_render_state_(scene, dt);
    sync_surface_state_(scene, dt);
    {
        // After the host's pre_render hook, like the water sync: the batches point into
        // the systems' buffers and go to THIS pipeline.
        render::CpuTimer t(prof, render::CpuScope::DynamicMeshes);
        sync_particle_render_state_(scene);
    }
    sync_ui_scene_blur_(scene);
    // Last thing before the draw, because everything above may still move the scene:
    // whatever wrote a transform after update()'s TransformResolve (350) -- a late_update()
    // write, a deferred spawn flushed at the end of late_update(), a host's scene build,
    // object rebuild or posed timeline frame (the editor's Play, inspector edits, animation
    // scrubbing) -- left world matrices dirty, and render()'s gather reads the cached
    // Transform::world_matrix() from several threads at once, which cannot resolve them.
    // Resolved here, the frame draws this frame's poses.
    coopa::scene::resolve_transforms(scene);

    sync_ = prev_sync;
    active_pipeline_ = prev_pipe;
}

void Engine::sync_overlay_layers_() {
    std::vector<coopa::scene::Scene*> scenes;
    scenes.reserve(overlay_layers_.size());
    for (const OverlayLayer& l : overlay_layers_) scenes.push_back(l.scene);
    pipe_().set_overlay_layers(std::move(scenes));
}

void Engine::sync_live_profile_() {
    const bool want = debug_overlay_.full() && !profile_;
    if (want == (live_profile_ != nullptr)) return;
    if (want) {
        live_profile_ = std::make_unique<render::FrameProfile>();
        pipe_().set_profiler(live_profile_.get());
    } else {
        pipe_().set_profiler(nullptr);   // waits for the GPU, then drops its queries
        live_profile_.reset();
    }
}

void Engine::sync_particle_render_state_(coopa::scene::Scene& scene) {
    using coopa::gfx::engine::components::DirectionalLightComponent;

    sync_->particle_frame.quads.clear();
    sync_->particle_frame.meshes.clear();

    // A camera-frustum test alone drops a shadow caster the instant its OWN bounds leave the
    // frustum -- which a low sun throws tens of metres past them. Sweeping the test volume
    // along the sun's travel direction before testing (render::sweep_bounds) keeps a caster
    // whose shadow still reaches the visible floor, while a non-casting batch (`casts` below)
    // keeps the tight test: there is nothing of it left to see once it is off screen.
    //
    // The reach matches what the directional cascades themselves gather past their camera-slice
    // box (see render::dir_shadow_caster_reach(), shared with pipeline_shadows.cpp's cascade
    // fit): elevation-scaled for every fit except "clipmap", whose outer levels reach
    // kilometres and are floored by shadow_clip_caster_reach instead -- a chunk whose shadow
    // would arrive from further than that is already past its own draw distance regardless.
    const render::ToyRenderConfig& rc = pipe_().render_config();
    DirectionalLightComponent* sun = nullptr;
    for (DirectionalLightComponent* l : scene.get_components<DirectionalLightComponent>()) {
        if (l->owner && l->owner->active()) { sun = l; break; }
    }
    glm::vec3 sun_dir(0.0f);
    float shadow_reach = 0.0f;
    if (rc.shadows_enabled && sun != nullptr) {
        sun_dir = sun->direction;
        shadow_reach = rc.shadow_fit == "clipmap" ? std::max(rc.shadow_distance, rc.shadow_clip_caster_reach)
                                                  : render::dir_shadow_caster_reach(rc, sun_dir);
    }

    if (auto* sys = dynamic_cast<particles::ParticleSimulationSystem*>(scene.find_system("Particles"))) {
        using coopa::gfx::engine::components::CameraComponent;
        const CameraComponent* cam = CameraComponent::main();
        particles::ParticleView view;
        render::Frustum frustum{};
        if (cam) {
            view.camera_pos = cam->get_world_position();
            const float aspect = static_cast<float>(pipe_().render_width()) /
                                 static_cast<float>(std::max(1u, pipe_().render_height()));
            frustum = render::Frustum::from_matrix(cam->get_projection_matrix(aspect) * cam->get_view_matrix());
        }
        sys->collect_render(scene, view, [&](const glm::vec3& lo, const glm::vec3& hi, bool casts) {
            if (!cam) return true;
            render::WorldBounds b;
            b.center = 0.5f * (lo + hi);
            b.extent = 0.5f * (hi - lo);
            if (casts) b = render::sweep_bounds(b, sun_dir, shadow_reach);
            return frustum.intersects(b);
        }, sync_->particle_frame);
    }
    // Painted instances join the same mesh-batch list: one instanced, persistently-buffered
    // draw per (chunk, prototype, part). Same frustum test (widened along the sun for casters)
    // -- see toyengine/instance/instance_painter_system.h.
    if (auto* painter = instance::find_instance_painter_system(scene)) {
        using coopa::gfx::engine::components::CameraComponent;
        const CameraComponent* cam = CameraComponent::main();
        glm::vec3 camera_pos(0.0f);
        render::Frustum frustum{};
        if (cam != nullptr) {
            camera_pos = cam->get_world_position();
            const float aspect = static_cast<float>(pipe_().render_width()) /
                                 static_cast<float>(std::max(1u, pipe_().render_height()));
            frustum = render::Frustum::from_matrix(cam->get_projection_matrix(aspect) * cam->get_view_matrix());
        }
        painter->collect_render(scene, camera_pos, [&](const glm::vec3& lo, const glm::vec3& hi, bool casts) {
            if (cam == nullptr) return true;
            render::WorldBounds b;
            b.center = 0.5f * (lo + hi);
            b.extent = 0.5f * (hi - lo);
            if (casts) b = render::sweep_bounds(b, sun_dir, shadow_reach);
            return frustum.intersects(b);
        }, sync_->particle_frame);
    }
    pipe_().set_particle_state(sync_->particle_frame);
}

fkyaml::node Engine::weather_node_(const fkyaml::node& settings) {
    if (settings.is_mapping() && settings.contains("weather")) return settings.at("weather");
    return fkyaml::node();
}

fkyaml::node Engine::procgraph_node_(const fkyaml::node& settings) {
    if (settings.is_mapping() && settings.contains("procgraph")) return settings.at("procgraph");
    return fkyaml::node();
}


void Engine::WeatherRenderBase::capture(const render::ToyRenderConfig& c) {
    cloud_coverage = c.cloud_coverage;
    zenith = c.indirect.sky_zenith; horizon = c.indirect.sky_horizon; ground = c.indirect.sky_ground;
    ambient = c.indirect.ambient_intensity; sky = c.indirect.sky_intensity; exposure = c.exposure;
    fog_mode = c.fog_mode; fog_density = c.fog_density; fog_linear_start = c.fog_linear_start;
    fog_linear_end = c.fog_linear_end; fog_color = c.fog_color; fog_sky_blend = c.fog_sky_blend;
    fog_max_opacity = c.fog_max_opacity; fog_height_falloff = c.fog_height_falloff; fog_sun_amount = c.fog_sun_amount;
}

void Engine::WeatherRenderBase::restore(render::ToyRenderConfig& c) const {
    c.cloud_coverage = cloud_coverage;
    c.indirect.sky_zenith = zenith; c.indirect.sky_horizon = horizon; c.indirect.sky_ground = ground;
    c.indirect.ambient_intensity = ambient; c.indirect.sky_intensity = sky; c.exposure = exposure;
    c.fog_mode = fog_mode; c.fog_density = fog_density; c.fog_linear_start = fog_linear_start;
    c.fog_linear_end = fog_linear_end; c.fog_color = fog_color; c.fog_sky_blend = fog_sky_blend;
    c.fog_max_opacity = fog_max_opacity; c.fog_height_falloff = fog_height_falloff; c.fog_sun_amount = fog_sun_amount;
}

void Engine::sync_weather_render_state_(coopa::scene::Scene& scene) {
    weather::WeatherSystem* w = weather::find(scene);
    if (!w || !w->enabled() || !w->state().enabled) { restore_weather_atmosphere_(); return; }
    render::ToyRenderConfig& c = pipe_().render_config_mut();
    if (!sync_->weather_applied) { sync_->weather_base.capture(c); sync_->weather_applied = true; }
    const weather::Atmosphere& a = w->atmosphere();
    c.indirect.sky_zenith = a.sky_zenith;
    c.indirect.sky_horizon = a.sky_horizon;
    c.indirect.sky_ground = a.sky_ground;
    c.indirect.ambient_intensity = a.ambient_intensity;
    c.indirect.sky_intensity = a.sky_intensity;
    c.fog_mode = 1;   // exponential height fog (the condition's falloff thins it upward)
    c.fog_density = a.fog_density;
    c.fog_color = a.fog_color;
    c.fog_sky_blend = a.fog_sky_blend;
    c.fog_max_opacity = a.fog_max_opacity;
    c.fog_height_falloff = a.fog_height_falloff;
    c.fog_sun_amount = a.fog_sun_amount;
    c.exposure = sync_->weather_base.exposure * a.exposure_scale;   // scaled, not owned: the row stays editable
    c.cloud_coverage = std::clamp(w->state().cloud_cover, 0.0f, 1.0f);
}

void Engine::sync_sky_render_state_(coopa::scene::Scene& scene, float dt) {
    using coopa::gfx::engine::components::DirectionalLightComponent;
    render::ToyRenderConfig& c = pipe_().render_config_mut();
    weather::WeatherSystem* w = weather::find(scene);
    const bool physical = c.sky_model == "physical";
    const bool space    = c.sky_model == "space";
    if (w) w->set_physical_sky(physical);
    const bool weather_live = w && w->enabled() && w->state().enabled;

    // Cloud drift and evolution (either sky model). With a live weather the clouds go the
    // wind's way, and cloud_wind_speed is their speed in a 5 m/s ground wind: a calm day
    // barely moves them (a quarter), a gale races them (up to 4x -- winds aloft are stronger).
    glm::vec2 wind_dir(1.0f, 0.0f);
    float cloud_speed = c.cloud_wind_speed;
    if (weather_live) {
        const glm::vec2 wind(w->state().wind);
        const float ws = glm::length(wind);
        if (ws > 0.05f) wind_dir = wind / ws;
        cloud_speed *= std::clamp(ws / 5.0f, 0.25f, 4.0f);
    }
    sync_->cloud_offset += glm::dvec2(wind_dir) * static_cast<double>(cloud_speed * std::max(dt, 0.0f));
    // Kept for sync_cloud_state_() to publish: a layer that cannot slide (a shell about a
    // curved world's pole) needs this same wind expressed as an angular rate instead.
    sync_->cloud_wind_dir = wind_dir;
    sync_->cloud_wind_speed = cloud_speed;
    // The flat clouds' morph: a phase through the shape volume's (repeating) depth, at the
    // layer's evolve rate -- accumulated, so changing the rate never jumps the shapes.
    sync_->cloud_flat_phase = std::fmod(sync_->cloud_flat_phase + 0.0015 * std::max(c.flat_cloud_evolve, 0.0f) * std::max(dt, 0.0f), 1.0);
    sync_->sky_time += std::max(dt, 0.0f);

    render::SkyFrameState st;
    if (space) {
        // A world seen from orbit: no atmosphere to scatter through, so no transmittance LUTs,
        // no sync_->sky_atmosphere gradient, and the scene's own near-black sky_zenith/horizon/ground
        // stand as authored (restore_sky_colours_() undoes a lingering physical/weather
        // override from an earlier model switch; it is a no-op otherwise). Stars are full
        // strength regardless of the sun's elevation -- there is no daytime sky to drown them
        // out of -- and the sun/moon discs reuse the same cosine/radiance shape the physical
        // sky uses, so toy_lighting.frag's sky_physical.glsl helpers draw identically either way.
        DirectionalLightComponent* light = nullptr;
        for (DirectionalLightComponent* l : scene.get_components<DirectionalLightComponent>()) {
            if (l->owner && l->owner->active()) { light = l; break; }
        }
        glm::vec3 sun_to = glm::normalize(glm::vec3(0.4f, 0.3f, 0.85f));
        if (light && glm::length(light->direction) > 1e-6f) sun_to = -glm::normalize(light->direction);

        // Nothing here drives the sky gradient: a project whose world has an atmosphere does
        // that from its sky hook, through drive_sky_gradient(). restore_sky_colours_() undoes a
        // lingering physical/weather override from an earlier model switch, and is otherwise a
        // no-op -- see drive_sky_gradient()'s own bookkeeping.
        restore_sky_colours_();
        st.active             = true;
        st.sun_to             = sun_to;
        st.moon_to            = -sun_to;
        st.sky_illuminance    = 1.0f;
        st.moon_ratio         = k_moon_ratio;
        st.sun_disc_radiance  = c.sun_disc_size > 0.0f ? 40.0f : 0.0f;
        st.moon_disc_radiance = 0.0f; // no atmosphere to scatter earthlight/moonlight through
        st.sun_disc_cos       = std::cos(glm::radians(std::max(c.sun_disc_size, 0.0f) * 0.5f));
        st.moon_disc_cos      = std::cos(glm::radians(std::max(c.moon_disc_size, 0.0f) * 0.5f));
        st.star_visibility    = c.sky_stars ? 1.0f : 0.0f;
        // The moon. A world lit by one sun has a hemisphere facing away from it that nothing
        // else lights: the clouds' sun term is gated off past the terminator and a space sky's
        // authored sky_zenith family is near-black, so the dark side comes out a void with the
        // cloud deck still in it, unlit, occluding the stars at the limb. This is the fill for
        // it, and 0 (the default) leaves that night side black.
        //
        // night_floor is the slot because it already means "the night sky is not pure black"
        // and already reaches every shader through LightUBO::sky_extra.z. The DIRECTION is not
        // sent at all: the moon sits opposite the sun, so in world space it is the sun's own
        // travel direction, which the lighting pass already has as dir_direction.
        st.night_floor        = 0.0f;   // a project's sky hook raises this where its world has a moon
        st.time               = std::fmod(sync_->sky_time, 3600.0f);
        if (sky_state_hook_) sky_state_hook_(scene, sync_->world_frame, dt, st);
        pipe_().set_sky_state(st);
        sync_cloud_state_(scene, nullptr, dt);
        return;
    }
    if (!physical) {
        restore_sky_colours_();
        pipe_().set_sky_state(st);
        sync_cloud_state_(scene, nullptr, dt);
        return;
    }
    if (weather_live && sync_->sky_applied) {
        // The weather started over our colours and captured them as "the config's": hand it
        // the real ones, and let its base own them from here on.
        sync_->weather_base.zenith = sync_->sky_base[0]; sync_->weather_base.horizon = sync_->sky_base[1]; sync_->weather_base.ground = sync_->sky_base[2];
        sync_->sky_applied = false;
    } else if (!weather_live && !sync_->sky_applied) {
        sync_->sky_base = {c.indirect.sky_zenith, c.indirect.sky_horizon, c.indirect.sky_ground};
        sync_->sky_applied = true;
    }

    // The scene's sun: the same light the renderer picks (the first active one).
    DirectionalLightComponent* light = nullptr;
    for (DirectionalLightComponent* l : scene.get_components<DirectionalLightComponent>()) {
        if (l->owner && l->owner->active()) { light = l; break; }
    }
    glm::vec3 sun_to = glm::normalize(glm::vec3(0.4f, 0.3f, 0.85f));
    if (weather_live) sun_to = w->state().sun_direction;
    else if (light && glm::length(light->direction) > 1e-6f) sun_to = -glm::normalize(light->direction);
    const float coverage = std::clamp(c.cloud_coverage, 0.0f, 1.0f);
    // Sun illuminance the sky is scaled by: the clear-sky sun (the weather's, else the light's own).
    const float sun_ref = weather_live ? w->settings().sun_intensity : (light ? std::max(light->intensity, 0.0f) : 1.2f);

    sync_->sky_atmosphere.set_media(render::SkyAtmosphereMedia::earth(c.atmosphere_density, c.ozone));
    glm::vec3 cam_pos(0.0f);
    if (auto* cam = coopa::gfx::engine::components::CameraComponent::main()) cam_pos = cam->get_world_position();
    const float view_r = sync_->sky_atmosphere.view_radius(cam_pos.z);
    const float K = k_sky_gain * sun_ref;
    const weather::SkyGradient g = sync_->sky_atmosphere.gradient(sun_to, k_moon_ratio, view_r);
    const glm::vec3 floor_col = glm::vec3(0.55f, 0.75f, 1.3f) * 1e-3f * K * 0.3f;
    glm::vec3 zenith = g.zenith * K + floor_col, horizon = g.horizon * K + floor_col, ground = g.ground * K + floor_col * 0.5f;
    if (c.clouds && coverage > 0.0f) {
        // Cloud cover greys the dome toward the overcast's flat light, a little darker.
        auto overcast = [&](glm::vec3 col) {
            const float lum = glm::dot(col, glm::vec3(0.2126f, 0.7152f, 0.0722f));
            return glm::mix(col, glm::vec3(lum * (1.0f - 0.45f * coverage)), coverage * 0.85f);
        };
        const glm::vec3 mean = (zenith + horizon) * 0.5f;
        zenith = overcast(glm::mix(zenith, mean, coverage * 0.6f));
        horizon = overcast(glm::mix(horizon, mean, coverage * 0.6f));
        ground = overcast(ground);
    }
    c.indirect.sky_zenith = zenith;
    c.indirect.sky_horizon = horizon;
    c.indirect.sky_ground = ground;

    // The light's colour through the air: transmittance toward it, relative to straight up
    // (so a high sun stays as authored and a low one reddens and fades).
    const glm::vec3 light_to = light && glm::length(light->direction) > 1e-6f ? -glm::normalize(light->direction) : sun_to;
    const glm::vec3 t_up = glm::max(sync_->sky_atmosphere.transmittance(view_r, 1.0f), glm::vec3(1e-4f));
    glm::vec3 tint = sync_->sky_atmosphere.transmittance_toward(view_r, light_to) / t_up;
    // Without shadows, the cover dims the sun uniformly (the weather's condition dims its own).
    if (c.clouds && !c.cloud_shadows && !weather_live) tint *= glm::mix(1.0f, 0.3f, coverage * coverage);
    st.light_tint = glm::min(tint, glm::vec3(1.0f));

    st.active = true;
    st.media = sync_->sky_atmosphere.media();
    st.sun_to = sun_to;
    st.moon_to = -sun_to;
    st.sky_illuminance = K;
    st.moon_ratio = k_moon_ratio;
    st.sun_disc_radiance = c.sun_disc_size > 0.0f ? K * 40.0f : 0.0f;
    st.moon_disc_radiance = c.moon_disc_size > 0.0f ? K * k_moon_ratio * 60.0f : 0.0f;
    st.sun_disc_cos = std::cos(glm::radians(std::max(c.sun_disc_size, 0.0f) * 0.5f));
    st.moon_disc_cos = std::cos(glm::radians(std::max(c.moon_disc_size, 0.0f) * 0.5f));
    const float dark = std::clamp((-0.02f - sun_to.z) / 0.16f, 0.0f, 1.0f);
    st.star_visibility = c.sky_stars ? dark * dark * (3.0f - 2.0f * dark) * (c.clouds ? 1.0f - 0.5f * coverage : 1.0f) : 0.0f;
    st.night_floor = K * 0.3f;

    st.time = std::fmod(sync_->sky_time, 3600.0f);
    // The hook runs BEFORE the state reaches the pipeline, so what it writes is what renders --
    // the same order as the space branch above.
    if (sky_state_hook_) sky_state_hook_(scene, sync_->world_frame, dt, st);
    pipe_().set_sky_state(st);
    sync_cloud_state_(scene, &st, dt);
}

void Engine::drive_sky_gradient(float blend, const glm::vec3& colour) {
    if (blend <= 1e-3f) { restore_sky_colours_(); return; }
    render::ToyRenderConfig& rc = pipe_().render_config_mut();
    // Remember what the config authored, once, so restore_sky_colours_() can put it back.
    if (!sync_->sky_applied) {
        sync_->sky_base = {rc.indirect.sky_zenith, rc.indirect.sky_horizon, rc.indirect.sky_ground};
        sync_->sky_applied = true;
    }
    // Only a slight lift toward white for horizon and ground. These three colours feed the sky
    // backdrop and both indirect terms, and those do NOT agree on where the zenith is: the
    // backdrop's view ray and indirect diffuse are each oriented by the world frame (the ray is
    // pre-multiplied in pipeline_record.cpp, the diffuse hemisphere by gfx_world_up() in
    // toy_lighting.frag), while indirect SPECULAR is keyed to world +Z with no frame to orient
    // by. So on a world whose up is not +Z the specular term draws most of its sky from the
    // horizon band, and leaning harder on white there is what washes the sky out.
    const glm::vec3 pale = glm::mix(colour, glm::vec3(1.0f), 0.12f);
    const float t = std::clamp(blend, 0.0f, 1.0f);
    rc.indirect.sky_zenith  = glm::mix(sync_->sky_base[0], colour, t);
    rc.indirect.sky_horizon = glm::mix(sync_->sky_base[1], pale, t);
    rc.indirect.sky_ground  = glm::mix(sync_->sky_base[2], pale, t);
}

void Engine::update_sky_body_atlas(const void* rgba8, std::uint32_t x, std::uint32_t y,
                                   std::uint32_t w, std::uint32_t h) {
    pipe_().update_sky_body_atlas(rgba8, x, y, w, h);
}

void Engine::sync_cloud_state_(coopa::scene::Scene& scene, const render::SkyFrameState* sky,
                              float dt) {
    using coopa::gfx::engine::components::DirectionalLightComponent;
    const render::ToyRenderConfig& c = pipe_().render_config();
    render::CloudFrameState cs;
    cs.active = c.clouds;
    cs.type = c.cloud_type == "flat" ? render::CloudType::Flat : render::CloudType::Volumetric;
    cs.coverage = std::clamp(c.cloud_coverage, 0.0f, 1.0f);
    cs.altitude = c.cloud_altitude;
    cs.thickness = std::max(c.cloud_thickness, 0.1f);
    cs.density = std::max(c.cloud_density, 0.0f);
    cs.scale = std::clamp(c.cloud_scale, 1e-4f, 100.0f);
    cs.offset = sync_->cloud_offset;
    cs.wind_dir = sync_->cloud_wind_dir;
    cs.wind_speed = sync_->cloud_wind_speed;
    cs.time = std::fmod(sync_->sky_time, 3600.0f);
    cs.shadows = c.cloud_shadows;
    cs.albedo = glm::max(c.cloud_albedo, glm::vec3(0.0f));
    cs.albedo_deep = glm::max(c.cloud_albedo_deep, glm::vec3(0.0f));
    cs.deep_onset = std::max(c.cloud_deep_onset, 0.0f);
    cs.weather_seed = static_cast<std::uint32_t>(std::max(c.cloud_seed, 0));
    cs.bands = glm::vec4(std::max(c.cloud_bands, 0.0f), std::clamp(c.cloud_band_contrast, 0.0f, 1.0f),
                         std::max(c.cloud_band_sharpness, 0.05f),
                         std::clamp(c.cloud_jet_shear, -1.0f, 1.0f));
    cs.world_frame = sync_->world_frame;
    // The rigid-rotation terms and the ambient fills are a curved world's alone: the cloud
    // hook below is what sets them, and a flat world leaves them at rest.
    // A project that models a world shape the engine does not finishes the layer here -- early
    // enough that the camera fade below reads the deck it actually wrote. See
    // Engine::set_cloud_state_hook().
    cs.shadow_strength = std::clamp(c.cloud_shadow_strength, 0.0f, 1.0f);
    cs.shadow_distance = std::max(c.cloud_shadow_distance, 1.0f);
    if (cloud_state_hook_) cloud_state_hook_(scene, sync_->world_frame, dt, cs);
    cs.flat_size = std::max(c.flat_cloud_size, 0.5f);
    cs.flat_opacity = std::clamp(c.flat_cloud_opacity, 0.0f, 1.0f);
    cs.flat_light_bands = std::max(c.flat_cloud_light_bands, 0.0f);
    cs.flat_outline = std::clamp(c.flat_cloud_outline, 0.0f, 1.0f);
    cs.flat_turbulence = std::clamp(c.flat_cloud_turbulence, 0.0f, 4.0f);
    cs.flat_evolve = std::max(c.flat_cloud_evolve, 0.0f);
    cs.flat_phase = static_cast<float>(sync_->cloud_flat_phase);

    glm::vec3 cam_pos(0.0f);
    if (auto* cam = coopa::gfx::engine::components::CameraComponent::main()) cam_pos = cam->get_world_position();
    if (c.cloud_camera_fade) {
        // Altitude above the deck's top. On a flat world altitude_at() IS cam_pos.z, so this
        // is the same expression it always was; on a curved one it is the radial height.
        const float above = sync_->world_frame.altitude_at(cam_pos) - (cs.altitude + cs.thickness);
        const float end = std::max(c.cloud_fade_end, c.cloud_fade_start + 0.01f);
        const float f = std::clamp((above - c.cloud_fade_start) / (end - c.cloud_fade_start), 0.0f, 1.0f);
        cs.fade = f * f * (3.0f - 2.0f * f);
    }

    if (sky) {
        // Clouds are lit by the sun until it is well below the horizon, then by the moon.
        const float K = sky->sky_illuminance;
        const glm::vec3 sun_to = sky->sun_to;
        cs.atmosphere_lut = true;
        if (sun_to.z > -0.12f) {
            cs.light_to = sun_to;
            // A little softer while the sun is low, so a sunset's lit cloud deck does not drive
            // the exposure meter so hard that the ground (lit at a grazing angle) goes black.
            const float low = std::clamp(sun_to.z / 0.3f, 0.0f, 1.0f);
            cs.light_color = glm::vec3(K * (0.6f + 0.4f * low));
        } else {
            cs.light_to = -sun_to;
            cs.light_color = glm::vec3(0.75f, 0.85f, 1.0f) * K * k_moon_ratio * 0.5f;
        }
    } else {
        // The gradient sky: the scene's light (the one the renderer picks -- the first active)
        // as it lights every surface, with no sky gain: the clouds then sit against the
        // gradient's own colours about as a white surface would, instead of the physical
        // sky's brighter-than-life dome.
        DirectionalLightComponent* light = nullptr;
        for (DirectionalLightComponent* l : scene.get_components<DirectionalLightComponent>()) {
            if (l->owner && l->owner->active()) { light = l; break; }
        }
        if (light && glm::length(light->direction) > 1e-6f) {
            cs.light_to = -glm::normalize(light->direction);
            cs.light_color = light->color * std::max(light->intensity, 0.0f);
        } else {
            cs.light_to = glm::normalize(glm::vec3(0.4f, 0.3f, 0.85f));
            cs.light_color = glm::vec3(0.0f);
        }
    }
    pipe_().set_cloud_state(cs);
}

void Engine::sync_surface_state_(coopa::scene::Scene& scene, float dt) {
    render::SurfaceFrameState st;
    const render::ToyRenderConfig& c = pipe_().render_config();
    weather::WeatherSystem* w = weather::find(scene);
    const bool live = w && w->enabled() && w->state().enabled;
    if (live) {
        const weather::WeatherState& ws = w->state();
        st.snow_cover = ws.snow_cover;
        st.snow_depth = w->settings().snow_max_depth;
        st.snow_patch_hard = w->settings().snow_patch_hard;
        st.snow_patch_size = w->settings().snow_patch_size;
        st.wetness = ws.wetness;
        st.rain = weather::WeatherSystem::snows(ws.precipitation, ws.temperature) ? 0.0f : ws.precipitation;
        st.wind = ws.wind;
        st.wind_gust = ws.wind_gust;
        st.wind_time = ws.wind_time;
        if (const auto& field = w->ground_probe().field()) {
            // Aliasing pointer: the heights live as long as the field the renderer holds.
            // The sky layer (moving bodies looked through) where the probe made one.
            st.occl_heights = std::shared_ptr<const std::vector<float>>(
                field, field->sky_heights.size() == field->heights.size() ? &field->sky_heights : &field->heights);
            st.occl_origin = field->origin;
            st.occl_cell = field->cell;
            st.occl_nx = field->nx;
            st.occl_ny = field->ny;
            st.occl_fallback = field->fallback;
        }
    }
    if (c.snow_cover_override >= 0.0f) st.snow_cover = std::min(c.snow_cover_override, 1.0f);
    if (const world::SnowSystem* snow = world::find_snow(scene); snow && st.snow_cover > 0.0f) {
        const world::SnowField& f = snow->field();
        if (f.focused()) {
            st.trench_words = f.words().data();
            st.trench_n = f.n();
            st.trench_cell = f.cell();
            st.trench_window = f.window();
            st.trench_scale = f.scale();
            st.trench_version = f.version();
        }
    }
    // Heightmap terrains: their slots' numbers and textures (G-buffer set 3).
    if (const world::HeightmapTerrainSystem* hts = world::find_heightmap_terrain_system(scene)) {
        st.terrains = hts->frame_bindings();
    }
    // Local environmental influences -- the only part of the field the GPU fold can use.
    if (const env::EnvSystem* e = env::find_env(scene)) st.env = e->field();

    if (sync_->world_frame.radius > 0.0f) {
        st.world_frame = glm::vec4(sync_->world_frame.centre, sync_->world_frame.radius);
    }
    if (surface_state_hook_) surface_state_hook_(scene, sync_->world_frame, dt, st);
    pipe_().set_surface_state(std::move(st));
}

void Engine::restore_sky_colours_() {
    if (!sync_->sky_applied) return;
    render::ToyRenderConfig& c = pipe_().render_config_mut();
    c.indirect.sky_zenith = sync_->sky_base[0]; c.indirect.sky_horizon = sync_->sky_base[1]; c.indirect.sky_ground = sync_->sky_base[2];
    sync_->sky_applied = false;
}

void Engine::restore_weather_atmosphere_() {
    if (!sync_->weather_applied) return;
    sync_->weather_base.restore(pipe_().render_config_mut());
    sync_->weather_applied = false;
}

water::WaterSettings Engine::water_settings_for_(const render::ToyRenderConfig& rc) {
    water::WaterSettings settings;
    switch (rc.water_quality) {
        case render::RenderQuality::Low:    settings = water::WaterSettings::from_quality(water::WaterQuality::Low); break;
        case render::RenderQuality::Medium: settings = water::WaterSettings::from_quality(water::WaterQuality::Medium); break;
        case render::RenderQuality::Ultra:  settings = water::WaterSettings::from_quality(water::WaterQuality::Ultra); break;
        case render::RenderQuality::High:   settings = water::WaterSettings::from_quality(water::WaterQuality::High); break;
    }
    // defaults < preset < explicit key, same rule as every *_quality tier.
    if (rc.water_detail_distance > 0.0f) settings.detail_distance = rc.water_detail_distance;
    return settings;
}

void Engine::sync_water_render_state_(coopa::scene::Scene& scene) {
    render::WaterFrameState state;
    auto* water = dynamic_cast<water::WaterSystem*>(scene.find_system("Water"));
    if (water) {
        // water_quality (and the detail-distance override riding on it) is live: a change
        // reaches the system for its next update.
        const water::WaterSettings wanted = water_settings_for_(pipe_().render_config());
        if (water->settings().quality != wanted.quality || water->settings().detail_distance != wanted.detail_distance) {
            water->set_settings(wanted);
        }
        const water::WaterSettings& ws = water->settings();
        state.ripple_layers   = ws.ripple_layers;
        state.detail_distance = ws.detail_distance;
        state.ripple_range    = ws.ripple_range;

        // Hooks between Scene::update() and here (the editor applying its edits) may have
        // destroyed or rebuilt water objects since the system cached its list.
        water->refresh_bodies(scene);
        const float now = water->time();
        state.time = water->render_time();
        auto* cam = coopa::gfx::engine::components::CameraComponent::main();
        const bool has_eye = cam && cam->owner;
        const glm::vec3 eye = has_eye ? glm::vec3(cam->owner->get_transform()->transform().get_world_matrix()[3])
                                      : glm::vec3(0.0f);
        // Rings within the draw range, nearest first, at most the tier's cap -- then handed
        // over oldest first, the order the pipeline expects.
        std::vector<std::pair<float, std::size_t>> near;
        near.reserve(water->ripples().size());
        for (std::size_t i = 0; i < water->ripples().size(); ++i) {
            const float d = has_eye ? glm::distance(glm::vec2(eye), water->ripples()[i].position) : 0.0f;
            if (d <= ws.ripple_range) near.push_back({d, i});
        }
        if (near.size() > ws.max_ripples) {
            std::partial_sort(near.begin(), near.begin() + static_cast<std::ptrdiff_t>(ws.max_ripples), near.end());
            near.resize(ws.max_ripples);
        }
        std::sort(near.begin(), near.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
        state.ripples.reserve(near.size());
        for (const auto& [d, i] : near) {
            const auto& r = water->ripples()[i];
            state.ripples.push_back({r.position, now - r.birth, r.strength, r.radius});
        }
        if (has_eye) {
            const water::WaterSystem::UnderwaterInfo info = water->underwater_at(eye);
            // Also just ABOVE the surface (within half a metre): the bottom of the near plane
            // can already be under water, and the pass decides per pixel which side it is on
            // -- that is what splits the image at the waterline.
            const bool near_surface = info.body && info.depth > -0.5f && info.depth <= 0.0f;
            if ((info.underwater || near_surface) && info.body) {
                state.underwater    = true;
                state.surface_level = info.surface_height;
                state.surface_up    = info.up;
                state.fog_color     = info.body->underwater_color;
                state.visibility    = info.body->underwater_visibility;
                state.absorption    = info.body->underwater_absorption;
                state.caustics      = info.body->caustics;
            }
        }
    }
    pipe_().set_water_state(std::move(state));

    // A curved world gives the sky and fog a frame to be evaluated in; Engine re-asked for it
    // for this frame before the syncs ran, so the renderer gets the same centre and radius the
    // weather and the surface state did. nullopt keeps the pipeline's `if (sync_->world_frame)` idiom.
    pipe_().set_world_frame(sync_->world_frame.curved() ? std::optional<render::WorldFrameState>(sync_->world_frame)
                                                : std::nullopt);
}
} // namespace core
} // namespace toy
