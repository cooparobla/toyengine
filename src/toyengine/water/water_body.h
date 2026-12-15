/**
 * @file water_body.h
 * @brief WaterBody component: marks an object as a body of water -- a planar lake/ocean or a
 *        flowing river -- and owns its CPU surface query.
 *
 * The component is configuration plus baked state; every decision (baking the mesh, publishing
 * it to the sibling MeshRenderer, driving buoyancy) lives in toy::water::WaterSystem.
 *
 * Geometry comes from one of three places (first match wins):
 *  - set_geometry(), for water built by code;
 *  - `mesh_path`: a mesh YAML (any shape -- a lake outline, a river strip). Loaded CPU-side as a
 *    SkinnedMeshSource, since the bake needs the vertices and a GPU Mesh keeps none. The sibling
 *    MeshRenderer must NOT also name it as its own mesh_path (AssetManager caches one asset type
 *    per resolved file); WaterSystem publishes the baked GPU mesh to it instead.
 *  - otherwise a procedural flat grid, `size` x `resolution`, centred on the object -- enough for
 *    any planar body.
 *
 * Coordinates are the engine's: Z up, the surface lies in the object's local XY plane.
 */

#ifndef TOYENGINE_WATER_WATER_BODY_H
#define TOYENGINE_WATER_WATER_BODY_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include <coopa/asset/asset_handle.h>
#include <coopa/scene/component.h>

#include <gfxcoopa/engine/data/skinned_mesh_source.h>

#include <toyengine/water/water_surface_query.h>

namespace toy {
namespace water {

/** @brief Static (planar) water or flowing water whose current is baked from the mesh slope. */
enum class WaterMode { Planar, Flowing };

/**
 * @enum FluidKind
 * @brief What a body is made of.
 *
 * Everything a body of water does -- a surface mesh over a bed, waves on it, a current, a depth
 * to float things in, a volume to fog the camera inside -- a body of lava also does. So lava is
 * this system with different numbers rather than a system of its own, and `water_fluid_preset()`
 * is where those numbers live.
 *
 * The kind itself exists only so a preset has a name and the editor has a dropdown; nothing in
 * `WaterSystem` branches on it. Every difference in behaviour is carried by a field below, which
 * is what lets a body be lava-ish (viscous, dim, hot) without being lava.
 */
enum class FluidKind {
    Water,     ///< Fresh or salt water. The default, and what every existing body is.
    Lava,      ///< Molten rock: opaque, viscous, hot, and the only one that emits.
    Methane,   ///< Liquid methane and ethane: clear, thin, near-black over dark ground.
    Ammonia,   ///< An ammonia-water melt: pale, slushy, half-viscous.
    Nitrogen,  ///< Liquid nitrogen: the clearest of them, over ice.
    Acid,      ///< Concentrated sulphuric acid: dense, yellow-green, no life in it.
    Tar        ///< Hydrocarbon sludge: black, matte, and barely flowing at all.
};

/** @brief Number of distinct `FluidKind` values. */
inline constexpr std::size_t k_fluid_kind_count = 7;

/**
 * @class WaterBody
 * @brief A body of water. See the file doc.
 */
class WaterBody : public coopa::scene::Component {
public:
    std::string type_name() const override { return "WaterBody"; }

    WaterMode mode = WaterMode::Planar;

    // --- Geometry ---
    std::string mesh_path;                ///< Logical mesh name (scene meshes/ dir); empty = grid.
    glm::vec2   size{20.0f, 20.0f};       ///< Procedural grid extent (local units).
    int         resolution = 48;          ///< Procedural grid quads per side (scaled by water_quality).
    /// Render tile edge (local units); 0 = auto (~32 m). A body larger than one tile is drawn as
    /// several runtime child objects, each culled and LOD'd on its own (see water_tiles.h).
    float       tile_size = 0.0f;

    // --- Waves (see water_waves.h) ---
    WaveParams waves;   ///< As authored -- the sea in a ~6 m/s wind when wind_response > 0.
    /// How much the weather's wind reshapes the waves and ripples (water_waves.h wind_waves()):
    /// 1 = calm air flattens the water and a gale roughens it and turns it downwind; 0 = always
    /// exactly as authored. No effect without a live weather.
    float wind_response = 1.0f;

    // --- Flow (Flowing mode; see water_flow_bake.h) ---
    float flow_speed      = 1.0f;
    float flow_min_speed  = 0.6f;
    float flow_slope_gain = 4.0f;
    /// Flowing mode, for geometry built by code: each vertex's UV is its surface current along
    /// the geometry's own X and Y (m/s, before `flow_speed`) instead of the current being
    /// derived from the mesh's slope (FlowBakeParams::current_from_uv).
    bool  current_from_uv = false;
    float obstacle_radius = 1.5f;
    float wake_length     = 4.0f;

    // --- Look (packed into PBRMaterial::shader_params_ext; see water_surface.glsl) ---
    /// Deep-water colour: what the surface reads as once its depth has made it opaque. Only
    /// reaches the GPU through the material WaterSystem creates for a body that has no
    /// MeshRenderer of its own (a terrain chunk's water, or a bare authored body); a body with
    /// an authored MeshRenderer takes its colour from that material's `albedo` instead.
    glm::vec3 deep_color{0.04f, 0.2f, 0.27f};
    glm::vec3 foam_color{0.92f, 0.96f, 1.0f};
    float     foam_amount      = 1.0f;   ///< Overall foam multiplier.
    float     shore_foam_depth = 0.6f;   ///< Water depth (m) under which shore/contact foam forms.
    float     edge_fade_depth  = 0.15f;  ///< Depth (m) over which the surface fades in at contacts.
    float     ripple_strength  = 0.35f;  ///< Fine flow-advected ripple normal strength.
    float     ripple_scale     = 1.2f;   ///< Ripple frequency (1/m).
    float     clarity          = 3.0f;   ///< Depth (m) at which the water reads ~63% opaque.

    // --- Underwater (camera below this body's surface; see UnderwaterPass) ---
    glm::vec3 underwater_color{0.05f, 0.24f, 0.28f}; ///< In-scattered colour of the water volume.
    float     underwater_visibility = 14.0f;         ///< Metres until ~95% fogged.
    glm::vec3 underwater_absorption{0.35f, 0.09f, 0.06f}; ///< Per-metre extinction, r/g/b (red goes first).
    float     caustics = 1.0f;                       ///< Caustic brightness on submerged surfaces.

    // --- Fluid ---
    /// What this body is made of; `water_fluid_preset()` fills in the rest from it.
    FluidKind fluid = FluidKind::Water;
    /**
     * @brief Emitted colour, premultiplied by `emissive_strength` onto the material's emissive.
     *
     * Water leaves `emissive_strength` at zero and never reaches the G-buffer's emissive at all,
     * so this costs an unlit body nothing.
     */
    glm::vec3 emissive_color{1.0f, 0.35f, 0.07f};
    /// How brightly the surface emits; 0 (the default) is an ordinary, unlit fluid.
    float emissive_strength = 0.0f;
    /**
     * @brief How sluggish the fluid is, 0 (water) to 1 (barely moves).
     *
     * Not a new simulation: it scales the **current** the flow bake produces, down to a tenth at
     * 1. A viscous fluid still has a direction, it just creeps along it. That makes a
     * half-viscous body (mud, tar) authorable without another code path.
     *
     * It deliberately does NOT touch the waves, which are authored (`waves`) and set by
     * `apply_fluid_preset()` -- scaling them here as well would damp a lava body twice, once
     * from its preset and once from this.
     */
    float viscosity = 0.0f;
    /// Temperature in Celsius, for gameplay -- contact damage, heat sources. Nothing visual.
    float temperature_c = 15.0f;

    // --- Physics ---
    float density   = 1000.0f;           ///< kg/m^3 -- fresh water.
    float max_depth = 60.0f;             ///< Depth probe length / depth assigned over open water.

    /**
     * @brief Supplies the surface geometry directly (local space; triangle triples into
     *        `positions`), taking priority over `mesh_path` and the procedural grid -- for water
     *        built by code (gameplay, tools, tests). `uvs` may be empty; for flowing water, UV u
     *        should increase downstream (see water_flow_bake.h). Re-bakes on the next frame.
     */
    void set_geometry(std::vector<glm::vec3> positions, std::vector<glm::vec2> uvs, std::vector<uint32_t> indices);

    /**
     * @brief set_geometry() with the water depth (m) under each corner supplied by the caller
     *        (aligned with `positions`), for water whose source knows its depths exactly -- a
     *        TileTerrain's chunk water reads them from its tiles. The bake uses them instead of
     *        physics raycasts, so the surface looks final from its first bake and every chunk of
     *        one body agrees at shared edges. An empty `depths` means "probe depth from physics".
     */
    void set_geometry(std::vector<glm::vec3> positions, std::vector<glm::vec2> uvs, std::vector<uint32_t> indices,
                      std::vector<float> depths);

    /**
     * @brief set_geometry() with authored depths AND a per-corner wave scale (0..1) multiplying
     *        the wave height there, so a surface can calm part of itself without the body-wide
     *        wave change that would pull a SHARED vertex apart from the body next to it (a river
     *        meeting its lake -- see TerrainParams::river_wave_scale). Empty = 1 everywhere.
     */
    void set_geometry(std::vector<glm::vec3> positions, std::vector<glm::vec2> uvs, std::vector<uint32_t> indices,
                      std::vector<float> depths, std::vector<float> wave_scales);
    std::vector<glm::vec3> geometry_positions;
    std::vector<glm::vec2> geometry_uvs;
    std::vector<uint32_t>  geometry_indices;
    std::vector<float>     geometry_depths; ///< Per-corner authored depth (m); empty = probe.
    std::vector<float>     geometry_wave_scales; ///< Per-corner wave height multiplier; empty = 1.

    /**
     * @brief The body lives in its own frame: its surface is a height field over its LOCAL XY,
     *        its waves rise along its local Z, and everything about it (query, flow, depth,
     *        floating) is worked out in that frame. Water on a curved world sets it -- each piece
     *        tilted so local Z points away from the centre. Off (the default), a body is a height field
     *        over world XY, exactly as always.
     */
    bool local_frame = false;

    /// The forward BLEND group its surface draws in (`MeshRenderer::blend_order`), handed to the
    /// renderer the system makes for it and to every tile. 0, with everything else, by default.
    int blend_order = 0;

    /// Set by the parser from `mesh_path`; consumed by WaterSystem's bake.
    coopa::asset::AssetHandle<coopa::gfx::engine::data::SkinnedMeshSource> source;

    // --- Baked state (WaterSystem only) ---
    WaterSurfaceQuery query;
    std::shared_ptr<coopa::gfx::engine::data::Mesh> gpu_mesh; ///< Single-tile bodies only.
    glm::mat4 baked_world{0.0f};
    bool      baked = false;
    int       bake_stage = 0;  ///< 1 = baked before physics existed, 2 = with depth/obstacle raycasts.
    float     baked_density = -1.0f; ///< WaterSettings::grid_density the bake used.
    /**
     * @brief Whether the last bake's tile build reached `publish_tiles_()`.
     *
     * `baked` goes true as soon as the CPU query is live, which is before the mesh
     * exists: the tiles are built on a worker and published a frame or two later. A
     * build whose body stops being live in the meantime is cancelled and never
     * publishes -- and a streamed world does that routinely, because deactivating an
     * object (a terrain chunk going out of view) drops its body from the live set
     * without destroying it. Without this, such a body stays `baked` with no mesh and
     * no stage left to run, so its water never comes back. The bake re-runs while this
     * is false.
     */
    bool      tiles_published = false;

    /** @brief A published render tile of a multi-tile body: a runtime child object. */
    struct TileSlot {
        std::string                 asset_id;
        coopa::scene::SceneObject*  object = nullptr;
    };
    std::vector<TileSlot> tiles;   ///< Empty for a single-tile body (its mesh is on the owner).
    std::string single_asset_id;   ///< Asset id of the owner-published mesh, if any.

    /// Whether the quality tier allows tessellation (WaterSettings::tessellate). Off, the
    /// owner's `tessellation:` is overridden off at runtime (never in the saved scene).
    bool tier_tessellates = true;

    /** @brief Marks the bake stale (e.g. after editing a field at runtime). */
    void mark_dirty();

    /**
     * @brief Samples this body's surface above world XY `p` at water time `t`.
     * @return false if `p` is not over this body, or it has not been baked yet.
     */
    bool sample(const glm::vec2& p, float t, WaterSample& out, const WaveQueryOptions& opt = {}) const {
        return baked && query.sample(p, wave_set(), t, out, opt);
    }

    /** @brief The waves in play now: `waves` as the weather's wind reshapes them (WaterSystem sets it). */
    const WaveParams& live_waves() const { return wind_applied ? wind_waves : waves; }
    /** @brief live_waves() with its per-wave constants precomputed; rebuilt whenever they change. */
    const WaveSet& wave_set() const;

    // --- Wind state (WaterSystem only) ---
    bool       wind_applied = false;
    WaveParams wind_waves;            ///< live_waves() while wind_applied.
    float      wind_ripple = 1.0f;    ///< ripple_strength multiplier.
    glm::vec2  wind_smoothed{0.0f};   ///< The mean wind, eased (a few seconds) so a change never jumps the sea.

private:
    mutable WaveSet wave_set_;
};

/**
 * @brief Copies everything a scene authors about a body's look and behaviour -- waves, wind
 *        response, flow, foam, clarity, underwater, density -- but not its geometry, mode or
 *        baked state. For code that spawns bodies from a template (a TileTerrain's water).
 */
void copy_water_settings(const WaterBody& from, WaterBody& to);

/**
 * @brief Sets every field a fluid kind implies, leaving geometry and placement alone.
 *
 * One place where "what lava is" -- or methane, or tar -- lives, so a scene, a terrain's
 * `water_look` and a programmatic body cannot each invent their own. Call it first and then
 * override whatever the scene actually authored -- the preset is a starting point, not a lock.
 *
 * **Every preset starts from the component's own defaults**, so a field a preset does not
 * mention is water's rather than whatever the body carried before. That is what makes switching
 * between two fluids safe in either direction, and `FluidKind::Water` a full reset rather than a
 * one-way door.
 *
 * @param body The body to configure.
 * @param kind What it should be made of.
 */
void apply_fluid_preset(WaterBody& body, FluidKind kind);

/** @brief `FluidKind` as scene YAML spells it; unknown text reads as `Water`. */
FluidKind fluid_kind_from_name(const std::string& name);
/** @brief The YAML spelling of `kind`. */
const char* fluid_kind_name(FluidKind kind);

} // namespace water
} // namespace toy

#endif // TOYENGINE_WATER_WATER_BODY_H
