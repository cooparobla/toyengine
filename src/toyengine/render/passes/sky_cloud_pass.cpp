#include <toyengine/render/passes/sky_cloud_pass.h>

#include <gfxcoopa/command/command_buffer.h>
#include <gfxcoopa/core/device.h>
#include <gfxcoopa/engine/util/sampler.h>
#include <gfxcoopa/memory/allocator.h>
#include <gfxcoopa/memory/buffer.h>
#include <gfxcoopa/pipeline/compute_pipeline.h>
#include <gfxcoopa/pipeline/descriptor.h>
#include <gfxcoopa/types/texture_view.h>

namespace toy {
namespace render {
namespace passes {

namespace {

/**
 * @brief The sampler the cloud noise is read through: trilinear across a full mip chain, with
 *        tiling addressing so the field repeats seamlessly in every direction.
 */
coopa::gfx::SamplerDesc noise_sampler_desc() {
    coopa::gfx::SamplerDesc d;
    d.min = coopa::gfx::Filter::Linear;
    d.mag = coopa::gfx::Filter::Linear;
    d.mipmap = coopa::gfx::MipmapMode::Linear;
    d.address = coopa::gfx::AddressMode::Repeat;
    d.mipmapped = true;
    return d;
}

} // namespace

SkyCloudPass::SkyCloudPass(coopa::gfx::core::Device& device, coopa::gfx::memory::Allocator& allocator,
             uint32_t render_width, uint32_t render_height, uint32_t frames_in_flight,
             const coopa::gfx::pipeline::DescriptorSetLayout& camera_layout,
             const coopa::gfx::pipeline::DescriptorSetLayout& light_layout,
             const std::string& vert_spv, const std::string& clouds_spv, const std::string& resolve_spv,
             const std::string& copy_spv, const std::string& weather_spv, const std::string& shape_spv,
             const std::string& detail_spv, const std::string& mip2d_spv, const std::string& mip3d_spv)
    : frames_(std::max(frames_in_flight, 1u)),
      linear_(coopa::gfx::engine::util::Sampler::linear(device)),
      nearest_(coopa::gfx::engine::util::Sampler::nearest(device)),
      noise_sampler_(device, noise_sampler_desc(), 16.0f),
      gens_(device, mip2d_spv, mip3d_spv),
      weather_gen_(device, weather_spv, {&gens_.gen_layout()}, {{coopa::gfx::ShaderStage::Compute, 0, 8}}),
      shape_gen_(device, shape_spv, {&gens_.gen_layout()}, {{coopa::gfx::ShaderStage::Compute, 0, 8}}),
      detail_gen_(device, detail_spv, {&gens_.gen_layout()}, {{coopa::gfx::ShaderStage::Compute, 0, 8}}),
      weather_(device, allocator, gens_, kWeatherSize, false),
      shape_(device, allocator, gens_, kShapeSize, true),
      detail_(device, allocator, gens_, kDetailSize, true),
      trace_(device, allocator, half_(half_(render_width)), half_(half_(render_height)),
             coopa::gfx::Format::RGBA32_Sfloat, coopa::gfx::engine::targets::kColorOnly),
      output_(device, allocator, half_(render_width), half_(render_height), coopa::gfx::Format::RGBA32_Sfloat,
              coopa::gfx::engine::targets::kColorOnly),
      history_(device, allocator, half_(render_width), half_(render_height), coopa::gfx::Format::RGBA32_Sfloat,
               coopa::gfx::engine::targets::kColorOnly),
      trace_stage_(device, trace_.render_pass_object(), describe_trace_(vert_spv, clouds_spv, camera_layout, light_layout, frames_)),
      resolve_stage_(device, output_.render_pass_object(), describe_resolve_(vert_spv, resolve_spv, frames_)),
      copy_stage_(device, history_.render_pass_object(), describe_copy_(vert_spv, copy_spv)) {
    for (uint32_t i = 0; i < frames_; ++i) {
        ubos_.push_back(std::make_unique<coopa::gfx::memory::Buffer>(
            coopa::gfx::memory::Buffer::uniform(device, allocator, sizeof(FrameData))));
    }
}

void SkyCloudPass::set_inputs(coopa::gfx::TextureView transmittance, coopa::gfx::TextureView g_normal,
                coopa::gfx::TextureView g_position) {
    for (uint32_t i = 0; i < frames_; ++i) {
        auto& t = trace_stage_.set(0, i);
        t.bind_image(0, transmittance, linear_);
        t.bind_image(1, weather_.view(), noise_sampler_);
        t.bind_image(2, g_normal, nearest_);
        t.bind_image(3, shape_.view(), noise_sampler_);
        t.bind_image(4, detail_.view(), noise_sampler_);
        t.bind_buffer(5, *ubos_[i]);
        t.bind_image(6, g_position, nearest_);
        auto& r = resolve_stage_.set(0, i);
        r.bind_image(0, trace_.color_view_typed(), nearest_);
        r.bind_image(1, history_.color_view_typed(), nearest_);
        r.bind_image(2, g_normal, nearest_);
        r.bind_buffer(3, *ubos_[i]);
    }
    copy_stage_.set(0).bind_image(0, output_.color_view_typed(), nearest_);
}

void SkyCloudPass::ensure_noise(coopa::gfx::command::CommandBuffer& cmd, std::uint32_t weather_seed) {
    if (noise_ready_) {
        if (weather_seed == weather_seed_) return;
        // A re-roll, not a rebuild: only the map that PLACES clouds is seeded.
        weather_.generate(cmd, weather_gen_, gens_, weather_seed);
        weather_seed_ = weather_seed;
        return;
    }
    weather_.generate(cmd, weather_gen_, gens_, weather_seed);
    shape_.generate(cmd, shape_gen_, gens_);
    detail_.generate(cmd, detail_gen_, gens_);
    weather_seed_ = weather_seed;
    noise_ready_ = true;
}

void SkyCloudPass::initialize(coopa::gfx::command::CommandBuffer& cmd) {
    if (initialized_) return;
    const coopa::gfx::ClearColor clear{0.0f, 0.0f, 0.0f, -1.0f};
    trace_.begin(cmd, clear);
    trace_.end(cmd);
    output_.begin(cmd, clear);
    output_.end(cmd);
    history_.begin(cmd, clear);
    history_.end(cmd);
    initialized_ = true;
}

uint32_t SkyCloudPass::scaled_extent(uint32_t full, float scale) {
    return std::clamp(static_cast<uint32_t>(std::floor(static_cast<float>(full) * scale + 0.5f)), 1u, full);
}

void SkyCloudPass::execute(coopa::gfx::command::CommandBuffer& cmd, uint32_t frame_slot,
             const coopa::gfx::pipeline::DescriptorSet& camera_set,
             const coopa::gfx::pipeline::DescriptorSet& light_set, const Params& p, float scale,
             bool trace) {
    const bool reseeded = noise_ready_ && p.weather_seed != weather_seed_;
    ensure_noise(cmd, p.weather_seed);
    const uint32_t slot = frame_slot % frames_;
    const uint32_t rw = scaled_extent(output_.width(), scale), rh = scaled_extent(output_.height(), scale);
    // The traced pixel of each 2x2 block, cycling in an order that spreads consecutive
    // frames' samples apart (a 2x2 Bayer matrix).
    static constexpr int kOrder[4][2] = {{0, 0}, {1, 1}, {1, 0}, {0, 1}};
    const int* o = kOrder[p.frame & 3u];

    FrameData d;
    d.inv_view_proj = glm::inverse(p.view_proj);
    d.prev_view_proj = p.prev_view_proj;
    const float cs = std::max(p.scale, 1e-4f);
    d.slab = glm::vec4(p.slab.x / cs, p.slab.y / cs, p.slab.z, p.slab.w);
    d.wind = glm::vec4(p.wind_offset, p.time, static_cast<float>(p.frame & 0xFFFFu));
    d.light_dir = glm::vec4(p.light_dir, static_cast<float>(p.view_steps));
    d.light_color = glm::vec4(p.light_color, static_cast<float>(p.shadow_steps));
    d.trace = glm::vec4(static_cast<float>(o[0]), static_cast<float>(o[1]), static_cast<float>(rw), static_cast<float>(rh));
    // A region pixel's angular size: the vertical field of view over the region's rows.
    const float pix_angle = 2.0f / (std::max(p.proj_y, 1e-3f) * static_cast<float>(rh));
    // A RE-ROLLED WEATHER MAP IS A CUT. Every cloud in the sky has just moved somewhere else,
    // and reprojecting a history of the old pattern onto the new one smears one into the other
    // for as long as the blend takes to decay.
    const bool valid = p.history_valid && !reseeded && last_extent_ == glm::uvec2(rw, rh);
    d.history = glm::vec4(p.drift, valid ? 1.0f : 0.0f, pix_angle);
    d.camera = glm::vec4(p.camera_pos, p.light_change);
    d.look = glm::vec4(cs, std::clamp(p.fade, 0.0f, 1.0f), p.atmosphere_lut ? 1.0f : 0.0f, p.spin_delta);
    // The world frame's centre is CAMERA-RELATIVE (world metres), matching the matrices in
    // Params -- the shaders' ray origin is the origin. The radius stays absolute; the shaders
    // divide both by the scale themselves. A flat frame leaves this zero, which is the shaders'
    // "pin a fake sphere under the camera" path -- the flat world's arithmetic, untouched.
    d.world_frame = p.world_frame.curved()
        ? glm::vec4(glm::vec3(glm::dvec3(p.world_frame.centre) - glm::dvec3(p.camera_pos)),
                    p.world_frame.radius)
        : glm::vec4(0.0f);
    d.spin = glm::vec4(glm::normalize(p.spin_axis), p.spin_angle);
    // The camera's translation per (60 Hz-normalised) frame, in world metres. The resolve
    // derives a parallax rate from it at each pixel's OWN cloud distance -- the same distance
    // its reprojection travels -- so clouds close overhead re-render under a moving camera
    // while the same layer out near the horizon, several times farther away, keeps its
    // temporal smoothing.
    d.day_fill = glm::vec4(p.day_fill, p.cam_delta);
    d.night_fill = glm::vec4(p.night_fill, 0.0f);
    d.albedo = glm::vec4(p.albedo, std::max(p.deep_onset, 0.0f));
    d.albedo_deep = glm::vec4(p.albedo_deep, 0.0f);
    d.bands = p.bands;
    const int storms = std::clamp(p.storm_count, 0, static_cast<int>(kMaxStorms));
    // The first storm with three sides or more is drawn as that polygon; the rest stay round.
    int polygon = -1;
    for (int i = 0; i < storms && polygon < 0; ++i) {
        if (p.storm_sides[static_cast<std::size_t>(i)] >= 3) polygon = i;
    }
    d.storms = glm::vec4(static_cast<float>(storms), static_cast<float>(polygon + 1),
                         polygon >= 0 ? static_cast<float>(p.storm_sides[static_cast<std::size_t>(polygon)]) : 0.0f, 0.0f);
    for (int i = 0; i < static_cast<int>(kMaxStorms); ++i) {
        d.storm[i] = i < storms ? p.storm[static_cast<std::size_t>(i)] : glm::vec4(0.0f);
        d.storm_spin[i] = i < storms ? p.storm_spin[static_cast<std::size_t>(i)] : glm::vec4(0.0f);
    }
    for (int r = 0; r < 3; ++r) {
        d.field_frame[r] = glm::vec4(p.field_frame[0][r], p.field_frame[1][r], p.field_frame[2][r], 0.0f);
    }
    d.cover_info = glm::vec4(p.cover_grid_live ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
    if (p.cover_grid_live) {
        for (int r = 0; r < 3; ++r) {
            d.cover_frame[r] = glm::vec4(p.cover_frame[0][r], p.cover_frame[1][r], p.cover_frame[2][r], 0.0f);
        }
        for (uint32_t i = 0; i < kCoverGridVec4s; ++i) {
            d.cover_grid[i] = glm::vec4(p.cover_grid[4 * i], p.cover_grid[4 * i + 1], p.cover_grid[4 * i + 2], p.cover_grid[4 * i + 3]);
        }
    }
    ubos_[slot]->upload(&d, sizeof(d));
    if (!trace) { last_extent_ = glm::uvec2(0u); return; }
    last_extent_ = glm::uvec2(rw, rh);

    trace_.begin(cmd);
    trace_stage_.bind(cmd, (rw + 1) / 2, (rh + 1) / 2, slot);
    cmd.bind_descriptor_set(camera_set, 0);
    cmd.bind_descriptor_set(light_set, 1);
    trace_stage_.draw(cmd);
    trace_.end(cmd);

    output_.begin(cmd);
    resolve_stage_.bind(cmd, rw, rh, slot);
    resolve_stage_.draw(cmd);
    output_.end(cmd);

    history_.begin(cmd);
    copy_stage_.bind(cmd, rw, rh);
    copy_stage_.draw(cmd);
    history_.end(cmd);
}

coopa::gfx::engine::passes::FullscreenStageDesc SkyCloudPass::describe_trace_(
        const std::string& vert_spv, const std::string& frag_spv,
        const coopa::gfx::pipeline::DescriptorSetLayout& camera_layout,
        const coopa::gfx::pipeline::DescriptorSetLayout& light_layout, uint32_t frames) {
    using coopa::gfx::DescriptorType;
    using coopa::gfx::ShaderStage;
    coopa::gfx::engine::passes::FullscreenStageDesc d;
    d.vert_spv = vert_spv;
    d.frag_spv = frag_spv;
    d.leading_layouts = {&camera_layout, &light_layout};
    d.owned_sets = {
        {{0, DescriptorType::CombinedImageSampler, ShaderStage::Fragment, 1},
         {1, DescriptorType::CombinedImageSampler, ShaderStage::Fragment, 1},
         {2, DescriptorType::CombinedImageSampler, ShaderStage::Fragment, 1},
         {3, DescriptorType::CombinedImageSampler, ShaderStage::Fragment, 1},
         {4, DescriptorType::CombinedImageSampler, ShaderStage::Fragment, 1},
         {5, DescriptorType::UniformBuffer, ShaderStage::Fragment, 1},
         {6, DescriptorType::CombinedImageSampler, ShaderStage::Fragment, 1}},
    };
    d.instances = frames;
    return d;
}

coopa::gfx::engine::passes::FullscreenStageDesc SkyCloudPass::describe_resolve_(
        const std::string& vert_spv, const std::string& frag_spv, uint32_t frames) {
    using coopa::gfx::DescriptorType;
    using coopa::gfx::ShaderStage;
    coopa::gfx::engine::passes::FullscreenStageDesc d;
    d.vert_spv = vert_spv;
    d.frag_spv = frag_spv;
    d.owned_sets = {
        {{0, DescriptorType::CombinedImageSampler, ShaderStage::Fragment, 1},
         {1, DescriptorType::CombinedImageSampler, ShaderStage::Fragment, 1},
         {2, DescriptorType::CombinedImageSampler, ShaderStage::Fragment, 1},
         {3, DescriptorType::UniformBuffer, ShaderStage::Fragment, 1}},
    };
    d.instances = frames;
    return d;
}

coopa::gfx::engine::passes::FullscreenStageDesc SkyCloudPass::describe_copy_(const std::string& vert_spv,
                                                                      const std::string& frag_spv) {
    using coopa::gfx::DescriptorType;
    using coopa::gfx::ShaderStage;
    coopa::gfx::engine::passes::FullscreenStageDesc d;
    d.vert_spv = vert_spv;
    d.frag_spv = frag_spv;
    d.owned_sets = {{{0, DescriptorType::CombinedImageSampler, ShaderStage::Fragment, 1}}};
    return d;
}

} // namespace passes
} // namespace render
} // namespace toy
