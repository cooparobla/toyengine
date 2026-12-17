/**
 * @file toy_render_config.h
 * @brief Tunable parameters for the toyengine render pipeline (ToyRenderPipeline).
 */

#ifndef TOYENGINE_RENDER_TOY_RENDER_CONFIG_H
#define TOYENGINE_RENDER_TOY_RENDER_CONFIG_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>

#include <glm/glm.hpp>

#include <gfxcoopa/pipeline/shader_library.h>
#include <gfxcoopa/pipeline/surface_shader.h>
#include <gfxcoopa/engine/render_features.h>

namespace toy {
namespace render {

/**
 * @brief One quality tier for a render feature's preset block.
 *
 * Selected per feature via ToyRenderConfig's `*_quality` fields and expanded into
 * concrete parameter values by ToyRenderConfig::apply_quality_presets(). `High` is
 * defined as the engine's shipped defaults, so a config that never mentions quality
 * renders identically to one that sets every feature to `high`.
 */
enum class RenderQuality {
    Low,     /**< Cheapest tier: lowest resolutions and sample counts. */
    Medium,  /**< Balanced tier below the shipped defaults. */
    High,    /**< The shipped defaults. */
    Ultra    /**< Highest tier: maximum resolutions and sample counts. */
};

/**
 * @brief Which intermediate render buffer `debug_view` replaces the image with.
 *
 * Explicit int values: `debug_view.frag`'s `DBG_*` push-constant constants MUST match
 * this enum member-for-member (see ToyRenderPipeline's debug_view_pass_). Everything
 * from Albedo through Ssgi is a "channel" (debug_view_is_channel() below) drawn by that
 * one fullscreen pass, raw -- no tonemap, no bloom, no TAA history blend -- so what's on
 * screen is exactly the number the renderer computed. Dof/Volumetrics instead flow
 * through their own already-existing pass with the post chain's stylize step reduced to
 * a no-op (see record_post_chain_()); Lines is an overlay on the normal image, not a
 * replacement, and Off is the normal image.
 */
enum class DebugView : int {
    Off = 0,
    // --- G-buffer / material ---
    Albedo,
    Normals,
    Roughness,
    Metallic,
    Emissive,
    MaterialAo,
    WorldPos,
    Depth,
    // --- lighting terms ---
    Direct,
    Indirect,
    Shadows,
    /// The resolved contact-shadow buffer (ContactShadowPass), unscaled by strength or per-light
    /// darkness. Black unless `contact_shadows_enabled` -- the march returns 0 on its first line
    /// when its strength is 0, the same way `ssgi` needs `ssgi_traced` and `dof` needs
    /// `dof_enabled`. Shows what lighting actually samples, i.e. post temporal accumulation,
    /// rather than a raw single-frame march.
    ContactShadows,
    Ssao,
    // --- screen-space ---
    Ssr,
    SsrConfidence,
    Ssgi,
    // --- in-chain ---
    Dof,
    Volumetrics,
    // --- overlay ---
    Lines,
    // --- editor viewport shading (debug_view_pass_ channels) ---
    /// Blender-style "solid" shading: a headlight + fixed key term over the G-buffer normals,
    /// lightly tinted by albedo, on a neutral background. No scene lights, shadows or post.
    Solid,
    /// A flat backdrop with surfaces only faintly filled -- the base the editor's wireframe
    /// edges (debug lines) draw over.
    Wireframe,
    /// Blender-style "material preview": the G-buffer material (albedo / metallic / roughness /
    /// emissive) lit by a fixed studio rig on a neutral backdrop, independent of scene lights.
    MaterialPreview,
    // --- G-buffer, continued (appended so the editor's shading-mode values above stay put) ---
    /// The G4 velocity attachment: per-object screen motion since last frame, shown as a
    /// colour offset from mid-grey (red = +x, green = +y, scaled 8x), blue where the surface
    /// was behind the eye last frame. Static geometry under a still camera is flat grey.
    Velocity,
    /// Which directional cascade each pixel samples, and how coarse that cascade's texels are
    /// where it stands. Tints by cascade index -- 0 red, 1 green, 2 blue, 3 yellow -- and
    /// overlays that cascade's own shadow-map texel grid, one square per texel. One look
    /// answers both questions a blocky shadow raises: is the pixel in the cascade it should be
    /// in, and is that cascade fine enough there. Squares larger than a screen pixel ARE the
    /// blockiness, measured rather than guessed at.
    ShadowCascades,
};

/**
 * @brief Parses `debug_view`'s YAML string into a DebugView, defaulting to Off.
 *
 * Unlike an unrecognized YAML *key* (silently ignored, per this file's own parsing
 * convention), a typo'd *value* here must not silently look like "the debug view is
 * broken" -- so an unknown name is reported to stderr, naming the valid set, rather than
 * failing quietly the way a bad key does.
 */
DebugView parse_debug_view(const std::string& value);

/**
 * @brief True for every DebugView drawn by ToyRenderPipeline's debug_view_pass_ --
 *        i.e. every value except Off, Dof, Volumetrics and Lines (see that enum's doc).
 */
bool debug_view_is_channel(DebugView view);

/**
 * @brief Which coordinate space the stylize crosshatch's stroke sets repeat in.
 *
 * Screen locks strokes to a fixed screen frequency: never aliases as a surface recedes,
 * and bit-identical frame to frame under a static camera. Surface locks strokes to the
 * G-buffer world position, triplanar, so strokes stick to the object as the camera
 * moves past it -- but shimmers on a scene whose world coordinates run into the
 * hundreds or more, since the position attachment is a 16-bit float. See
 * stylize.frag's hatch_surface() for the full account.
 */
enum class HatchSpace { Screen, Surface };

/**
 * @brief Parses ToyRenderConfig::hatch_space ("screen" | "surface"), warning to stderr
 *        and returning Screen on an unrecognized value -- same convention as
 *        parse_debug_view() above.
 */
HatchSpace parse_hatch_space(const std::string& value);


/**
 * @brief The editor's viewport shading modes (Solid / Wireframe / MaterialPreview): drawn by
 *        the channel pass, but meant to be looked at, not measured -- so unlike the diagnostic
 *        channels they keep TAA's normal history blend (otherwise the sub-pixel jitter shows
 *        as shaking edges).
 */
bool debug_view_is_editor_shading(DebugView view);

/**
 * @struct ToyRenderConfig
 * @brief Configuration for ToyRenderPipeline: internal resolution, upscaling,
 *        banded lighting, hard shadows, and the stylisation post-process stack
 *        (outline, palette quantization, ordered dithering), plus the
 *        independently-toggleable SSAO / SSR add-ons.
 */
struct ToyRenderConfig {
    // --- Feature toggles ---
    bool outline_enabled   = true;
    /**
     * X-ray: draw an `XraySubject` (the player) as a silhouette or outline wherever it is
     * hidden behind an `XrayOccluder` (terrain, walls). See the xray_* tunables below.
     *
     * STARTUP-FIXED, and that is what makes the feature free rather than merely cheap: with
     * this false the coverage mask is never allocated and the pass is never built, so a scene
     * that does not want it pays nothing at all -- not a clear, not a draw, not a byte. The
     * look keys below are ordinary push-constant content and flip every frame.
     */
    bool xray_enabled      = false;
    bool palette_enabled   = true;  /**< Independent of palette_path, so toggling off keeps the configured path. */
    bool dither_enabled    = true;  /**< Independent of dither_strength, so toggling off keeps the configured strength. */
    bool hatch_enabled     = false; /**< Independent of hatch_strength, so toggling off keeps the configured strength. See the Hatching block below. */
    bool camera_pixel_snap = true;  /**< Orthographic cameras only. */
    bool soft_lighting     = false; /**< true = smooth Cook-Torrance direct lighting; false = this engine's default banded/ramped cel-shaded look. */
    bool ssao_enabled      = true;
    bool ssr_enabled       = true;  /**< Also gates the SSGI diffuse-bounce term (ssgi_intensity). */
    bool transparency_enabled = false;  /**< Forward BLEND-material pass, drawn after SSR compositing. */
    /**
     * Editor viewport shading (debug_view solid / material_preview): darken with SSAO.
     * Runtime-switchable; needs ssao_enabled (startup-fixed) for there to be any AO to show.
     */
    bool editor_ssao = true;
    /**
     * Editor viewport shading (solid / material preview): Blender's X-Ray -- surfaces drawn at
     * this opacity over the backdrop (1 = opaque, off). Runtime-switchable, editor-only.
     */
    float editor_xray_alpha = 1.0f;

    /**
     * Screen-space refraction for BLEND MESH objects only -- MeshRenderer, not SdfRenderer;
     * SDF glass is deliberately excluded. Bends the background
     * sample by the surface's IOR/thickness, applies Beer-Lambert tint absorption and
     * roughness-driven blur, and optionally chromatic aberration and a Fresnel falloff --
     * see assets/shaders/refraction.glsl. Requires transparency_enabled; meaningless
     * without it. Per-object ior/refraction_thickness/refraction_tint/refraction override
     * these defaults via PBRMaterial (see mesh_renderer.h).
     */
    bool      refraction_enabled       = true;
    float     refraction_ior           = 1.45f; /**< Default IOR; glass ~1.45, water ~1.33. */
    float     refraction_thickness     = 0.25f; /**< Default world-space distance the ray travels through the object. */
    float     refraction_strength      = 1.0f;  /**< Global multiplier on the screen-space UV offset. */
    float     refraction_max_offset    = 0.08f; /**< Clamp in UV units; stops smearing at grazing angles. */
    float     refraction_chromatic     = 0.0f;  /**< RGB IOR split (chromatic aberration); 0 = single tap. */
    float     refraction_blur          = 1.0f;  /**< Roughness -> scene-colour mip scale; frosted glass. */
    float     refraction_density       = 1.0f;  /**< Beer-Lambert absorption strength through refraction_tint. */
    bool      refraction_fresnel       = true;  /**< Dim transmission at grazing angles (energy already in the SSR/sky term). */
    glm::vec3 refraction_tint          = glm::vec3(1.0f, 1.0f, 1.0f); /**< Default transmission tint. */
    /**
     * When true (and refraction_enabled), refraction_scene_color_mip_pass_ -- the dedicated
     * scene-colour chain the MESH forward pass's u_scene_color reads whenever refraction is
     * active (see that member's own doc in toy_render_pipeline.h) -- is built from the SSR
     * composite output each frame, so refraction sees a background that includes SSR
     * reflections. When false, it's built from the same pre-SSR image ssr_pass_'s own trace
     * uses instead. Either way this is a SEPARATE, independent SceneColorMipPass instance
     * from scene_color_mip_pass_ -- not a second execute() on that shared one, which would
     * corrupt its own internal per-mip descriptor sets (see that member's doc for the
     * validation-layer error this was caught by). MESH-only: BLEND SdfRenderers are unaffected
     * either way, since SDF glass is excluded from refraction entirely.
     */
    bool      refraction_include_reflections = true;

    /**
     * GLOBAL exponential height fog (Unreal's Exponential Height Fog / HDRP's fog model),
     * analytic and config-driven -- see the fog_* fields below and gfx/fog.glsl. There is no fog
     * component and no local fog volume: anything bounded is a VolumeComponent on the
     * volumetrics pass instead. Applied per medium: gfxcoopa's FogPass fogs the opaque scene and
     * sky before translucency, and every forward shader (BLEND meshes, water, particles, SDF
     * glass) fogs its own fragment at its own distance. With the camera under water only the
     * part of each ray above the surface is fogged. Runtime: switches on the next frame.
     */
    bool fog_enabled = true;

    /**
     * The underwater look (toyengine/render/passes/underwater_pass.h): fog, absorption and
     * caustics when the camera is below a water surface, driven per frame by set_water_state().
     * Startup-fixed -- it sits in the post chain's source path -- and costs one
     * full-resolution HDR copy per frame while the camera is above water.
     */
    bool underwater_enabled = true;

    /**
     * Raymarched LOCAL volumes -- scene-placed VolumeComponents, each `kind: fog` (a
     * static pocket), `wind` (advected ribbons) or `haze` (drifting billows). Runs in
     * linear HDR after fog, translucency and the underwater look, and before DOF/bloom, so volumes defocus and
     * sun-lit ones glow (see gfxcoopa's VolumetricsPass / gfx/volumetrics.glsl).
     *
     * A separate pass from fog rather than more fog parameters, because fog is an
     * analytic medium that is everywhere, while these are bounded and their density
     * varies within them -- which has no closed form, so they must march. The two
     * toggle independently. The march clips to the union of the volumes' bounds, so a
     * view with no volume in it skips the march entirely.
     *
     * Startup-fixed, same policy as bloom_enabled/dof_enabled: the
     * pass's source image and DOF's source image are both chosen once at construction
     * from this flag's value.
     */
    bool volumetrics_enabled = false;

    /**
     * Signed-distance-field raymarching system (see gfxcoopa's SdfRenderer/SdfShape
     * components and toyengine's sdf_gbuffer.frag/sdf_forward.frag/sdf_shadow*.frag). sdf_enabled is the single per-frame gate: when false, the SDF
     * gather in ToyRenderPipeline::render() produces an empty draw list and every
     * downstream recording site (G-buffer/shadow/forward) is naturally a no-op --
     * the five SDF passes themselves are always constructed (same always-on-but-gated
     * policy as SSR/fog/bloom above).
     */
    bool sdf_enabled = true;
    /** Independent of sdf_enabled/shadows_enabled -- an SDF object can be visible but never
     *  cast a shadow (cheaper), same as shadows_enabled gates mesh shadow casting globally. */
    bool sdf_shadows_enabled = true;
    /** Global ceiling on SdfRenderer::max_steps; a per-renderer value above this is clamped down. */
    uint32_t sdf_max_steps = 64;
    /** Cheaper step budget for the depth-only shadow march (see SdfShadowPass). */
    uint32_t sdf_shadow_max_steps = 32;
    /** SdfData's renderer/shape SSBO capacities -- startup-fixed (SSBO sizing), not a runtime toggle. */
    uint32_t sdf_max_renderers = 64;
    uint32_t sdf_max_shapes    = 512;

    // --- Quality presets ---
    // One RenderQuality tier per feature with a meaningful cost dial. Expanded into the
    // concrete fields by apply_quality_presets(); AppConfig::load() applies the presets
    // BEFORE parsing the per-key values, so an explicitly-written key always overrides
    // its preset. All default to High (= the shipped field defaults below).
    RenderQuality shadow_quality      = RenderQuality::High;  /**< Sets shadow_map/cube/spot_shadow_resolution, shadow_pcf_samples, shadow_pcss_taps and contact_shadow_steps. */
    RenderQuality ssao_quality        = RenderQuality::High;  /**< Sets ssao_slices/ssao_steps/ssao_max_radius_px/ssao_temporal_frames. */
    RenderQuality ssr_quality         = RenderQuality::High;  /**< Sets ssr_max_iterations. */
    RenderQuality ssgi_quality        = RenderQuality::High;  /**< Sets ssgi_max_iterations. Separate from ssr_quality: the traced bounce is its own trace/resolve/denoise chain with its own budget (see ssgi_max_iterations). */
    RenderQuality dof_quality         = RenderQuality::High;  /**< Sets dof_sample_count (Ultra equals High: the gather shader clamps taps to 48). */
    RenderQuality volumetrics_quality = RenderQuality::High;  /**< Sets volumetrics_step_count and volumetrics_max_scatter_lights. */
    RenderQuality sdf_quality         = RenderQuality::High;  /**< Sets sdf_max_steps and sdf_shadow_max_steps. */
    /** Water: simulation range, ripples, mesh density/LOD and shader detail. Not expanded here --
     *  Engine maps it to toy::water::WaterSettings (toyengine/water/water_settings.h) every
     *  frame, so it is live-switchable. */
    RenderQuality water_quality       = RenderQuality::High;
    /**
     * Explicit override of WaterSettings::detail_distance (metres) -- the distance past which
     * the shader drops ripples and foam noise, and rolls off toward a rougher, flatter look.
     * <= 0 means "use water_quality's own tier value" (the default, matching every existing
     * scene). The tier values are tuned for lake- and sea-scale bodies a few hundred metres
     * across; a world whose water spans kilometres (an ocean seen from orbit) needs this widened
     * explicitly rather than by raising the tier, which would also pay for finer simulation and
     * ripple range it does not need.
     */
    float water_detail_distance = 0.0f;
    /**
     * How strongly open water varies over hundreds of metres, for a body seen from far enough
     * that its own waves no longer resolve. 0 off, 1 the tuned strength.
     *
     * Past `water_detail_distance` a surface has no detail left to draw and stands in for it with
     * a flat roughness, which is honest for a lake read across a valley and wrong for an ocean
     * read across a world: a sea is not uniform at that scale, and drawn uniform it reads as a
     * painted sheet. This puts the large structure back -- slow swings of roughness and depth
     * colour, the scale of a current or a weather system -- without any of the per-wave detail
     * that would only alias there. Only local-frame water (`water_local_frame`) carries it; a
     * flat body's surface is unchanged at any distance.
     */
    float water_open_variation = 1.0f;
    /** Physical sky: the sky-view table's integration steps. Not expanded here -- read by the
     *  pipeline every frame, so it switches live. */
    RenderQuality sky_quality         = RenderQuality::High;
    /** Clouds: the volumetric march's view / shadow steps and resolution. Read by the pipeline
     *  every frame, so it switches live. */
    RenderQuality cloud_quality       = RenderQuality::High;

    /**
     * @brief Overwrites every preset-covered field from the `*_quality` tiers above.
     *
     * Called by AppConfig::load() after the quality keys are parsed and before the
     * per-key values are, so explicit keys win over their preset. The High row of every
     * table equals the fields' own defaults.
     */
    void apply_quality_presets();

    // --- Internal resolution ---
    /**
     * "fixed", "divisor", or "fill": render_height rows, width following the display region's
     * aspect so the image fills it (the Engine rebuilds the pipeline when that aspect changes).
     */
    std::string resolution_mode = "fixed";
    uint32_t    render_width    = 1920;      /**< Used when resolution_mode == "fixed". */
    uint32_t    render_height   = 1080;      /**< Used when resolution_mode == "fixed" or "fill". */
    /// fill mode: the display region's aspect (width / height). Set by the Engine, not YAML;
    /// 0 = use the swapchain's.
    float       fill_aspect     = 0.0f;
    uint32_t    scale_divisor   = 4;         /**< Used when resolution_mode == "divisor". */
    std::string upscale_mode    = "fit";     /**< "fit" (aspect-preserving best fit, default,
                                                   letterboxed only on the mismatched axis) or
                                                   "integer" (whole-number scale, more letterboxing
                                                   but every texel is an exact NxN block). */
    /**
     * @brief Texture filter for the final scene-to-display resample: `"auto"`, `"nearest"`
     *        or `"linear"`. Startup-fixed.
     *
     * The display rect is rarely the render extent, and the two directions need opposite
     * filters. MAGNIFYING (`scale >= 1`, a window larger than the render target) wants
     * NEAREST: every texel becomes a crisp block, which is the look a project choosing a low
     * render resolution is after. MINIFYING (`scale < 1`, a window SMALLER than the render
     * target -- always true of an editor viewport panel) wants LINEAR: nearest there is a
     * point decimation that simply discards pixels, and because TAA re-jitters the projection
     * every frame, *which* pixels survive changes frame to frame. That reads as flashing,
     * worst wherever spatial frequency is highest, and the tilt-shift blur masks it only
     * where its circle of confusion is large enough -- so it appears to start exactly at the
     * blur boundary.
     *
     * `"auto"` (the default) picks per direction as above. `"nearest"` forces the blocky
     * filter at any scale, for a project that genuinely wants it downscaled too. `"linear"`
     * forces filtering even when magnifying, for a soft upscale.
     */
    std::string upscale_filter = "auto";


    // --- Lighting ---
    float exposure          = 1.0f;
    /**
     * Auto-exposure (eye adaptation): a 1x1 metering pass measures the geometric-mean
     * luminance of the final pre-tonemap frame each frame and adapts an exposure
     * multiplier toward it, which `exposure` above is then scaled by -- so the config
     * value keeps its meaning as the scene's baseline stop (see ExposurePass /
     * exposure.frag). STARTUP-FIXED: it constructs a pass and binds the stylize pass's
     * exposure descriptor. Every tunable below it is runtime.
     */
    bool  auto_exposure_enabled      = false;
    float auto_exposure_compensation = 1.0f;  /**< Multiplier on the metered exposure. */
    float auto_exposure_speed_up     = 3.0f;  /**< Adaptation rate (1/sec) when the scene gets BRIGHTER. */
    float auto_exposure_speed_down   = 1.0f;  /**< Adaptation rate (1/sec) when the scene gets DARKER;
                                                lower than speed_up on purpose -- the eye darkens fast
                                                and brightens slowly, and one symmetric rate reads wrong
                                                in both directions. */
    float auto_exposure_min          = 0.05f; /**< Clamps on the adapted multiplier. Keep the range
                                                narrow enough that a dark corner can't blow the whole
                                                frame out on approach. */
    float auto_exposure_max          = 8.0f;

    /**
     * Colour grading through a strip LUT (N*N by N, e.g. 1024x32 -- the format an image
     * editor or grading tool exports), applied after the tonemap and before
     * outline/dither/palette. Empty path loads a 1x1 dummy and disables the lookup, so
     * this costs nothing when unused. STARTUP-FIXED (the image is loaded and bound once),
     * unlike grading_enabled, which only zeroes a push constant.
     */
    std::string grading_lut_path;
    bool        grading_enabled = true; /**< Independent of grading_lut_path, so toggling off keeps the configured path. */
    float light_bands       = 4.0f;   /**< Discrete shading steps per light; <= 1 disables banding. */
    float spec_threshold    = 0.55f;  /**< Hard specular highlight cutoff. */
    float rim_strength      = 0.0f;   /**< 0 disables the rim term. */

    // --- Toon shading (per-material; see PBRMaterial::toon_bands) ---
    // Unrelated to `soft_lighting`/`light_bands`/`spec_threshold` above, which switch the WHOLE
    // frame between smooth and banded. These tune the per-material toon look instead: a material
    // opts in with its own toon_* fields, and these are the scene-wide knobs that would not
    // survive the per-material packing (see PBRMaterial::gpu_toon_code()). All runtime-switchable.
    /**
     * Master strength: 0 makes every toon material in the frame shade as plain PBR without
     * touching a single material, which is what an A/B capture and the toon render tests need.
     * Values between 0 and 1 cross-fade each toon term toward its PBR equivalent.
     */
    float toon_strength       = 1.0f;
    /**
     * Where the hard specular step cuts the GGX lobe, as a fraction of that lobe's OWN peak
     * (which is `1/(pi * roughness^4)`, i.e. wildly roughness-dependent). Normalizing by the
     * peak is what makes one threshold behave the same on a near-mirror and on a matte surface,
     * unlike `spec_threshold` above, which is compared against the raw lobe value.
     */
    float toon_spec_threshold = 0.35f;
    float toon_spec_edge      = 0.08f;  /**< Width of that step, in the same normalized units. 0 = a hard cut. */
    float toon_rim_power      = 3.0f;   /**< Falloff exponent of the per-light rim accent; higher = a thinner edge. */
    /**
     * Colour the darkest bands are pulled toward, as a multiplier on the banded diffuse. White
     * (the default) is a no-op. A cool tint here is the classic toon "shadow colour"; note the
     * dark bands already pick up the sky's own colour through the indirect term, so this is an
     * accent on top of that, not the only source of coloured shade.
     */
    glm::vec3 toon_shadow_tint = glm::vec3(1.0f);
    /**
     * Band each point/spot light's distance falloff too, giving the hard-edged pools of light a
     * cel-shaded scene usually wants. Off leaves the falloff smooth, so only the N.L term and the
     * shadow it receives are banded.
     */
    bool  toon_band_attenuation = true;
    // ambient_intensity/sky_intensity/ssgi_intensity/ssgi_distance/sky_zenith/sky_horizon/
    // sky_ground live in `indirect` below (shared with SsrPass::Params so the two can never
    // disagree -- see render_features.h).

    // --- Shadows ---
    bool     shadows_enabled        = true;
    /**
     * @brief Edge length, in texels, of ONE directional cascade's tile -- not of the whole
     *        directional shadow image.
     *
     * The directional map is an atlas of `shadow_cascades` tiles this size (1x1, 2x1, 2x2,
     * 3x2 or 4x2 -- see ShadowMapTarget), so the image is up to 4x this wide and 2x this
     * tall. At the default 4 cascades: low 512 -> 1024^2 (4 MB), medium 1024 -> 2048^2
     * (16 MB), high 2048 -> 4096^2 (64 MB), ultra 3072 -> 6144^2 (144 MB). At 8 levels the
     * grid is 4x2, so 2048 -> 8192x4096 (128 MB) -- and `shadow_cache_enabled` with the
     * clipmap fit allocates a second image the same size for the cached static depth.
     */
    uint32_t shadow_map_resolution  = 2048;
    /**
     * @brief How many levels the directional shadow splits into, 1..8.
     *
     * Each level is an independent ortho fit -- to one slice of the camera's depth range
     * under the frustum fit, or to one concentric ring under the focus and clipmap fits --
     * so the near level's texels land on a box a few metres across instead of one spanning
     * the whole range. That is what makes close-up shadows sharp while distant ones stay
     * coarse. Every level re-draws the shadow casters, so this multiplies the (depth-only)
     * directional shadow pass cost directly -- UNLESS its static depth is cached, which is
     * what makes counts past 4 affordable (see `shadow_cache_enabled` and `shadow_fit`).
     *
     * 1 is the single-map behaviour: one box over the whole range, no atlas, no per-pixel
     * cascade selection. Deliberately NOT covered by `shadow_quality` -- the tier moves
     * resolution only, so changing tiers can never silently change how many cascades exist.
     */
    uint32_t shadow_cascades        = 4;
    /**
     * @brief Log-vs-uniform blend for where the cascade boundaries fall, 0..1.
     *
     * 1 is fully logarithmic (equalizes world-per-texel across cascades, but crushes the
     * first cascade to centimetres around the near plane), 0 fully uniform (first cascade so
     * large it barely improves on one map). See toy::render::compute_cascade_splits().
     * Ignored when `shadow_cascades` is 1.
     */
    float    shadow_cascade_split_lambda = 0.75f;
    /**
     * @brief How the directional cascades are placed: `"frustum"` or `"focus"`.
     *
     * `"frustum"` (default) slices the camera's own view frustum from the near plane out to
     * `shadow_distance` (see `shadow_cascade_split_lambda`) -- right for a camera close to its
     * subject, as on the kitchen_sink test scene (tests/fixtures/scenes/).
     *
     * `"focus"` instead centres every cascade on the camera's FOCUS POINT, as nested boxes
     * whose radii grow geometrically from `shadow_focus_radius` out to `shadow_distance`
     * (compute_focus_cascade_radii()). The focus point lies along the view direction, at the
     * first of:
     *   1. `shadow_focus_distance`, when > 0;
     *   2. a focus the scene states -- the camera's `focus_distance` or `focus_object`, or an
     *      orbit camera's target under `dof_focus_mode: orbit_target`;
     *   3. otherwise, what the camera is looking at: the G-buffer surface under the screen
     *      centre, read back a frame later (ToyRenderPipeline::record_focus_probe_), so no
     *      scene setup is needed at all. For a camera that orbits or follows a subject from
     * tens of metres away, frustum slicing spends its finest cascades on the empty air in
     * front of the lens; focus cascades put them where the player is looking, so the shadows
     * there get the texel density a close-up camera gets. The box sizes are constant, so the
     * shadows do not swim as the camera turns; only the texel-snapped centre moves.
     *
     * `"clipmap"` nests the levels around the CAMERA POSITION instead, radii growing
     * geometrically by `shadow_clip_ratio` from `shadow_clip_radius`
     * (compute_clipmap_level_radii()). Two things follow from anchoring on the camera rather
     * than on its frustum or its gaze, and both are the point:
     *   - The shadowed range is an OUTPUT, not a clamp: the outermost ring reaches
     *     `shadow_clip_radius * shadow_clip_ratio^(shadow_cascades - 1)`, kilometres at the
     *     defaults, so `shadow_distance` does not bound the fit at all. That is what lets a
     *     camera zoomed out over a whole world still see shadows on the far terrain.
     *   - Every matrix is invariant to where the camera LOOKS and how far it is zoomed, and
     *     `shadow_clip_snap_texels` quantizes what is left, so a level's matrix holds still
     *     between snap steps. `shadow_cache_enabled` turns that into kept depth: the static
     *     world is drawn once per level and copied in, and only movers redraw each frame.
     * A per-scene setting like the other two fits; the cache image it enables is allocated
     * lazily the first frame it is actually selected, so no project pays for it unasked.
     */
    std::string shadow_fit = "frustum";
    /**
     * @brief `"focus"` fit only: radius, in world units, of the finest cascade around the
     *        focus point. Its texels are `2 * (radius + 1) / shadow_map_resolution` across.
     */
    float    shadow_focus_radius = 12.0f;
    /**
     * @brief `"focus"` fit only: distance from the eye to the focus point along the view
     *        direction, in world units; 0 follows the scene's focus, else what the camera is
     *        looking at (see `shadow_fit`).
     */
    float    shadow_focus_distance = 0.0f;
    /**
     * @brief `"focus"` fit only: per-cascade radii in world units, overriding the geometric
     *        progression; 0 in a slot keeps the derived value for that cascade.
     *
     * The progression from `shadow_focus_radius` out to `shadow_distance` is a sensible default
     * and a blunt one: it ties every cascade to those two endpoints, so there is no way to say
     * "cascade 1 should reach 18 m" without moving the whole curve. These four are that say.
     * Index 0 is the finest. A value is ignored if it is not larger than the cascade before it,
     * since the selection walks finest-first and relies on the radii increasing.
     */
    float    shadow_cascade_radius[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    /**
     * @brief Ceiling on the directional PCF radius, in shadow-map texels.
     *
     * `shadow_softness` is converted per cascade into texels and clamped to this. A fine
     * cascade otherwise asks for more texels than the Vogel disk is tuned for. The clamp also
     * sizes the cascade-selection inset, which keeps the widest kernel inside its own atlas
     * tile. Raise it, with `shadow_quality` taps to match, when a fine cascade's penumbra is
     * visibly narrower than `shadow_softness` asks for.
     */
    float    shadow_pcf_max_texels = 12.0f;
    /**
     * @brief Receiver-plane depth bias for the directional PCF.
     *
     * Off, every PCF tap compares against the shading point's own depth. A receiver that does
     * not face the light then shadows itself across a wide kernel, so the normal offset has
     * to clear the whole kernel (compute_shadow_normal_bias() adds the PCF radius). That shrinks
     * every shadow by `shadow_softness` -- harmless at the default 0.15, visible on small
     * casters once a large scene wants a wide penumbra.
     *
     * On, each tap's compare depth follows the receiver's own plane
     * (gfx_shadow_dir_pcf_vogel_rpdb), and the normal offset drops to `shadow_normal_bias`
     * texels alone. So `shadow_softness` widens the penumbra without eroding the shadow.
     * Not applied on the PCSS path.
     */
    bool     shadow_receiver_plane_bias = false;
    /** @brief Receiver-plane bias only: the steepest receiver slope it trusts, as a tangent. */
    float    shadow_receiver_max_slope  = 4.0f;
    uint32_t cube_shadow_resolution = 512;   ///< One point-light cube FACE tile, texels (local atlas).
    uint32_t spot_shadow_resolution = 1024;  ///< One spot-light tile, texels (local atlas).
    /**
     * @brief Edge of the local-light (point/spot) shadow atlas, texels. Every shadowed point
     *        light takes a 3x2 block of `cube_shadow_resolution` tiles and every shadowed spot one
     *        `spot_shadow_resolution` tile; lights that do not fit are left unshadowed (lowest
     *        importance first). Startup-fixed (sizes the images); driven by `shadow_quality`.
     */
    uint32_t local_shadow_atlas_resolution = 4096;
    /**
     * @brief How many point / spot lights may cast shadows at once. The `cast_shadows` lights
     *        with the highest screen importance (influence radius over distance from the camera,
     *        times brightness, with a little hysteresis) win. RUNTIME; driven by `shadow_quality`.
     */
    uint32_t max_shadowed_point_lights = 4;
    uint32_t max_shadowed_spot_lights  = 4;
    /**
     * @brief Cache static casters' depth per local light (Unreal's static shadow caching for
     *        stationary/movable lights): a light's static geometry is rendered once into a cache
     *        atlas and copied in each frame, and only casters that moved recently draw live.
     *        Re-rendered when the light, its tile, or the static caster set changes. Costs a
     *        second atlas image. Startup-fixed.
     */
    bool     shadow_cache_enabled = true;
    /**
     * @brief Reuse each directional cascade's culled static caster list across frames while the
     *        cascade matrix and the static scene are unchanged, skipping that cascade's cull
     *        entirely. Membership-exact (the reuse key covers everything the list depends on),
     *        so disabling it changes performance, never the image. Runtime.
     */
    bool     shadow_cull_cache_enabled = true;
    /**
     * @brief Radius in world units of the finest `shadow_fit: clipmap` level.
     *
     * Every level is a sphere `shadow_clip_ratio` times the radius of the one inside it, so
     * this and the level count set the whole shadowed range: the outermost ring reaches
     * `shadow_clip_radius * shadow_clip_ratio^(shadow_cascades - 1)`. Unused by the frustum
     * and focus fits.
     */
    float    shadow_clip_radius = 12.0f;
    /** @brief Radius growth per clipmap level; clamped to [1.3, 4]. 2 doubles each ring. */
    float    shadow_clip_ratio = 2.0f;
    /**
     * @brief Snap each clipmap level's centre to a grid this many of its own texels coarse.
     *
     * The reason the fit is cacheable: between steps the level's matrix is bit-identical
     * frame to frame, so its rendered depth stays valid (see shadow_cache_enabled). Costs a
     * little texel density -- the box grows by one step to keep covering its radius while the
     * snapped centre lags -- so 16 on a 2048 tile spends under 1% of the tile edge. Clamped
     * to [1, 128]; 1 is the plain per-texel snap and re-renders on almost every frame.
     */
    uint32_t shadow_clip_snap_texels = 16u;
    /**
     * @brief Clipmap levels, counting from the finest, whose static depth is never deferred.
     *
     * These re-render the frame their matrix steps. The near rings step often and are what
     * the player is looking at, so a frame of lag there is visible; the outer rings step
     * rarely and a frame of lag costs only a sliver at their edge, which the next ring covers.
     */
    uint32_t shadow_clip_fresh_levels = 1u;
    /**
     * @brief Extra clipmap levels past `shadow_clip_fresh_levels` whose static depth may
     *        re-render in one frame, round-robined so none is starved.
     *
     * Caps the worst-case cost of a frame in which several levels want new depth at once
     * (a fast pan). A level that changed its static CONTENT ignores this budget -- see
     * update_dir_shadow_matrix_() on why the two kinds of dirt are treated differently.
     */
    uint32_t shadow_clip_static_budget = 1u;
    /**
     * @brief Quantize the sun direction the clipmap FIT uses, in degrees. 0 disables it.
     *
     * Essential for any scene whose sun moves (a `day_length_minutes` cycle): a continuously
     * rotating light changes every level's light-space basis every frame, so every cached
     * level is dirty every frame and the cache never pays for itself. Snapping the fit's
     * direction holds it still between steps. Only the FIT is snapped -- shading, specular
     * and the sky all keep the true continuous direction -- so the visible effect is that
     * shadows rotate in increments. At the default quarter degree on a 20-minute day that is
     * a step about once a second, well under what the penumbra hides.
     */
    float    shadow_clip_sun_snap_degrees = 0.25f;
    /**
     * @brief How far past a clipmap level, toward the light, casters are still gathered (m).
     *
     * A level's ortho box is pulled back along the light by this much so a caster standing
     * outside the ring but between it and the sun still shadows into it. The effective reach
     * is `max(2 * level_radius, this)`, so the near rings get a shallow box and the far ones
     * scale with their own size.
     *
     * It is NOT the whole clipmap's reach, and that distinction is the difference between a
     * usable frame and an unusable one: sized off the outermost ring, the finest 9 m ring
     * would gather every caster in a kilometre-long column toward the sun -- hundreds of
     * terrain chunks, tens of millions of triangles -- to shadow a 9 m circle. Size it off
     * the tallest thing that can plausibly overhang a level instead (a cliff, a tower).
     */
    float    shadow_clip_caster_reach = 48.0f;
    /**
     * @brief A constant depth bias in the directional map's [0,1] light depth, written to
     *        LightUBO::dir_shadow_params.x.
     *
     * Surface shading ignores it (every shading path biases by `shadow_depth_bias_texels` +
     * `shadow_slope_bias_texels`, which scale with each map's own texel size); its one reader is
     * the volumetrics sun-shadow lookup, via VolumetricsUBO::shadow_params.z.
     */
    float    shadow_bias            = 0.005f;
    /**
     * @brief Constant shadow-map depth bias, in shadow-map TEXELS (Unreal's "Shadow Bias").
     *
     * Converted per cascade (and per local-light map, per pixel) into that map's own depth units,
     * so it means the same thing at every resolution and distance. RUNTIME.
     */
    float    shadow_depth_bias_texels = 1.0f;
    /**
     * @brief Slope-scaled depth bias, in texels per unit tan(angle between surface normal and
     *        light) -- Unreal's "Shadow Slope Bias". A receiver tilted away from the light
     *        climbs this much depth across one texel; capped at `shadow_slope_bias_max` tan.
     *        Multiplied by (1 + PCF radius in texels), since a soft kernel's outer taps compare
     *        that far across the receiver's slope. RUNTIME.
     */
    float    shadow_slope_bias_texels = 1.0f;
    float    shadow_slope_bias_max    = 5.0f;
    /**
     * @brief Fraction of `shadow_distance` over which directional shadows fade out at their far
     *        end, plus the width (tile uv) of the last cascade's outer band that fades to
     *        unshadowed -- so shadows end in a gradient rather than a line. 0 = hard cut. RUNTIME.
     */
    float    shadow_fade_fraction     = 0.1f;
    /**
     * @brief Normal-offset shadow bias, in shadow-map TEXELS BEYOND the PCF disk's own reach.
     *
     * Converted to world units every frame against the ortho box actually in effect, exactly as
     * `shadow_softness` below is -- see toy::render::compute_shadow_normal_bias(), which also
     * explains why the PCF radius is added in rather than left to the caller.
     *
     * Trades acne against peter-panning in the usual way: too small and grazing faces speckle
     * and crawl as the camera moves, too large and a shadow visibly detaches from its caster at
     * the contact point. At 1.0 the offset clears the PCF disk by a texel, which on
     * the kitchen_sink test scene (tests/fixtures/scenes/) costs about 2% of the shadowed area -- a measurable but
     * visually negligible recession.
     */
    float    shadow_normal_bias     = 1.0f;
    /**
     * @brief How far from the camera, in world units, the directional shadow is computed at
     *        all -- Unity's own "Shadow Distance" quality setting. update_dir_shadow_matrix_()
     *        fits the shadow frustum to a bounding sphere of the camera's OWN view frustum out
     *        to this distance (clipped to the camera's far clip plane), and separately uses it
     *        to size the near-side margin behind that sphere (so an off-frustum caster between
     *        the light and the visible sphere still shadows into frame). This is the only knob
     *        that affects the fit -- unlike the AABB-over-scene-content fit this replaced, no
     *        renderer/SDF/physics-body position is ever read, so nothing in the scene (however
     *        far off, however it got there) can perturb or blow out the shadow frustum.
     */
    float    shadow_distance        = 60.0f;
    /**
     * @brief Upper bound, in world units, on how far toward the light the "frustum"/"focus"
     *        fits' near-side margin is allowed to grow at a low sun (see
     *        update_dir_shadow_matrix_()'s `level_reach`).
     *
     * `shadow_distance` alone sizes that margin independent of the sun's angle, but the reach
     * a caster actually needs to still shadow into the visible frustum is roughly its height
     * over sin(elevation) -- unbounded as the sun nears the horizon. update_dir_shadow_matrix_()
     * scales the margin by 1 / sin(elevation) (floored at a few degrees so a sun exactly on the
     * horizon cannot ask for an unbounded box) and clamps the result here, so a very low sun
     * still gathers more casters without the near plane reaching to infinity. Never allowed
     * below `shadow_distance` itself. RUNTIME.
     */
    float    shadow_caster_reach_max = 500.0f;
    bool     soft_shadows           = true;  /**< false = single hard depth compare (the pre-existing look). */
    /**
     * @brief Directional PCF penumbra radius in WORLD units, not texels. Converted to a
     *        texel count every frame against the ortho box actually in effect (see
     *        update_dir_shadow_matrix_()), so the penumbra stays visually constant in world
     *        units even as that box refits to the camera -- a fixed texel-count radius would
     *        otherwise shrink to imperceptible on a scene-spanning box and grow huge on a
     *        tight one. Ignored when soft_shadows is false.
     */
    float    shadow_softness        = 0.15f;
    /**
     * @brief Point-light PCF penumbra radius, in cube-face TEXELS. Clamped to 8; also sizes
     *        each face's guard band (radius + 2 texels widened field of view), so the kernel
     *        never reads across into the next face of the local shadow atlas. Ignored when
     *        soft_shadows is false.
     */
    float    point_shadow_softness  = 3.0f;
    /**
     * @brief Spot-light PCF penumbra radius in WORLD units, same convention as
     *        shadow_softness above. The spot map is a perspective projection, so its
     *        world-per-texel scale varies with each receiver's distance from the light;
     *        the conversion to a texel radius therefore happens PER PIXEL in
     *        gfx_local_shadow() (gfx/local_shadow.glsl) against the texel size at that
     *        receiver's depth. Clamped to shadow_pcf_max_texels, matching the directional
     *        radius. Ignored when soft_shadows is false.
     */
    float    spot_shadow_softness   = 0.15f;
    uint32_t shadow_pcf_samples     = 24;    /**< Vogel disk taps for directional soft shadows; clamped to 1..32, the kernel's own hard limit. */
    /**
     * PCSS contact hardening for the directional shadow (Unity HDRP's "High Quality"
     * shadow filtering): a blocker search drives the Vogel-PCF radius per pixel, so a
     * shadow is sharp where it meets its caster and widens with occluder distance,
     * instead of one constant `shadow_softness` width everywhere. Requires
     * soft_shadows; `shadow_softness` becomes the penumbra's MAXIMUM. Runtime toggle
     * (UBO fields only). Costs 8 extra depth reads per shadowed pixel, minus the
     * fully-lit early-out on open ground.
     */
    bool     shadow_pcss_enabled    = false;
    /**
     * Sun angular size for PCSS, as tan(angular radius): the penumbra grows by this
     * many world units per world unit of blocker-to-receiver gap. The real sun is
     * ~0.005; stylized scenes usually want it larger. Ignored unless
     * shadow_pcss_enabled.
     */
    float    shadow_pcss_light_size = 0.02f;
    /** PCSS blocker-search radius, in shadow-map texels; clamped to 1..16. */
    float    shadow_pcss_search_texels = 8.0f;
    /**
     * PCSS blocker-search tap count; clamped to 1..16. Set by `shadow_quality`. This is the
     * dial that actually costs, and it is separate from shadow_pcf_samples: the search runs
     * on every shadowed pixel (including the fully-lit ones it then early-outs on), while the
     * penumbra filter only runs where blockers were found.
     */
    uint32_t shadow_pcss_taps       = 8;
    /**
     * Screen-space contact shadows (Unity HDRP's feature of the same name): a short
     * per-pixel march through the G-buffer toward the sun, max()-combined with the
     * shadow map's result. Catches the few-centimetre contact occlusion the
     * normal-offset bias necessarily recedes from -- the gap at every object's base.
     * Deferred (directional light) only. Independent of shadows_enabled: with the
     * shadow maps off the march is the only directional occlusion term, which gives
     * a contact-only view of the effect. All four fields are runtime.
     *
     * Follows soft_shadows: when on, the march averages several rays across the sun's
     * angular cone (sized from shadow_pcss_light_size) for a PCSS-style penumbra that
     * is sharp at the contact point and softens with blocker distance; when off, a
     * single ray gives a hard edge.
     */
    bool     contact_shadows_enabled  = false;
    float    contact_shadow_length    = 0.5f;  /**< March length in world units. */
    float    contact_shadow_strength  = 1.0f;  /**< Occlusion strength of a contact hit, 0..1. */
    float    contact_shadow_thickness = 0.15f; /**< Depth tolerance in world units -- how thick a
                                                 screen-space occluder is assumed to be behind
                                                 its visible surface. */
    int      contact_shadow_steps     = 8;     /**< March steps; clamped to 1..24. Set by `shadow_quality` --
                                                 this is a per-pixel screen-space march, so the step count is
                                                 the feature's whole cost. */
    /**
     * Accumulate the contact-shadow march across frames, the way `ssao_temporal_enabled` and
     * `ssr_temporal_enabled` do for theirs. Off makes ContactShadowPass's resolve a passthrough
     * of the current frame, which is what an A/B capture needs: with it on, the march's input
     * moves with the TAA sub-pixel jitter, so the running average is not periodic in the jitter
     * cycle and two captures a cycle apart are not the same frame.
     */
    bool     contact_shadow_temporal_enabled = true;
    /**
     * Accumulation depth of the contact-shadow temporal resolve, on the same converging
     * `1/(N+1)` schedule (and against the same shared per-pixel count) as
     * `ssao_temporal_frames` and `ssr_temporal_frames`. Shallower than either: a contact
     * shadow is a thin, high-contrast, geometrically local feature, so deep accumulation
     * trades its crispness for stability faster than the other two do.
     */
    int      contact_shadow_temporal_frames = 16;

    // --- Outline ---
    /**
     * Which surfaces the outline draws on. `all` (the default) outlines every depth/normal
     * discontinuity in the frame. `toon` restricts it to materials that asked for one
     * (PBRMaterial::toon_outline), so a stylized prop can carry a line while the rest of the
     * scene stays clean. A string rather than an enum for the same reason `debug_view` is one:
     * it is authored in config.yaml and switched at runtime. Unknown values read as `all`.
     */
    std::string outline_mode    = "all";
    float     outline_thickness = 1.0f;     /**< In low-resolution texels, rounded to whole steps. */
    /**
     * How much world one render texel may span before interior CREASES stop being inked, in
     * world units. 0 (the default) inks every crease at any distance, as the outline always
     * has.
     *
     * A pen keeps one line weight and draws LESS as a subject recedes; it does not thin its
     * nib. Without this, a character fifteen pixels tall has a normal fold under very nearly
     * every texel, so every one of them inks and the figure fills in solid -- the zoomed-out
     * "black smudge". Raising this drops interior detail with distance while leaving the
     * silhouette a crisp `outline_thickness` line, so the figure stays readable.
     *
     * Expressed per TEXEL rather than as a view distance so one authored value survives a
     * change of fov, of render resolution, or of the scale a scene is built at. A rough guide:
     * the span at distance z is `z * 2 * tan(fov/2) / render_height`, so on a 1080-tall render
     * at 50 degrees fov, 0.02 reaches its half-strength point around 23 world units out.
     */
    float     outline_crease_fade = 0.0f;
    /**
     * How much of the ink contour is removed from a surface seen THROUGH a nearer
     * transparent one -- underwater, behind glass -- as a fraction, 0..1. <= 0 (the default)
     * outlines every surface regardless of what is in front of it. 1 removes the contour
     * from submerged geometry entirely, leaving only the water's own edge drawn.
     *
     * A pen draws the waterline, not the outline of every rock on the bed: a submerged shape
     * is seen through a refracting surface, and a hard contour on it reads as sitting on top
     * of the water rather than under it. The water surface itself is unaffected -- it is the
     * nearest surface, not one seen through anything.
     *
     * Decided from the transparent pass's coverage attachment (the nearest transparent
     * surface's reciprocal camera distance per pixel), compared against the opaque depth, so
     * it costs one texture fetch and names no specific material or water body.
     */
    float     outline_through_water = 0.0f;
    /**
     * Also the crosshatch's ink colour (see the Hatching block below): hatching and the
     * outline are the same pen, and sharing one colour field is what keeps stylize.frag's
     * push-constant block inside Vulkan's guaranteed 128-byte budget. So this is read
     * whenever hatch_strength > 0 as well as whenever outline_thickness > 0 -- the one
     * place this file's "every stylize key is independent" convention bends.
     */
    glm::vec4 outline_color     = glm::vec4(0.05f, 0.04f, 0.08f, 1.0f);
    float     depth_threshold   = 0.02f;    /**< Relative depth step (fraction of the fragment's own view-space distance) that counts as an edge; scale-invariant, so one value works at any camera distance. */
    float     normal_threshold  = 0.75f;

    // --- X-ray (see-through silhouette) ---
    /**
     * What an occluded `XraySubject` is drawn as. `silhouette` (the default) fills its hidden
     * area flat; `outline` draws only a line around its whole shape, so the geometry behind
     * stays readable; `both` fills and lines it. A string rather than an enum for the same
     * reason `outline_mode` is one: it is authored in a scene's settings and switched at
     * runtime. Unknown values read as `silhouette`.
     *
     * Whichever it is, every subject mesh in the scene merges into ONE shape -- they all draw
     * into the same coverage mask, so a player plus the armour and effects parented to them
     * read as a single silhouette with a single outline, never as stacked cut-outs.
     */
    std::string xray_mode      = "silhouette";
    /** The silhouette/outline colour; `a` is how far it is blended over the scene. */
    glm::vec4 xray_color       = glm::vec4(0.25f, 0.80f, 1.0f, 0.65f);
    float     xray_thickness   = 2.0f;      /**< Outline width in low-resolution texels. */
    /**
     * How much deeper-hidden parts of the subject fade out, 0..1. 0 draws the whole hidden
     * area at one strength. Higher values dim it with the distance between the subject and
     * the surface covering it, so a player just behind a wall reads stronger than one far
     * behind a hill -- the cue that tells a player how far in they have walked.
     */
    float     xray_depth_fade  = 0.0f;

    // --- Palette ---
    std::string palette_path;                 /**< Empty disables palette quantization. */

    // --- Dither ---
    float dither_strength = 0.0f;             /**< 0 disables ordered dithering. */

    // --- Hatching (pen and ink) ---
    /**
     * Pen-and-ink crosshatch strokes, keyed to the image's own display-referred tone --
     * darker regions ink progressively more and wider strokes. See hatch_enabled above
     * and stylize.frag's hatch_coverage() for the full account. Unlike outline_mode,
     * this is a real enum rather than a plain string: HatchSpace has exactly two values
     * and nothing authors it dynamically the way a scene's debug_view does.
     */
    std::string hatch_space     = "screen";   /**< "screen" | "surface"; see parse_hatch_space(). */
    float hatch_strength        = 0.85f;      /**< 0 disables hatching; independent of hatch_enabled. */
    float hatch_scale           = 5.0f;       /**< Stroke period, in render pixels. Clamped to >= 2. */
    float hatch_angle_deg       = 35.0f;      /**< Layer 0's angle; layers 1/2 are offset internally. */
    int   hatch_layers          = 2;          /**< Crossing stroke passes, 1..3; each engages over a darker third of the range. */
    float hatch_threshold       = 0.45f;      /**< Display-referred luma at/above which nothing hatches. */
    float hatch_softness        = 0.0f;       /**< Extra stroke-edge AA, in multiples of one pixel. */
    /**
     * `hatch_threshold` for surfaces whose material is **not** toon-banded; <= 0 (the
     * default) gives every surface the one `hatch_threshold`.
     *
     * The two kinds of surface want the hatch keyed differently. A toon subject is banded,
     * so its strokes land on flat steps and read as drawn shading. A PBR ground is one long
     * smooth ramp, and a threshold tuned for the subject puts its whole mid-tone under the
     * cutoff -- so the entire landscape hatches and stops reading as ground at all. Setting
     * this well below `hatch_threshold` keeps the ink on that ground only where it is
     * genuinely dark, which in practice means shadows cast onto it.
     *
     * Decided from the same per-material toon code `outline_mode` reads (the G-buffer's
     * emissive alpha, bits 0-2: 0 is PBR shading), so a material opts in by being toon-
     * banded rather than by naming the terrain. Background pixels are not surfaces and keep
     * `hatch_threshold` -- a hatched sky is as deliberate here as a hatched rock.
     */
    float hatch_pbr_threshold   = 0.0f;

    // --- Paper ---
    /**
     * Strength of the paper's tooth as a fraction of ink COVERAGE (hatch strokes and the
     * outline), not a colour offset -- a stroke skips where a fibre stands proud and
     * pools in the hollow beside it, the way a nib's edge breaks up on rough paper. Bare
     * paper the pen never touched is never perturbed by it, so this has no effect where
     * hatch_strength and outline_thickness are both 0, and it never speckles a flat,
     * uninked region on its way into the palette quantizer. 0 disables it.
     */
    float paper_strength = 0.0f;
    /**
     * Displaces the ink contour's whole evaluation by a static screen-space noise
     * field, in texels, so a mathematically exact edge reads as hand-inked. 0 disables
     * it. Crawls under camera motion (the field is screen-locked), so this defaults to
     * 0 for anything but a still.
     */
    float outline_wobble = 0.0f;

    /**
     * Texel-AA sampling for hard-edged material textures (STARTUP-FIXED: chooses the
     * TextureLoader's sampler at construction). True binds them LINEAR
     * (SamplerDesc::pixel_art_smooth()) and gbuffer.frag sharpens UVs with
     * gfx_texel_aa_uv(), which keeps texel interiors as flat and hard-edged as point
     * sampling while blending each texel boundary over exactly one screen pixel -- the
     * fix for magnified texels crawling/shimmering whenever the camera moves sub-pixel.
     * False restores raw NEAREST point sampling.
     */
    bool texel_aa = true;

    // --- SSAO ---
    float ssao_radius           = 0.5f;
    float ssao_bias             = 0.025f;
    float ssao_power            = 1.5f;
    int   ssao_slices           = 2;   ///< Horizon slices per pixel while the camera moves (ssao.frag).
    int   ssao_steps            = 8;   ///< March steps per slice direction while the camera moves.
    /**
     * Upper clamp on the horizon march's screen-space extent, in render-target pixels
     * (Unity HDRP's "Maximum Radius in Pixels": 40 medium, 80 high). Caps the cost and
     * the screen-space reach of near-camera geometry regardless of ssao_radius.
     */
    float ssao_max_radius_px    = 80.0f;
    /**
     * How much occlusion darkens direct lighting (Unity HDRP's Direct Lighting
     * Strength, toy_lighting.frag): 0 = occlusion affects indirect only.
     */
    float ssao_direct_lighting_strength = 0.25f;
    /**
     * World-space plane-distance tolerance of the blur's bilateral weight, per dilation
     * unit (ssao_blur.frag). Tracks the geometry's step scale (what depth gap separates
     * two surfaces), independent of ssao_radius: coupling it to the gather radius made a
     * wider radius silently blend AO across terrace faces the kernel should reject.
     */
    float ssao_blur_plane_sigma = 0.375f;
    /**
     * Run the AO estimate, temporal resolve and blur at half resolution per axis (a quarter of
     * the pixels), then upsample to full resolution with the depth/normal-aware filter the SSR
     * composite uses -- Unity HDRP's and Unreal's default AO setup. The march keeps its
     * full-resolution footprint; AO comes out very slightly softer. Startup-fixed (sizes targets).
     */
    bool  ssao_half_res = true;
    /**
     * Lighter bilateral blur: 4x4 taps over the 8x8 kernel's footprint (a quarter of the
     * fetches), and the motion dilation capped at half the default so a pan cannot spread the
     * taps across a cache-hostile 40 px square. false = the original 8x8 kernel. RUNTIME.
     */
    bool  ssao_blur_light = true;
    bool  ssao_temporal_enabled = true;
    /**
     * Accumulation depth of the temporal resolve: each pixel averages this many frames of the
     * continuously-jittered estimate (blending frame N at 1/(N+1)) before switching to a
     * fixed-rate running average. 8 is Unreal's GTAO temporal filter (a ~0.1 history blend):
     * with the G-buffer's per-object motion vectors reprojecting history exactly, a short
     * window is enough for stability, and it keeps AO responding to moving objects within a
     * handful of frames instead of trailing behind them.
     */
    int   ssao_temporal_frames  = 8;
    /**
     * Variance-clip half-width of the AO temporal resolve, in standard deviations of the
     * current 3x3 raw neighbourhood (same idea as ssr_temporal_gamma / taa_variance_gamma):
     * reprojected history outside mean +- gamma*sigma is clamped to that band, which is what
     * stops occlusion an object cast before it moved from lingering. Lower = less ghosting,
     * more noise under motion. RUNTIME.
     */
    float ssao_temporal_gamma   = 1.0f;
    /**
     * Unreal's AO "Intensity": the lighting composite reads mix(1, ao, intensity), so 0
     * disables the darkening entirely and 1 applies the resolved AO as is. RUNTIME.
     */
    float ssao_intensity        = 1.0f;

    // --- SSR + SSGI ---
    float ssr_max_distance     = 30.0f;
    int   ssr_max_iterations   = 64;
    float ssr_thickness        = 0.08f;
    float ssr_thickness_scale  = 0.02f;
    float ssr_bias_texels      = 3.5f;
    /**
     * Roughness above which a surface stops tracing. 1.0 = everything traces, so rough surfaces
     * still feed the SSGI bounce.
     *
     * Worth knowing before tuning it: the composite does not *add* the reflection, it
     * **replaces** the env/sky specular with it --
     * `scene_color + (ssr_specular - confidence * ind.value) * ao_spec` in
     * `gfx/ssr_composite_body.glsl`. Roughness past the cutoff fades confidence to 0, which skips
     * that subtraction and leaves the analytic sky term standing, and this engine has no
     * reflection probes to hand those surfaces to (`indirect_hooks.glsl`'s
     * `hook_env_specular()` returns the sky gradient unmodified). Measured on terrain_demo,
     * though, 1.0 vs 0.6 moves whole-frame saturation by 0.002 -- the handover is not the visible
     * lever it looks like on paper.
     */
    float ssr_roughness_cutoff = 1.0f;
    int   ssr_start_mip        = 0;
    int   ssr_min_mip0_steps   = 1;
    bool  ssr_temporal_enabled = true;
    /**
     * Accumulation depth of the SSR temporal resolve: each pixel averages this many frames of
     * the stochastically-jittered trace (blending frame N at 1/(N+1), against the shared
     * per-pixel count TemporalHistoryPass publishes) before switching to a fixed-rate running
     * average. Deeper = quieter reflections in motion, slower response to genuine change.
     * Same knob and same schedule as `ssao_temporal_frames`.
     */
    int   ssr_temporal_frames  = 32;
    /**
     * Accumulation depth of the traced-SSGI bounce's temporal resolve. Deeper than
     * `ssr_temporal_frames` on purpose: one cosine-hemisphere ray per pixel has far higher
     * variance than a near-mirror reflection ray, and a diffuse bounce is low-frequency enough
     * that the extra lag is invisible.
     */
    int   ssgi_temporal_frames = 48;
    /**
     * Fallback exponential-blend weight on history, used only where the shared accumulation
     * count is unavailable (a consumer bound to TemporalHistoryPass's 1x1 neutral texture, i.e.
     * a frame where that pass never ran). The converging `*_temporal_frames` average above is
     * what the shipped path uses.
     */
    float ssr_temporal_blend   = 0.85f;
    float ssr_blur_radius      = 0.5f;  /**< World-space sigma for the spatial SSR denoise (ssr_blur.frag). */
    bool  ssr_blur_light       = true;  /**< 3x3 SSR denoise footprint instead of 5x5 (a third of the reads). */
    bool  ssr_blur_zero_skip   = true;  /**< Skip the SSR denoise kernel where its whole footprint is zero (exact). */
    /**
     * Scale on the GGX lobe the reflection rays are importance-sampled from (visible-normal
     * sampling, Heitz 2018): 1 = the physical lobe for each pixel's roughness, smaller values
     * narrow it toward the mirror direction. 0 traces the single deterministic mirror ray. RUNTIME.
     */
    float ssr_jitter           = 1.0f;
    /**
     * GGX-sampled rays traced per SSR pixel and averaged before the temporal resolve (Unreal's
     * per-quality ray count). Each costs a full trace, so it scales ssr.trace linearly; the
     * resolve's accumulation already averages one ray a frame, so 1 is the right default.
     * Set by ssr_quality (Ultra 2). Clamped to [1, 8]. RUNTIME.
     */
    int   ssr_rays_per_pixel   = 1;
    /**
     * How much of the GGX cone the hit-colour lookup prefilters through the scene-colour mips,
     * on top of the ray footprint. With importance-sampled rays the lobe is already resolved by
     * the rays themselves and the temporal average, so the full cone would blur twice; 0.5 keeps
     * just enough prefiltering to hide the per-frame noise. 1 = the full-cone lookup. RUNTIME.
     */
    float ssr_cone_prefilter   = 0.5f;
    /**
     * Let a ray that has passed behind thin geometry at the finest Hi-Z level take growing
     * strides (2, 4, ... 16 texels) instead of crawling one texel per iteration until its
     * budget runs out. RUNTIME.
     */
    bool  ssr_skip_behind      = false;
    /**
     * Trace SSR and SSGI at half the render resolution per axis (a quarter of the rays); the
     * composite upsamples with a depth/normal-aware filter (gfx/ssr_composite_body.glsl), so
     * geometry edges stay sharp and only the reflections themselves soften slightly. Cuts the
     * trace, resolve and blur passes of both chains ~4x. Startup-fixed: it sizes targets.
     */
    bool  ssr_half_res         = true;
    /**
     * The traced-SSGI chain runs at the SSR trace resolution divided by this per axis (1 = the
     * same resolution, 2 = a quarter of its pixels). The bounce is low-frequency, so the lower
     * tiers trade a little edge definition in the bounce for a large cut in its trace, resolve
     * and denoise. Set by ssgi_quality (Low/Medium 2, High/Ultra 1). Startup-fixed: it sizes
     * targets.
     */
    int   ssgi_resolution_scale = 1;
    /**
     * Skip the SSR trace for pixels whose reflection could add almost nothing: the specular
     * weight the composite would apply (split-sum GGX, Fresnel) times the trace's own
     * roughness and direction fades, all known before marching, below ssr_skip_threshold.
     * On rough dielectrics (most terrain) that is nearly every pixel. SSGI is unaffected --
     * it has its own trace. false = trace every pixel the roughness cutoff admits. RUNTIME.
     */
    bool  ssr_skip_negligible  = true;
    float ssr_skip_threshold   = 0.02f; /**< Weight below which ssr_skip_negligible skips the trace. */
    float ssr_temporal_gamma   = 2.0f;  /**< Variance-clipping width for the SSR temporal resolve,
                                              in std deviations of the 3x3 neighbourhood. */
    /**
     * Traced SSGI: the composite's diffuse-bounce term reads a real cosine-hemisphere
     * Hi-Z trace (ssgi.frag, one ray per pixel per frame, temporally resolved through
     * the same variance-clipped resolve as SSR) instead of its single normal-offset
     * mip tap -- directional colour bleed rather than a uniform lift. STARTUP-FIXED
     * (builds a pipeline and binds the composite's u_ssgi_map descriptor); the
     * intensity dial stays `indirect.ssgi_intensity` either way, so 0 still disables
     * the whole term at runtime. Meaningless without ssr_enabled.
     */
    bool  ssgi_traced          = true;
    float ssgi_max_distance    = 8.0f;  /**< World-space ray length for the traced-SSGI march;
                                              the specular trace keeps its own ssr_max_distance. */
    /**
     * Hi-Z iteration budget for the traced-SSGI march, set by `ssgi_quality`. Its own knob
     * rather than a share of ssr_max_iterations, because the two marches want very different
     * budgets: an SSGI ray is short (ssgi_max_distance, ~8 m) and its hit feeds a wide
     * cone-mip lookup, so it converges in far fewer steps than a mirror reflection running
     * out to ssr_max_distance.
     */
    int   ssgi_max_iterations  = 32;
    /**
     * World-space sigma for the traced-SSGI spatial denoise. Wider than ssr_blur_radius
     * on purpose: one hemisphere ray per pixel is far noisier than a near-mirror ray, and
     * a diffuse bounce is low-frequency enough that a wide kernel costs it no real detail.
     * Too low and the image keeps visibly settling for several frames after the camera stops.
     */
    float ssgi_blur_radius     = 1.0f;
    bool  ssgi_blur_light      = true;  /**< 3x3 SSGI denoise footprint instead of 5x5 (a third of the reads). */

    /**
     * Additive glow from a dedicated BloomPass pyramid (bright-pass threshold -> multi-tap
     * downsample -> tent-filter upsample+combine -- see gfxcoopa's bloom_pass.h), sourced
     * from the FINAL pre-tonemap HDR image (after fog, translucency, underwater and
     * volumetrics) -- the same image stylize_pass_ itself reads, so SSR
     * reflections, transparent geometry and fog all bloom too.
     *
     * An independent pyramid with its own construction-fixed descriptors, deliberately not a
     * reuse of SSR's mip chain: sharing that would tie bloom's availability to SSR being on,
     * and its hard 2x2 `texelFetch` box downsample has no sub-texel interpolation, so the
     * sampled brightness pops discretely as the camera moves. Every kernel here is a smooth
     * multi-tap `texture()` read. Needing no per-frame rebind, it also costs no device wait.
     *
     * bloom_enabled is startup-fixed (the descriptor binding it controls is decided once at
     * construction); bloom_intensity <= 0 is a genuine per-frame no-op either way.
     */
    bool  bloom_enabled   = false;
    float bloom_threshold = 1.0f;   /**< Brightness (max3 of RGB) below which nothing glows. 1.0 = "brighter than white". */
    float bloom_soft_knee = 0.5f;   /**< 0..1 fraction of bloom_threshold the quadratic knee spans; 0 = hard cutoff (pops). */
    float bloom_intensity = 1.0f;   /**< Final multiplier on the composited glow; <= 0 disables. */
    float bloom_scatter   = 0.7f;   /**< Per-level blend toward the coarser tent; Unity URP's Bloom "Scatter". Higher = wider, softer halo. */
    float bloom_radius    = 1.0f;   /**< Tent-filter width multiplier on the upsample; > 1 widens further at a small cost in sharpness. */
    float bloom_clamp     = 20.0f;  /**< Per-tap HDR ceiling applied before thresholding; suppresses single-texel fireflies. */

    // --- Fog (gfx/fog.glsl; gfxcoopa's FogPass for the opaque scene) ---
    // Exponential height fog: `fog_density` extinction per metre at and below fog_height_base,
    // thinning as exp(-(z - base) / fog_height_falloff) above it (falloff <= 0: uniform fog).
    // Transmittance over a view ray is exp(-optical depth), integrated in closed form.
    int       fog_mode             = 1;      /**< 1 Exponential (height fog), 0 Linear (a plain distance ramp).
                                                  A 2 (Exp2) is accepted and loads as 1. */
    float     fog_density          = 0.02f;  /**< Extinction per metre at/below the height base. */
    float     fog_linear_start     = 5.0f;   /**< Linear mode only: distance fog starts. */
    float     fog_linear_end       = 60.0f;  /**< Linear mode only: distance fog reaches max_opacity. */
    glm::vec3 fog_color            = glm::vec3(0.55f, 0.62f, 0.72f); /**< In-scatter colour. */
    float     fog_height_base      = 0.0f;   /**< World Z (engine is Z-up) of full density; constant below it. On a curved world (`env::WorldFrame`), the height above its sphere. */
    float     fog_height_falloff   = 0.0f;   /**< Metres over which density drops by e above the base; <= 0 = uniform. */
    float     fog_sky_blend        = 0.0f;   /**< 0 = flat fog_color, 1 = fully blended toward the sky gradient. */
    float     fog_sun_amount       = 0.0f;   /**< Directional (Henyey-Greenstein) sun in-scatter strength; 0 disables. */
    float     fog_sun_anisotropy   = 0.7f;   /**< HG g; 0 isotropic, close to 1 = tight forward scatter toward the sun. */
    float     fog_sun_start_distance = 0.0f; /**< Distance the directional sun in-scatter starts at. */
    float     fog_max_opacity      = 1.0f;   /**< Ceiling on how much fog can occlude the scene (1 = fully opaque). */
    float     fog_start_distance   = 0.0f;   /**< No fog nearer than this. */
    float     fog_cutoff_distance  = 0.0f;   /**< Fog stops accumulating past this distance; 0 = no cutoff. */
    float     fog_sky_distance     = 1000.0f;/**< Distance sky pixels integrate to. With height fog the horizon fogs
                                                  and the zenith stays clear on its own. */

    /**
     * Lying snow (0..1) every opaque surface shows on its open, up-facing parts -- see
     * gfx/surface/snow.glsl. Negative (the default): the scene's weather decides
     * (WeatherState::snow_cover, none without weather). 0..1 forces it, for scenes without
     * weather and for tests. Runtime.
     */
    float     snow_cover_override = -1.0f;

    // --- Volumetrics (raymarched LOCAL volumes; see gfxcoopa's VolumetricsPass) ---
    // Only genuinely SHARED march settings live here. Everything about how a volume
    // looks -- density, noise, advection, colour -- is per-volume and lives on
    // VolumeComponent in the scene, because volumes are local by definition.
    int   volumetrics_step_count     = 48;    /**< Raymarch steps. The primary perf knob, and what resolves
                                                thin ribbons; the start offset is dithered per pixel and per
                                                frame, so TAA recovers much of what a low count costs. */
    float volumetrics_max_distance   = 40.0f; /**< Distance the march stops at. */
    /**
     * Divisor on render resolution for the march (1 = full, 2 = half, 4 = quarter per
     * axis). The march is the expensive half of VolumetricsPass and a low-frequency medium
     * loses little at reduced resolution: the full-resolution composite upsamples it with
     * a depth-aware filter, so geometry silhouettes stay sharp through the haze. Each step
     * of the divisor cuts march cost ~4x. Startup-fixed: it sizes a target.
     */
    uint32_t volumetrics_resolution_scale = 2;
    /**
     * How the local volumes are resolved. Startup-fixed (it selects passes and targets):
     *   "froxel"   -- the Unreal/HDRP technique: density and lighting evaluated once per froxel
     *                 of a camera-aligned grid, temporally reprojected, integrated per column,
     *                 one lookup per pixel (gfxcoopa's FroxelVolumetricsPass). Cost follows the
     *                 grid, not the screen or a step count; thin features soften to the grid.
     *   "raymarch" -- per-pixel march at 1/volumetrics_resolution_scale resolution with
     *                 volumetrics_step_count steps (VolumetricsPass). Sharper, much costlier.
     */
    std::string volumetrics_mode = "froxel";
    uint32_t volumetrics_froxel_tile   = 8;    /**< Render pixels per froxel, each axis. Startup-fixed. */
    uint32_t volumetrics_froxel_slices = 64;   /**< Depth slices along the view ray. Startup-fixed. */
    float    volumetrics_froxel_history = 0.9f; /**< Temporal reprojection weight (0 = none). RUNTIME. */
    /** Samples taken by a froxel whose history was rejected (newly revealed by camera motion),
     *  so it does not start as one raw sample. 1 = no supersampling. RUNTIME. */
    uint32_t volumetrics_froxel_miss_samples = 4;
    /**
     * Fit the grid's near and far to the live volumes instead of spanning 0.1 ..
     * `volumetrics_max_distance`. RUNTIME (it only changes UBO contents).
     *
     * The slices are spread exponentially over whatever range the grid covers, so the range is
     * what sets a slice's length: over 0.1 .. 4000 each slice is 18% longer than the last and one
     * spans ~0.15 x its own distance, which at a few hundred units out is tens of world units --
     * while the first slice is 0.018 units long and describes air nobody is looking at. Fitting
     * the range to where the volumes actually are spends the same 64 slices on the medium.
     * `volumetrics_max_distance` still caps the far end.
     */
    bool volumetrics_froxel_fit = true;
    /**
     * Points the medium is averaged over inside one slice: 0 picks per froxel from the slice's
     * own length against the finest feature among the live volumes, 1 is a single point. RUNTIME.
     *
     * A slice's output is `1 - exp(-sigma * dt)`, convex in sigma, so a long slice sampled at one
     * point integrates DIMMER over time than the medium really is -- which is why a thin shell far
     * from the camera stays dull however its density is tuned. Costs only the inject pass, and
     * only where a slice is long next to the medium's own detail.
     */
    uint32_t volumetrics_froxel_slice_samples = 0;
    /**
     * Blur each slice of the grid across its own froxels before integrating it, the counterpart
     * of HDRP's gaussian denoise of its volumetric buffer. STARTUP-FIXED (it adds a target and a
     * render pass).
     *
     * A froxel converges to the mean over its OWN footprint, so where the medium changes sharply
     * from one to the next the grid's 8-pixel cell structure survives the composite's bilinear
     * lookup. Fitting the grid (`volumetrics_froxel_fit`) is what removes most of that; this
     * takes the remainder, at one extra pass over the grid. Only across a slice, never between
     * slices -- each froxel is already integrated over its own length.
     */
    bool volumetrics_froxel_filter = true;
    /** Per-pixel jitter of the composite's grid lookup, in froxels / slices (0 = off). Breaks
     *  up the froxel cell pattern for TAA to resolve; ignored unless aa_mode == "taa". Off by
     *  default: with centre-reprojected history the cells do not show in the kitchen_sink test scene, and
     *  the dither TAA leaves behind measured as slightly MORE flicker. RUNTIME. */
    float    volumetrics_froxel_lookup_jitter = 0.0f;
    float volumetrics_max_opacity    = 0.85f; /**< Ceiling on how much volumetrics can occlude the scene. */
    float volumetrics_sun_anisotropy = 0.6f;  /**< HG g; 0 isotropic, close to 1 = tight forward scatter.
                                                Shared, not per-volume: it is a property of the light's
                                                phase function, not of which medium a sample sits in. */
    /**
     * Shadow the march's sun in-scatter term with the directional shadow map (one
     * hardware-PCF tap per step), producing visible light shafts where geometry
     * occludes a volume. A RUNTIME toggle -- it only gates a UBO flag; the shadow
     * maps themselves are always bound (VolumetricsPass::set_shadow_images). The
     * GLOBAL fog term stays analytic and unshadowed by design: it has no march to
     * sample along, so god rays are a volumetrics feature, not a fog one.
     */
    bool  volumetrics_shadows_enabled = true;
    /**
     * End a march ray on the nearest TRANSPARENT surface when no opaque geometry lies
     * behind it, instead of running the ray to `volumetrics_max_distance`.
     *
     * Transparents are depth-TESTED but never depth-written and never touch the G-buffer,
     * so on a pixel one covers with nothing opaque behind it the march still reads "sky"
     * and integrates the volume's full crossing on top of a surface that is already drawn --
     * and already opaque. `TransparentPass`'s coverage attachment is the missing distance
     * (`cloud_composite.frag` reads it for the same reason); this binds it to the march and
     * both composite paths.
     *
     * Off by default: it only moves pixels where a transparent surface covers a sky pixel
     * inside a volume, so most worlds never see it, and leaving the default alone keeps
     * every existing scene rendering exactly as it did. A world whose water is routinely
     * seen against open sky wants it on.
     */
    bool  volumetrics_clip_to_transparent = false;
    /**
     * Strength of point/spot light in-scatter into local volumes (the closest
     * MAX_SCATTER_LIGHTS lights are fed to the march each frame); 0 skips the
     * per-step light loop entirely. Each volume's own `sun_amount` scales its
     * response to these lights exactly as it scales its response to the sun.
     */
    float volumetrics_light_scatter  = 1.0f;
    /**
     * How many point/spot lights may in-scatter into the march, set by
     * `volumetrics_quality` and capped at MAX_SCATTER_LIGHTS (4). The nearest to the camera
     * win. This multiplies against volumetrics_step_count -- every light is evaluated at
     * every step of every pixel -- so it is the second real cost dial of the pass, and 0
     * leaves the (much cheaper) sun-shaft term running on its own.
     */
    int   volumetrics_max_scatter_lights = 4;

    // --- Mesh visibility (frustum culling, batching and LOD; see toyengine/render/visibility.h) ---
    /**
     * Global multiplier on every renderer's projected screen size before LOD selection:
     * > 1 keeps detail longer, < 1 switches to coarser levels sooner. Meshes without a
     * `lods` block are unaffected (they have only LOD 0). RUNTIME.
     *
     * Set by `mesh_lod_quality` unless written explicitly; see that field for the measurements
     * its tiers come from.
     */
    float mesh_lod_bias = 1.0f;
    /**
     * The tier `mesh_lod_bias` comes from: how far out a mesh keeps each of its LOD levels.
     *
     * This is the dial for a world seen WHOLE. A streamed terrain's chunks cover a few percent
     * of the screen each at that range, so every one of them is drawing its coarsest level, and
     * the level a chunk draws is the only thing deciding how much of its shape survives.
     *
     * Measured on planetoy's `planet_demo` globe (a 652-unit radius, 1536 chunks, a 2/8/32-tile
     * `field` ladder) at 960x540, with the camera 3 radii out so the whole world is in frame:
     *
     * | bias | camera triangles | frame |
     * |------|------------------|-------|
     * | 0.6  |  340 k           |  5.7 ms |
     * | 1.0  |  552 k           |  6.1 ms |
     * | 1.5  | 1092 k           |  9.7 ms |
     * | 2.0  | 2647 k           | 19.0 ms |
     *
     * The cost is a staircase, not a line: each level of a `field` ladder is four times the one
     * below it, so a tier is cheap until the bias pushes a band of chunks over a threshold and
     * then jumps. It is also self-limiting close in -- past about 1.5 at a low orbit every
     * visible chunk already draws its finest available level and more bias buys nothing.
     *
     * An explicit `mesh_lod_bias` key overrides this, like every other `*_quality` tier.
     */
    RenderQuality mesh_lod_quality = RenderQuality::Medium;
    /**
     * A shadow caster whose bounds would cover fewer than this many texels of a shadow view
     * (a cascade tile, a cube face, the spot map) is skipped in that view -- tiny props in a
     * far cascade contribute nothing a filter could resolve. 0 disables. RUNTIME.
     */
    float shadow_min_caster_texels = 1.0f;

    /**
     * Diorama-style tilt-shift blur (Zelda: Link's Awakening [Switch] reference) -- see
     * gfxcoopa's TiltShiftPass. Unlike every other post effect here, it runs at DISPLAY
     * resolution, after the upscale: it's a lens effect layered on the final
     * image, not a pixel-grid effect, so running it at a low internal resolution would
     * quantize the blur kernel and the focus ramp to a handful of steps (see
     * TiltShiftPass's own file doc). The circle of confusion is a function of screen
     * position only (no depth sampling), so it stays exact under a separable
     * horizontal-then-vertical Gaussian with no silhouette bleeding.
     *
     * tilt_shift_enabled is a startup-fixed toggle (same policy as bloom_enabled/
     * fog_enabled): its descriptor binding -- whether upscale_pass_ reads
     * tilt_shift_pass_'s result or post_target_ directly -- is decided once at
     * construction from this flag's startup value.
     */
    bool  tilt_shift_enabled      = false;
    float tilt_shift_focus_center = 0.55f; /**< 0..1 screen position of the sharp band's centre (0 = top, at angle 0). */
    float tilt_shift_focus_width  = 0.18f; /**< 0..1 half-height of the fully-sharp band. */
    float tilt_shift_ramp_width   = 0.22f; /**< 0..1 distance the blur ramps in over, smoothstepped. */
    float tilt_shift_blur_top     = 1.0f;  /**< Strength multiplier on the "far" side of the band. */
    float tilt_shift_blur_bottom  = 0.7f;  /**< Strength multiplier on the "near" side of the band. */
    float tilt_shift_max_radius   = 6.0f;  /**< Blur radius in DISPLAY pixels at full strength. */
    float tilt_shift_angle        = 0.0f;  /**< Degrees; rotates the focus band off horizontal. */

    /**
     * Uniform backdrop blur behind glass UI panels (toy::ui::Context::glass()/glass_panel())
     * -- a `backdrop-filter: blur()` equivalent. Unlike tilt_shift above, this runs at RENDER
     * resolution divided by ui_backdrop_blur_downscale, not at the display/letterbox size: a
     * frosted panel has no focus-ramp structure to stair-step, so there is nothing display
     * resolution buys it, and running it smaller makes the result STARTUP-FIXED -- no resize
     * rebuild, unlike tilt_shift_pass_'s targets.
     *
     * ui_backdrop_blur_enabled and ui_backdrop_blur_downscale are both startup-fixed (same
     * policy as tilt_shift_enabled above): the first decides whether the pass, its two
     * targets and UiPass's "glass" pipeline variant exist at all, and the second sizes those
     * targets. ui_backdrop_blur_radius is a push constant, free every frame.
     *
     * This is a UI look, not a `*_quality` tier: no tier sets these, since a tier that did
     * would go inert the instant a project's config.yaml wrote one of these keys.
     */
    bool     ui_backdrop_blur_enabled   = false;
    float    ui_backdrop_blur_radius    = 8.0f; /**< Furthest blur tap, in RENDER pixels. */
    uint32_t ui_backdrop_blur_downscale = 2;    /**< Divides render_extent_ to size the blur targets; 1..4. */

    /**
     * @brief How much of the WHOLE frame is replaced by that same blurred image, 0..1 -- the
     *        "the interface is open, so the world behind it goes soft" post effect.
     *
     * A cross-fade, not a varying radius: the overlay composite mixes the sharp frame with the
     * blurred backdrop by this amount (ui_composite.frag), so 0 is the untouched frame, 1 is
     * fully blurred at ui_backdrop_blur_radius, and anything between is a fade. Free every
     * frame -- it is a push constant on a pass that already exists.
     *
     * Needs ui_backdrop_blur_enabled: the image mixed in is the backdrop blur's own result, so
     * with that off this is clamped to 0 rather than blurring through a second pass.
     *
     * This field is the BASELINE. A screen asks for the same effect per frame through
     * ImmScreen::set_scene_blur(), which Engine forwards to
     * ToyRenderPipeline::set_ui_scene_blur_request(); the frame uses whichever is larger, so a
     * scene can pin the world soft (a menu backdrop) without a screen, and a screen can fade it
     * in over a scene that left this at 0.
     */
    float    ui_scene_blur             = 0.0f;

    /**
     * Physically-based depth of field -- see gfxcoopa's DofPass. Unlike
     * tilt_shift above, this runs at RENDER resolution, on linear HDR, before
     * bloom_enabled's pyramid: the circle of confusion is a function of scene
     * DEPTH (a thin-lens formula from focal length/aperture/focus distance), and
     * defocused HDR highlights should bloom into real bokeh rather than DOF
     * blurring an already-tonemapped image. See DofPass's own file doc for why a
     * depth-driven CoC needs a single-pass gather rather than tilt_shift's
     * separable blur.
     *
     * dof_focal_length/dof_sensor_width <= 0 fall back to the active camera's
     * `lens`/`sensor_width` (CameraComponent) -- and a camera's own `aperture`/
     * `focus_distance` (also <= 0 = inherit) override dof_aperture/
     * dof_focus_distance below, so a scene can DOF one camera differently from
     * another without touching this global config.
     *
     * dof_focus_mode == "object" focuses on a named scene object instead of a fixed
     * distance: dof_focus_object gives its ':'-separated scene path (e.g.
     * "sdf_blob:sdf_blob_sphere", resolved via Scene::find_object_by_path()), and the
     * view-space depth of its Transform each frame becomes the focal plane. A camera's
     * own CameraComponent::focus_object (see that class's doc) overrides this field AND
     * self-activates object-focus mode for that camera even when dof_focus_mode here is
     * "manual" -- see ToyRenderPipeline::resolve_dof_focus_() for the exact precedence.
     * dof_focus_smoothing eases the focal plane toward a moving/retargeted object
     * (1/sec, like CameraController::follow_smoothing; <= 0 snaps instead) -- it applies
     * ONLY to object-focus mode, not orbit_target, which is already smoothed twice over
     * by CameraController's own follow_smoothing/movement_smoothing.
     *
     * dof_enabled is a startup-fixed toggle (same policy as bloom_enabled/
     * fog_enabled/tilt_shift_enabled above): its descriptor binding -- whether
     * bloom_pass_/stylize_pass_ read dof_pass_'s result or the pre-DOF
     * image directly -- is decided once at construction from this flag's
     * startup value. dof_focus_mode/object/smoothing (and debug_view, see that
     * enum's doc) are RUNTIME fields: they only change push constants (or which
     * scene object CPU code reads), not a descriptor binding, so they're safe to
     * change every frame.
     */
    bool        dof_enabled         = false;
    std::string dof_focus_mode      = "manual";  /**< manual | orbit_target | object. */
    std::string dof_focus_object    = "";        /**< ':'-separated scene path; used when dof_focus_mode == "object". Overridden by CameraComponent::focus_object. */
    float       dof_focus_smoothing = 8.0f;      /**< Focus-rack rate (1/sec) for object-focus mode; <= 0 snaps. */
    float       dof_focus_distance  = 8.0f;      /**< Metres; used when dof_focus_mode == "manual". */
    /** Extra forced-sharp half-depth in metres, added around the focal plane in EVERY focus
     *  mode. Deliberately non-physical: the thin-lens sharp band goes as F^2, so it collapses
     *  when the camera closes in and no aperture compensates -- see DofPass::Params::focus_range. */
    float       dof_focus_range     = 0.0f;
    /** Object focus also fits the forced-sharp band to the subject's own depth extent, so the
     *  whole subject stays sharp at any distance. See resolve_dof_focus_(). */
    bool        dof_focus_cover_object = true;
    /** Plain |CoC| multiplier (blur strength), applied before the dof_max_radius clamp.
     *  Separate from dof_focus_range (band WIDTH) and dof_max_radius (a safety ceiling). */
    float       dof_blur_scale      = 1.0f;
    float       dof_aperture        = 2.8f;      /**< f-stop; lower = shallower depth of field. */
    float       dof_focal_length    = 0.0f;      /**< mm; <= 0 takes the active camera's `lens`. */
    float       dof_sensor_width    = 0.0f;      /**< mm; <= 0 takes the active camera's `sensor_width`. */
    float       dof_max_radius      = 12.0f;     /**< |CoC| ceiling, in full-res pixels. */
    int         dof_sample_count    = 32;        /**< Spiral gather taps; clamped to [8, 48] in-shader. */
    int         dof_blade_count     = 0;         /**< < 3 = perfect disc bokeh; else an N-sided polygonal iris. */
    float       dof_blade_rotation  = 0.0f;      /**< Iris rotation, degrees. */

    /**
     * Velocity-buffer motion blur -- see toyengine/render/passes/motion_blur_pass.h. Runs on the
     * linear HDR image after fog/volumetrics and before DoF and bloom, so blurred highlights still
     * bloom; camera and object motion both come from the G-buffer velocity (G4), the sky's from the
     * camera alone. A camera opts out with CameraComponent::motion_blur = false (the editor's
     * viewport camera does).
     *
     * RUNTIME, every field: the pass is always built and blurs in place into the image downstream
     * passes already read, so `motion_blur` only decides whether it is recorded. Off records
     * nothing -- zero cost and a byte-identical frame.
     */
    bool  motion_blur           = false;
    float motion_blur_intensity = 0.5f;   /**< Shutter fraction of the frame interval (0.5 = a 180-degree shutter); 0 disables. */

    /**
     * Anti-aliasing. Three modes; MSAA is deliberately absent, since every target here is
     * SampleCount::X1.
     *
     * aa_mode is STARTUP-FIXED: going from "off" to any AA mode (or back) changes which
     * descriptor the composite and tilt shift are bound to, and that is decided once at
     * pipeline construction. Switching AMONG "fxaa"/"smaa"/"taa" at runtime IS safe -- all
     * three passes are constructed together whenever aa_mode != "off" and all three write the
     * same target, so render() just branches per frame on which draw() to call.
     *
     * "taa" jitters the camera projection every frame, which is in inherent tension with
     * camera_pixel_snap's whole-texel snapping above -- not a bug to fix. The TAA resolve
     * reprojects its accumulation history through the camera's frame-to-frame motion (from
     * the depth buffer and the previous unjittered view-projection), overridden per pixel by
     * the G-buffer's velocity attachment (G4) where a surface wrote one -- a rigid mesh always
     * does, and a vertex-animated one (wind-swayed foliage, hair) does when its shader opts
     * into re-evaluating its displacement at last frame's time (see
     * gfx/surface/gbuffer_vs.glsl's GFX_SURFACE_PREV_POSE). A surface with neither is still
     * variance-clipped in YCoCg against the current 3x3 neighbourhood as a backstop.
     * Accumulation is age-weighted: a still camera converges as a true running average of the
     * jitter cycle rather than orbiting an exponential blend.
     */
    std::string aa_mode = "off"; /**< "off" | "fxaa" | "smaa" | "taa". */
    float fxaa_subpixel           = 0.75f;   /**< Blend weight of FXAA's subpixel-aliasing term. */
    float fxaa_edge_threshold     = 0.166f;  /**< Local contrast (fraction of lumaMax) below which FXAA does nothing. */
    float fxaa_edge_threshold_min = 0.0312f; /**< Absolute contrast floor -- avoids AA-ing near-black noise. */
    float smaa_threshold          = 0.1f;    /**< SMAA edge-detection local contrast threshold. */
    int   smaa_max_search_steps   = 16;      /**< SMAA blend-weight pass's max horizontal/vertical search distance, in texels. */
    float taa_blending_weight     = 0.99f;   /**< History weight TAA's accumulation converges to at rest. */
    /** Velocity response: TAA's history weight falls from taa_blending_weight toward
     *  taa_feedback_motion, reaching the floor at ~100/taa_weight_scale pixels of per-frame
     *  screen velocity. */
    float taa_weight_scale        = 30.0f;
    float taa_feedback_motion     = 0.85f;   /**< History weight floor under fast camera motion. */
    float taa_sharpness           = 0.25f;   /**< Motion-gated high-frequency restore in the resolve; 0 disables. */
    float taa_variance_gamma      = 1.0f;    /**< History clip box half-width, in standard deviations of the 3x3 YCoCg neighbourhood. */
    /** Reproject a pixel covered by a transparent surface (water, glass) at that surface's own
     *  distance, read from the transparent pass's coverage attachment, rather than at the
     *  depth-buffer surface behind it. Transparents write no depth and no motion vector, so
     *  without it moving the camera slides water's history against the shore by the parallax
     *  between the water and its bed, which reads as the water speeding up. Needs the
     *  transparent pass and a perspective camera; RUNTIME. */
    bool  taa_transparent_reproject = true;

    /**
     * @brief Replaces the image with one intermediate render buffer, or (debug_view ==
     *        "lines") overlays physics collider/contact wireframes (DebugLinePass, gathered
     *        each frame from PhysicsWorld::debug_draw() -- see
     *        toyengine/render/passes/debug_line_pass.h) on top of the normal image.
     *
     * See the DebugView enum's own doc for the full option list and what each one shows.
     * RUNTIME, like ssr_enabled: ToyRenderPipeline's debug_view_pass_ (and every pass
     * this reduces to a no-op) is always constructed, so re-reading this fresh every frame
     * changes nothing about which descriptors exist -- only which fullscreen draw runs and
     * which push-constant fields are zeroed.
     */
    std::string debug_view = "off";

    /**
     * @brief Where SkinnedMeshRenderer skins: "gpu" (a compute pre-pass, passes/skinning_pass.h)
     *        or "cpu" (the per-vertex CPU loop + upload). "gpu" falls back to "cpu" on a device
     *        without compute. STARTUP-FIXED.
     */
    std::string skinning = "gpu";

    /**
     * @brief Draws every WorldSpace uicoopa CanvasComponent in the scene (UiWorldPass) as a
     *        guest inside post_target_'s bracket -- see uicoopa/render/ui_world_pass.h and
     *        CanvasRenderMode.
     *
     * STARTUP-FIXED, unlike debug_view above: turning it on builds the UI pipelines
     * and binds the G-buffer depth into a descriptor set, neither of which can happen once
     * the frame loop is running (DescriptorSet::bind_image() updates descriptors
     * immediately). Off leaves the pass unconstructed and the descriptor unallocated, so it
     * costs literally nothing. See ToyRenderPipeline::apply_live_config().
     *
     * Screen-space canvases are unaffected by this flag -- they are drawn by a separate pass
     * with its own toggle, screen_ui_enabled below.
     */
    bool  world_ui_enabled        = true;

    /**
     * @brief Draws ScreenSpaceOverlay canvases (uicoopa's UiPass), at WINDOW resolution.
     *
     * The companion to world_ui_enabled, and STARTUP-FIXED for the same reason: it decides
     * whether the pass and its descriptor pool are built at all.
     *
     * Unlike the world-space layer, this one is not part of the upscaled scene image: it draws
     * last, straight into the swapchain-sized overlay target, at full window resolution, so
     * an HUD stays crisp instead of being quantised to the internal render grid. Both UI
     * layers land after every post effect -- see ToyRenderPipeline's ui_composite_pass_.
     */
    bool  screen_ui_enabled       = true;

    // Indirect-lighting terms shared with SsrPass::Params (gfxcoopa/engine/render_features.h) --
    // fed to both the lighting pass and the SSR composite from this single instance so the two
    // can never disagree. ssgi_intensity defaults to 0.6 here (nonzero -- SSGI on by default),
    // overriding IndirectParams' own 0.0 "no consumer has this concept" default.
    coopa::gfx::engine::IndirectParams indirect{1.0f, 1.0f, 0.6f, 0.5f};

    // --- Sky model ---
    /**
     * "gradient" (default): the three-colour sky gradient above (indirect.sky_*), drawn as is.
     * "physical": a physically based atmosphere (Hillaire 2020 -- transmittance, multiple
     * scattering and sky-view tables, see passes/sky_atmosphere_pass.h) with a sun disc, a moon,
     * stars at night (clouds are their own feature, `clouds`, with either model). The sky follows the scene's
     * directional light (or the weather's sun), and the engine derives sky_zenith / horizon /
     * ground and the sun's colour from the same atmosphere, so ambient light, reflections, fog
     * and water agree with the sky drawn. Runtime: switches live.
     */
    std::string sky_model = "gradient";
    float atmosphere_density = 1.0f;   /**< Haze (aerosol amount): 1 = a clear day, higher = hazier, whiter, redder sunsets. */
    float ozone = 1.0f;                /**< Ozone layer amount: deepens the blue of twilight skies. */
    float sun_disc_size = 0.53f;       /**< The sun disc's angular diameter, degrees (0 hides it). */
    float moon_disc_size = 0.6f;       /**< The moon disc's angular diameter, degrees (0 hides it). */
    bool  sky_stars = true;            /**< Stars fade in as the sky darkens (physical sky only). */
    // --- Clouds ---
    /**
     * A cloud layer, with either sky model (the gradient sky lights it with its own colours and
     * the scene's directional light). Runtime: every field below switches live.
     */
    bool  clouds = false;
    /**
     * "volumetric" (default): raymarched clouds lit by the sun / moon through a shadow march,
     * reconstructed temporally (cloud_quality sets the steps and resolution). At cloud_scale 1
     * they are a real sky's (km-sized, 1.5 km up); a small scale with a low altitude gives
     * topdown-sized clouds drifting between a high camera and the ground.
     * "flat": a cel-shaded toon layer -- puffy heightfield clouds, drawn as a heightfield from
     * above and as a flat deck from below -- with a wind-blown, domain-warped flow.
     */
    std::string cloud_type = "volumetric";
    float cloud_coverage = 0.4f;       /**< 0 = clear .. 1 = overcast. The weather drives it while it is on. */
    float cloud_altitude = 1500.0f;    /**< World height (z) of the layer's base, metres. */
    float cloud_thickness = 1500.0f;   /**< The layer's depth, metres (flat: how tall the puffs stand). */
    float cloud_wind_speed = 8.0f;     /**< m/s the clouds drift along +X; with the weather on, along its wind, at this speed in a 5 m/s wind (x0.25 .. x4). */
    float cloud_density = 1.0f;        /**< Volumetric: extinction multiplier; higher = darker, more solid clouds. */
    /** Volumetric: the clouds' size relative to a real sky's (1). Every length of the cloud
     *  field -- shapes, wisps, march steps -- scales with it; altitude and thickness do not. */
    float cloud_scale = 1.0f;
    /**
     * @brief The clouds' own colour where they are thin and lit, linear rgb.
     *
     * Until this existed the march carried a scalar 0.9 and the only colour a cloud could take
     * came from the light on it -- which is why turning coverage up on an alien world only ever
     * produced more white. `{0.9, 0.9, 0.9}` is that scalar and changes nothing.
     */
    glm::vec3 cloud_albedo{0.9f, 0.9f, 0.9f};
    /** The colour the blend reaches: a band's own on a giant, a thick base's grey elsewhere. */
    glm::vec3 cloud_albedo_deep{0.9f, 0.9f, 0.9f};
    /** How fast a sample's density carries it from one to the other; 0 = never. */
    float cloud_deep_onset = 0.0f;
    /** Seeds the map that places the clouds; 0 is the one the engine always baked. */
    int cloud_seed = 0;
    /**
     * @brief Belts from pole to pole, 0 for none. Curved worlds only.
     *
     * The gas-giant knob, and it needs a pole to mean anything -- a flat world has none, so the
     * whole banding term is skipped there whatever these say.
     */
    float cloud_bands = 0.0f;
    float cloud_band_contrast = 0.0f;   /**< How much a belt's coverage differs from a zone's, 0..1. */
    float cloud_band_sharpness = 1.0f;  /**< >1 squares the belts off, <1 softens them into a swell. */
    /** How much faster a belt turns than the deck as a whole -- the shear that draws bands out. */
    float cloud_jet_shear = 0.0f;
    float flat_cloud_size = 30.0f;          /**< Flat: typical diameter of one puff, metres. */
    float flat_cloud_opacity = 0.92f;       /**< Flat: 0..1 (0 = shadows only). */
    float flat_cloud_light_bands = 3.0f;    /**< Flat: toon shading steps (0 = smooth shading). */
    float flat_cloud_outline = 0.5f;        /**< Flat: darkening of each cloud's rim, 0..1. */
    float flat_cloud_turbulence = 0.5f;     /**< Flat: how much the wind warps and rolls the clouds' shapes, 0..2. */
    float flat_cloud_evolve = 1.0f;         /**< Flat: how fast the puffs morph (0 = rigid shapes sliding by). */
    /** Shadows the clouds cast on everything the sun lights (surfaces, water, volumetric fog),
     *  as dark as the clouds are thick. Off: the cover dims the sun uniformly instead. */
    bool  cloud_shadows = false;
    float cloud_shadow_strength = 1.0f;     /**< 0..1: how much light a fully opaque cloud blocks. */
    float cloud_shadow_distance = 4000.0f;  /**< Size of the shadowed square around the camera, metres. */
    /** The clouds fade in as the camera rises above the layer's top (cloud_fade_start ..
     *  cloud_fade_end metres above it), so a topdown camera zoomed in sees under them. Their
     *  shadows stay at every height. */
    bool  cloud_camera_fade = false;
    float cloud_fade_start = 15.0f;         /**< Camera height above the layer's top where the clouds start to show, metres. */
    float cloud_fade_end = 60.0f;           /**< ... and where they are fully shown, metres. */

    std::string shader_dir;                   /**< Absolute path to assets/shaders. */
    // Ordered search path resolving a logical shader name (e.g. "gbuffer.vert") to a compiled
    // .spv path -- the project's, the engine's, gfxcoopa's then uicoopa's shader directories
    // (see RuntimeLayout::shader_roots). Set
    // alongside shader_dir (see engine.h's make_render_config_); shader_dir is kept for
    // logging/debugging, `shaders` is what every pass construction actually resolves through.
    coopa::gfx::pipeline::ShaderLibrary shaders;

    // Derived surface shaders a scene's materials may select by name (PBRMaterial::shader) --
    // see gfxcoopa/pipeline/surface_shader.h. Populated alongside
    // `shaders` in engine.h's make_render_config_(); empty by default, so a scene that never
    // references a custom shader behaves exactly as if this field didn't exist. Every entry's
    // logical shader names are resolved through `shaders` above at pass-construction time (see
    // ToyRenderPipeline's ctor), the same search every stock entry point goes through.
    coopa::gfx::pipeline::SurfaceShaderRegistry surface_shaders;
};

/**
 * @brief The "frustum"/"focus" directional-shadow fits' near-side margin, scaled for how low
 *        the sun sits (see `shadow_caster_reach_max`'s doc for why a flat `shadow_distance`
 *        under-reaches at a low sun).
 *
 * `light_direction` is the direction rays travel, FROM the light (DirectionalLightComponent's
 * convention) -- normalized and Z-up, so `|light_direction.z|` IS sin(elevation). Shared by
 * update_dir_shadow_matrix_()'s cascade fit and Engine::sync_particle_render_state_()'s
 * instanced-batch cull sweep, so a painted/particle caster off camera gets the same low-sun
 * reach as a plain MeshRenderer one.
 */
inline float dir_shadow_caster_reach(const ToyRenderConfig& rc, const glm::vec3& light_direction) {
    constexpr float sin_elevation_floor = 0.1f;   // ~5.7 degrees
    const float cap = std::max(rc.shadow_caster_reach_max, rc.shadow_distance);
    return std::min(rc.shadow_distance / std::max(std::abs(light_direction.z), sin_elevation_floor), cap);
}

} // namespace render
} // namespace toy

#endif // TOYENGINE_RENDER_TOY_RENDER_CONFIG_H
