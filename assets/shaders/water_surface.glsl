// water_surface.glsl -- the "water" derived transparent shader: Gerstner waves, flow-advected
// ripples, depth-based colour/opacity, shoreline and contact foam, whitewater on rapids and
// behind obstacles. water.vert/water.frag are thin includers of this file
// over the transparent vertex/fragment backbones.
//
// Everything is driven by toy::water::WaterSystem (toyengine/water/water_system.h), which
// bakes the mesh and writes the material:
//
//   per vertex   uv      = (water depth below the vertex in m, turbulence 0..1)
//                tangent = (object-space surface current m/s, 2 + wave scale) -- w > 1.5 marks a
//                          baked water vertex and w - 2 is how tall its waves stand (1 = fully,
//                          lower where a surface must calm down without the body-wide wave change
//                          that would pull a vertex it SHARES with the body next to it apart --
//                          a river meeting its lake, toy::world::TerrainParams::river_wave_scale).
//                          Any other mesh (w == +-1, a plain tangent) is read as still, deep
//                          water waving fully, so a YAML-only `shader: water` mesh still draws.
//   gfx_params        = base wave: amplitude, wavelength, direction (radians), steepness
//   gfx_params_ext0   = foam colour rgb, foam amount           (forward pass only)
//   gfx_params_ext1   = shore foam depth, edge fade depth, ripple strength, ripple scale
//   (water_local_frame, compiled with WATER_LOCAL_FRAME: a local-frame body -- a planet's water. Its
//    waves come from the world position through the three axis planes (triplanar) and lift the
//    surface along its normal, so the many tilted pieces of a planet's sea meet without seams,
//    and the per-pixel detail uses the world plane facing the surface most squarely. Without
//    the define -- the "water" shader -- none of that code exists.)
//   gfx_time.w        = the water clock (WaterSystem::render_time()) -- waves animate on it, NOT
//                       gfx_time.x, so the drawn surface and buoyancy's CPU queries share a phase
//   refraction thickness (pushed) = clarity: depth in m at which the water reads ~63% opaque.
//                          The hook replaces it with the MEASURED depth for Beer-Lambert.
//
// The vertex hook writes custom = (flow_ws.xy, turbulence, crest) for the fragment hook
// (GFX_SURFACE_CUSTOM_VARYING). The fragment hook reads the opaque scene depth (u_hiz_map,
// mip 0) to measure how much water lies under each pixel: that one number drives the
// shallow-to-deep colour, the soft contact edge, and the foam band along shores and around
// anything that pierces the surface -- static rocks and floating crates alike.
//
// Ripple rings from moving bodies arrive in forward_globals (water_ripple_rings()), and the
// surface is two-sided: from below it shows Snell's window and total internal reflection.
//
// Distance and quality (toy::water::WaterSettings, water_quality in config.yaml). The vertex
// stage fades each derived wave out with camera distance (water_waves.glsl). The fragment stage
// reads forward_globals.water_ripple_info.yzw = (flow-ripple layers, detail distance, ring range):
// past the detail distance the ripples and foam noise are skipped for a rougher surface, and
// rings are only looped over within the ring range. The waves the mesh left out are shaded back
// in per pixel only while they still span pixels (water_waves.glsl's residual fade) AND, on a
// local-frame body, only while the surface is close enough to be worth drawing them on at all:
// past that a sea's four-sinusoid wave sum reads as a weave rather than as water, so the
// open-water field below stands in for it, at the strength forward_globals.water_view.y carries
// (render water_open_variation).
//
// Flashing. The foam thresholds are softened against how far the measured depth moves across
// a pixel (fwidth), because a hard threshold on an edge-on surface is a per-pixel coin flip and
// near-white foam makes that read as flashing. Each softening is bounded by the band it belongs
// to, and nothing outside the foam -- not the colour, the opacity or the roughness -- is keyed
// on it: those are the surface's material, and widening them on a viewing angle changes what
// the water IS rather than how cleanly its edges are drawn.
//
// No shadow entry points: water is BLEND, and BLEND materials only cast shadows at full
// opacity (see record_directional_shadow_'s doc) -- water never reaches the shadow pass.

#include "water_waves.glsl"

// ---------------------------------------------------------------------------------------------
// Shared helpers
// ---------------------------------------------------------------------------------------------

/**
 * The vertex spacing a BAKED (untessellated) water tile is drawn at, as metres per metre of
 * distance -- the shape water_wave_mesh_fade() wants.
 *
 * The renderer picks a tile's LOD by its projected size, so whatever the distance a tile is
 * drawn with edges of roughly a fixed number of render pixels (toy::water::k_pixel_lod_factor,
 * water_tiles.h, is that rule). Neighbouring tiles sit on either side of a switch and land on
 * DIFFERENT levels, so a wave only a few spacings long is sampled differently on each side and
 * the water breaks into a patchwork of tiles meeting along their shared edges. Handing those
 * waves to the fragment stage -- the vertex stage leaves them out of the mesh, the fragment adds
 * their slope back per pixel -- is what the tessellated path already does, and it makes the
 * drawn surface a function of distance alone, the same on both sides of every seam.
 *
 * The constant is the LOD rule's ~8 px, with room for the coarser tiers' lod_bias.
 */
const float WATER_BAKED_EDGE_PIXELS = 12.0;

/// The water column read when nothing opaque lies behind a pixel, so there is no bed to measure
/// against (a planet's sea at the limb -- see the fragment stage's depth block). Large enough
/// that Beer-Lambert saturates and every depth-keyed band switches off, small enough to stay
/// well inside fp32 once fwidth() has differenced it.
const float WATER_UNBOUNDED_DEPTH = 1.0e6;
/// The share of the distance to land seen past a curved sea's limb read as the water's column
/// there (see the fragment stage's depth block). Under the cosine of any view the oblique camera
/// takes of a shore, so a bank seen across the water keeps the band it had; land across the
/// limb is far enough off that the share of it is deep water.
const float WATER_BEYOND_LIMB_SHARE = 0.35;
// How far a local-frame body's shore foam band and contact fade narrow on water that carries
// none of the body's waves, as a share of the body's own figures (see the fragment hook).
const float WATER_CALM_SHORE = 0.17;
const float WATER_CALM_EDGE  = 0.33;
vec2 water_baked_lod(float pixel_scale) {
    return vec2(WATER_BAKED_EDGE_PIXELS / max(pixel_scale, 1.0), 1.0e9);
}

float water_hash(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float water_noise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = water_hash(i);
    float b = water_hash(i + vec2(1.0, 0.0));
    float c = water_hash(i + vec2(0.0, 1.0));
    float d = water_hash(i + vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

// water_noise() and its analytic gradient in one evaluation: .x = value, .yz = d/dp. One noise
// instead of the three a finite difference needs.
vec3 water_noise_d(vec2 p) {
    vec2 i  = floor(p);
    vec2 f  = fract(p);
    vec2 u  = f * f * (3.0 - 2.0 * f);
    vec2 du = 6.0 * f * (1.0 - f);
    float a = water_hash(i);
    float b = water_hash(i + vec2(1.0, 0.0));
    float c = water_hash(i + vec2(0.0, 1.0));
    float d = water_hash(i + vec2(1.0, 1.0));
    float k1 = b - a, k2 = c - a, k3 = a - b - c + d;
    return vec3(a + k1 * u.x + k2 * u.y + k3 * u.x * u.y,
                du * vec2(k1 + k3 * u.y, k2 + k3 * u.x));
}

/// Rings where rain strikes the water: a lattice of cells `cell` metres across over `pos`,
/// each dropping one ring after another at its own hashed place and time -- most of a cell's
/// turns go by empty in a light rain -- each spreading and fading. Returns their slope.
vec2 water_rain_slope(vec2 pos, float t, float rain) {
    const float cell = 0.9;
    vec2 base = floor(pos / cell);
    vec2 slope = vec2(0.0);
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            vec2 c = base + vec2(i, j);
            vec2 h = vec2(water_hash(c), water_hash(c + 17.3));
            float clock = t * 1.1 + water_hash(c + 41.7) * 23.0;
            float turn = floor(clock);
            float life = fract(clock);
            if (water_hash(c + turn * 1.73) > rain) continue;
            vec2 d = pos - (c + 0.2 + 0.6 * h) * cell;
            float r = length(d);
            float x = r - life * cell * 0.85;
            float env = (1.0 - life) * (1.0 - life) * exp(-x * x * 220.0);
            slope += (r > 1e-4 ? d / r : vec2(0.0)) * cos(x * 45.0) * env;
        }
    }
    return slope;
}

#ifdef WATER_LOCAL_FRAME
// The period of the open-water field's first octave, metres. Hundreds of metres is the scale a
// sea is actually structured at -- a current, a patch of weather -- and it is big enough to stay
// tens of pixels wide at every range this field is drawn at, which is the point: what it
// replaces failed by being REGULAR at a few pixels, and a second regular pattern would too.
const float WATER_OPEN_PERIOD = 260.0;

float water_hash3(vec3 p) {
    p = fract(p * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.x + p.y) * p.z);
}

// Value noise over the world POSITION rather than a plane projection of it. A sphere has no plane
// to project onto: the dominant-plane trick the per-pixel detail above uses flips along the
// diagonals, which is invisible for a ripple a few metres across and a seam right round the globe
// for a field hundreds of metres across.
float water_noise3(vec3 p) {
    vec3 i = floor(p), f = fract(p);
    vec3 u = f * f * (3.0 - 2.0 * f);
    float x00 = mix(water_hash3(i + vec3(0, 0, 0)), water_hash3(i + vec3(1, 0, 0)), u.x);
    float x10 = mix(water_hash3(i + vec3(0, 1, 0)), water_hash3(i + vec3(1, 1, 0)), u.x);
    float x01 = mix(water_hash3(i + vec3(0, 0, 1)), water_hash3(i + vec3(1, 0, 1)), u.x);
    float x11 = mix(water_hash3(i + vec3(0, 1, 1)), water_hash3(i + vec3(1, 1, 1)), u.x);
    return mix(mix(x00, x10, u.y), mix(x01, x11, u.y), u.z);
}

// The world plane the per-pixel detail runs in: the axis pair facing the surface normal most
// squarely (0: yz, 1: xz, 2: xy).
int water_frame_plane(vec3 n) {
    vec3 a = abs(n);
    return (a.x >= a.y && a.x >= a.z) ? 0 : (a.y >= a.z ? 1 : 2);
}
vec2 water_plane_coords(vec3 p, int plane) { return plane == 0 ? p.yz : (plane == 1 ? p.xz : p.xy); }
vec3 water_plane_lift(vec2 d, int plane) {
    return plane == 0 ? vec3(0.0, d) : (plane == 1 ? vec3(d.x, 0.0, d.y) : vec3(d, 0.0));
}
#endif

// ---------------------------------------------------------------------------------------------
// Vertex: waves, flow hand-off
// ---------------------------------------------------------------------------------------------

#ifdef GFX_SURFACE_VERTEX
void gfx_surface_vertex(inout GfxSurfaceVertex v) {
    bool  baked      = v.tangent_os.w > 1.5;
    float depth      = baked ? v.uv.x : 1000.0;
    float turbulence = baked ? v.uv.y : 0.0;
    vec3  flow_ws    = baked ? mat3(v.model) * v.tangent_os.xyz : vec3(0.0);
    // How tall this vertex's waves stand (see the file doc). A function of the corner alone, so
    // two bodies sharing it displace it identically and no gap can open between them.
    float wave_scale = baked ? clamp(v.tangent_os.w - 2.0, 0.0, 1.0) : 1.0;
    vec4  wave_base  = vec4(gfx_params.x * wave_scale, gfx_params.yzw);

#ifdef WATER_LOCAL_FRAME
    {
        // The waves of the world position, through the three axis planes blended by how
        // squarely each faces the surface, lifting it along its normal only: a function of the
        // world position alone, so every piece of a planet's sea moves a shared vertex alike.
        vec3  n0    = normalize(v.normal_ws);
        vec3  blend = n0 * n0;
        blend /= max(blend.x + blend.y + blend.z, 1e-4);
        float atten = water_depth_attenuation(depth, gfx_params.y);
        float view  = distance(camera.camera_pos, v.position_ws);
        // The same mesh-LOD rule the flat path below uses. Handing water_gerstner() the raw
        // gfx_tess_lod meant vec2(0) on an untessellated draw, which water_wave_mesh_fade()
        // reads as "the mesh holds every wave": nothing was faded out of the displacement, so
        // the fragment stage had nothing to shade back in and a planet's sea went smooth past
        // the detail distance -- a mirror, at exactly the grazing angles where it fills the view.
        vec2  mesh_lod = gfx_tess_lod.y > 0.0 ? gfx_tess_lod : water_baked_lod(camera.jitter_ndc.z);
        float h = 0.0, crest = 0.0;
        vec3  tilt = vec3(0.0);
        for (int k = 0; k < 3; ++k) {
            if (blend[k] < 0.02) continue;
            WaterWave w = water_gerstner(wave_base, water_plane_coords(v.position_ws, k), gfx_time.w, atten, view, mesh_lod);
            h     += blend[k] * w.displacement.z;
            tilt  += blend[k] * water_plane_lift(w.normal.xy, k);
            crest += blend[k] * w.crest;
        }
        v.position_ws += n0 * h;
        v.normal_ws = normalize(n0 + tilt - n0 * dot(tilt, n0));
        vec3 ref = abs(v.normal_ws.x) < 0.9 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0);
        v.tangent_ws = normalize(ref - v.normal_ws * dot(ref, v.normal_ws));
        v.custom = vec4(water_plane_coords(flow_ws, water_frame_plane(v.normal_ws)), wave_scale, crest);
        return;
    }
#endif

    // The waves the mesh is too coarse to hold at this distance are left out and shaded back in
    // per pixel by the fragment stage: gfx_tess_lod while tessellating, water_baked_lod() on a
    // baked tile. Either way what the mesh carries is a function of distance alone, so the
    // hand-over from one LOD (or tile, or body) to the next is a gradient, not an aliased edge.
    vec2 mesh_lod = gfx_tess_lod.y > 0.0 ? gfx_tess_lod : water_baked_lod(camera.jitter_ndc.z);
    WaterWave w = water_gerstner(wave_base, v.position_ws.xy, gfx_time.w,
                                 water_depth_attenuation(depth, gfx_params.y),
                                 distance(camera.camera_pos, v.position_ws), mesh_lod);
    v.position_ws += w.displacement;

    // Tilt the mesh's own normal (not +Z: a river surface slopes) by the wave slope.
    v.normal_ws = normalize(v.normal_ws + vec3(w.normal.xy, w.normal.z - 1.0));

    // The mesh tangent slot carried the flow, not a tangent: rebuild a valid one (water has
    // no normal map, so only its orthogonality to N matters).
    vec3 ref = abs(v.normal_ws.x) < 0.9 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0);
    v.tangent_ws = normalize(ref - v.normal_ws * dot(ref, v.normal_ws));

    // custom.z carries the wave scale, not the turbulence: the fragment stage reads turbulence
    // straight from its own interpolated uv.y (the same per-vertex channel), and needs the scale
    // to shade back exactly the waves this vertex left out of the mesh.
    v.custom = vec4(flow_ws.xy, wave_scale, w.crest);
}
#endif // GFX_SURFACE_VERTEX

// ---------------------------------------------------------------------------------------------
// Fragment: ripples, depth, foam
// ---------------------------------------------------------------------------------------------

#ifdef GFX_SURFACE_FRAGMENT

// Slope of the ripple height field noise(p) * 0.6 + noise(p * 2.31 + offset) * 0.4, analytic.
vec2 water_ripple_slope(vec2 p) {
    return water_noise_d(p).yz * 0.6 + water_noise_d(p * 2.31 + vec2(17.3, 5.1)).yz * (0.4 * 2.31);
}

// Two-phase flow-map advection (Vlachos, "Water Flow in Portal 2"): two copies of a pattern
// are dragged along the flow, each reset every period while the other is at full weight, so a
// spatially varying current never smears the pattern indefinitely.
const float WATER_FLOW_PERIOD = 1.6;

vec2 water_flow_ripples(vec2 pos, vec2 flow, float t, float scale) {
    float ph0 = fract(t / WATER_FLOW_PERIOD);
    float ph1 = fract(t / WATER_FLOW_PERIOD + 0.5);
    vec2  s0  = water_ripple_slope((pos - flow * ph0 * WATER_FLOW_PERIOD) * scale);
    vec2  s1  = water_ripple_slope((pos - flow * ph1 * WATER_FLOW_PERIOD) * scale + vec2(0.37, 0.71));
    float w1  = abs(1.0 - 2.0 * ph0); // 1 when copy 0 resets, 0 at its midpoint
    return mix(s0, s1, w1);
}

float water_flow_noise(vec2 pos, vec2 flow, float t, float scale) {
    float ph0 = fract(t / WATER_FLOW_PERIOD);
    float ph1 = fract(t / WATER_FLOW_PERIOD + 0.5);
    float n0  = water_noise((pos - flow * ph0 * WATER_FLOW_PERIOD) * scale);
    float n1  = water_noise((pos - flow * ph1 * WATER_FLOW_PERIOD) * scale + vec2(3.7, 9.1));
    return mix(n0, n1, abs(1.0 - 2.0 * ph0));
}

// Two-phase advected noise drawn out ALONG the current: the same pattern averaged over four taps
// stepped `reach` metres apart down the flow, so a current draws streaks on its surface -- foam
// strung out downstream of a rapid, slicks lying along a sea's current -- where the plain noise
// draws round blots. Taps along the flow rather than a frame turned to it: a frame turned per
// pixel shears the pattern wherever the current bends, by as much as the position is far from
// the origin. Contrast is restored after the average, which would otherwise pull it to grey.
float water_streak_noise(vec2 pos, vec2 flow, float t, float scale, float reach) {
    float speed = length(flow);
    vec2  step_ = speed > 1e-4 ? flow / speed * reach : vec2(0.0);
    float ph0 = fract(t / WATER_FLOW_PERIOD);
    float ph1 = fract(t / WATER_FLOW_PERIOD + 0.5);
    vec2  p0  = pos - flow * ph0 * WATER_FLOW_PERIOD;
    vec2  p1  = pos - flow * ph1 * WATER_FLOW_PERIOD;
    float n0 = 0.0, n1 = 0.0;
    for (int i = 0; i < 4; ++i) {
        vec2 o = (float(i) - 1.5) * step_;
        n0 += water_noise((p0 + o) * scale);
        n1 += water_noise((p1 + o) * scale + vec2(3.7, 9.1));
    }
    float n = mix(n0, n1, abs(1.0 - 2.0 * ph0)) * 0.25;
    return clamp(0.5 + (n - 0.5) * (1.0 + 0.8 * min(reach * scale, 1.5)), 0.0, 1.0);
}

// Expanding rings from moving and splashing bodies (toy::water::WaterSystem's ripples, handed
// over per frame in forward_globals). Each ring is a short wave packet travelling outward from
// its start radius, widening and decaying as it ages; young strong rings carry a foam crest.
// Adds the packets' radial slope to `slope` and their foam to `foam`.
const float WATER_RIPPLE_SPEED = 1.4;   // m/s outward
const float WATER_RIPPLE_K     = 10.0;  // rad/m -- ~0.6 m between crests

void water_ripple_rings(vec2 pos, inout vec2 slope, inout float foam) {
    int n = min(int(forward_globals.water_ripple_info.x), WATER_MAX_RIPPLES);
    for (int i = 0; i < n; ++i) {
        vec4  a     = forward_globals.water_ripples[2 * i];
        float r0    = forward_globals.water_ripples[2 * i + 1].x;
        float age   = a.z;
        vec2  d     = pos - a.xy;
        float dist  = length(d);
        float sigma = 0.18 + age * 0.22;
        float x     = dist - (r0 + age * WATER_RIPPLE_SPEED);
        if (abs(x) > 3.0 * sigma || dist < r0 * 0.5) continue;
        float env = exp(-x * x / (2.0 * sigma * sigma)) * a.w * exp(-age * 0.9);
        slope += d / max(dist, 1e-3) * env * cos(WATER_RIPPLE_K * x) * 2.0;
        foam = max(foam, step(0.5, env * (0.6 + 0.4 * sin(WATER_RIPPLE_K * x))) * step(age, 1.2));
    }
}

void gfx_surface_fragment(inout GfxTransparentSurface s) {
    float t     = gfx_time.w;
#ifdef WATER_LOCAL_FRAME
    int   plane = water_frame_plane(s.normal_ws);
    vec2  pos   = water_plane_coords(s.position_ws, plane);
#else
    vec2  pos   = s.position_ws.xy;
#endif
    vec2  flow  = s.custom.xy;
    float turb  = s.uv.y;        // the baked turbulence (see the file doc's vertex packing)
    float wave_scale = s.custom.z;
    float crest = s.custom.w;

    // WATER_LAVA reuses this slot. Lava has no foam -- what gathers at its edges and over its
    // cooling skin is CRUST, which is derived from the body's own colour rather than authored --
    // so the slot carries the heat instead. There is nowhere else to put it: `gfx_params` is the
    // packed Gerstner wave and ext1 is the shoreline and ripple block, and the transparent
    // material UBO is full at Vulkan's guaranteed 128 bytes.
    vec3  foam_color      = gfx_params_ext0.rgb;
    float foam_amount     = gfx_params_ext0.a;
#ifdef WATER_LAVA
    vec3  heat_color      = gfx_params_ext0.rgb;
    float heat_strength   = gfx_params_ext0.a;
    foam_color            = vec3(0.0);   // unused below; the crust is derived
    foam_amount           = 1.0;
#endif
    float shore_depth     = max(gfx_params_ext1.x, 1e-3);
    float edge_depth      = max(gfx_params_ext1.y, 1e-3);
#ifdef WATER_LOCAL_FRAME
    // A body in a frame of its own is one surface among many that tile a world's water, running
    // and still alike, told apart per vertex by how much of the body's waves each carries. Water
    // that carries none is a stream: shallower than the open water's foam band is deep, so the
    // band and the contact fade narrow with the waves -- continuously, and a stream running out
    // into open water has no line across it where the foam begins.
    shore_depth *= mix(WATER_CALM_SHORE, 1.0, wave_scale);
    edge_depth  *= mix(WATER_CALM_EDGE, 1.0, wave_scale);
#endif
    float ripple_strength = gfx_params_ext1.z;
    float ripple_scale    = max(gfx_params_ext1.w, 1e-3);
    // water_quality (toy::water::WaterSettings), via forward_globals.water_ripple_info.
    int   ripple_layers   = int(forward_globals.water_ripple_info.y + 0.5);
    float detail_distance = max(forward_globals.water_ripple_info.z, 1.0);
    float ring_range      = forward_globals.water_ripple_info.w;

    // Detail falls off with distance: past detail_distance the per-pixel ripples and foam noise
    // are below what a pixel resolves (they would only sparkle), so they are skipped and the
    // surface turns rougher instead -- the filtered look of the ripples it skips.
    float view_dist = distance(camera.camera_pos, s.position_ws);
    float detail    = 1.0 - smoothstep(0.6 * detail_distance, detail_distance, view_dist);

    // Still water still drifts a little with the wind (the base wave's direction).
    vec2 wind = vec2(cos(gfx_params.z), sin(gfx_params.z)) * 0.25;
    vec2 drift = flow + wind;

    // How fast the water runs, as a share of a brisk river's pace: what roughens it, draws its
    // foam out into streaks and lays its slicks along it.
    float speed  = length(flow);
    float briskness = clamp(speed / 1.5, 0.0, 1.0);
    // Which water this is, from what each vertex already carries, so the looks blend wherever
    // one runs into another and no body's edge shows as a line: the full share of the waves is
    // open sea, a fraction of it a lake (a short fetch, a small swell), none of it a stream --
    // running -- or a pool lying still. The four shares always sum to one.
#ifdef WATER_LOCAL_FRAME
    float w_open  = smoothstep(0.55, 0.95, wave_scale);
    float w_lake  = smoothstep(0.08, 0.25, wave_scale) * (1.0 - w_open);
    float w_still = 1.0 - smoothstep(0.08, 0.25, wave_scale);
    float w_river = w_still * smoothstep(0.15, 0.5, speed);
    float w_pool  = w_still - w_river;
#else
    float w_open = 1.0, w_lake = 0.0, w_river = 0.0, w_pool = 0.0;
#endif
    // Slicks: lanes of smoother water lying along a current, tens of metres long, between which
    // the surface is rougher -- the pattern a sea's or a river's current draws in its glitter.
    // Only where the water runs; still water is left as it was.
    float slick = 1.0;
    if (speed > 0.02) {
        float lanes = water_streak_noise(pos, flow * 0.6, t, 0.07, 7.0);
        slick = mix(1.0, 0.3 + 1.4 * lanes, clamp(speed / 0.5, 0.0, 1.0) * 0.9);
    }

    // --- Ripples: advected along the current, stronger where the water is churned up ---
    vec2  slope = vec2(0.0);
    float ring_foam = 0.0;
    if (detail > 0.0) {
        if (ripple_layers >= 2) {
            slope = water_flow_ripples(pos, drift, t, ripple_scale) * 0.6
                  + water_flow_ripples(pos * 1.9 + vec2(4.3, 1.7), drift * 1.3, t + 0.4, ripple_scale) * 0.4;
        } else {
            slope = water_flow_ripples(pos, drift, t, ripple_scale) * 0.85;
        }
        // A lake's surface is calmer than the sea's, a pool's glassy.
        float strength = ripple_strength * (1.0 + turb * 1.5) * (1.0 + 0.6 * briskness) * slick *
                         (1.0 - 0.45 * w_lake - 0.65 * w_pool);
        slope *= strength * detail;
#ifndef WATER_LOCAL_FRAME
        if (length(camera.camera_pos.xy - pos) <= ring_range) water_ripple_rings(pos, slope, ring_foam);
#endif
        // Rain on it (forward_globals.water_view.z): rings everywhere it falls, a downpour
        // roughening the whole surface. Not scaled by the ripple strength -- a glassy pool
        // shows rain best.
        float rain = clamp(forward_globals.water_view.z, 0.0, 1.0);
        if (rain > 0.01) slope += water_rain_slope(pos, t, 0.3 + 0.7 * rain) * (0.22 * rain * detail);
    }
#ifdef WATER_LOCAL_FRAME
    // How much sea this pixel spans, measured BEFORE any per-pixel slope is added -- the far
    // branches below all key on it, and the first of them decides whether a slope is added at
    // all. Distance alone is the wrong measure of "too small to draw": what a pixel actually
    // covers is the FORESHORTENED footprint, view_dist / NdotV, and on a sphere the horizon is
    // grazing long before it is far (from a few metres up it sits ~60 m away, well inside the
    // detail distance), so a surface read on range alone keeps its mirror roughness and its full
    // wave detail exactly where a pixel spans hundreds of metres of sea.
    //
    // A wider onset than the ripple fade's own 0.6: the ripples merely stop adding detail, which
    // reads fine as a binary cut, but this flips the surface's base roughness outright, and a
    // world whose water is seen across a wide range of distances and grazing angles at once (a
    // globe's horizon, orbit down to a shoreline) showed that as a visible seam rather than a
    // fade. Ramping from a quarter of detail_distance instead spreads the same two endpoints
    // (still 0.6 at the far edge, still unfiltered well inside) over a longer transition.
    float ndv_f     = max(dot(s.normal_ws, normalize(camera.camera_pos - s.position_ws)), 1e-3);
    float footprint = view_dist / ndv_f;
    float filtered  = max(1.0 - detail, smoothstep(0.25 * detail_distance, detail_distance, footprint));
    // Open water does not carry its swell to that range. The wave sum is four sinusoids, so
    // drawn over a whole ocean at once it is not a sea but a weave -- a regular corduroy over
    // every pixel of it, which is exactly what reads as "repeated" from orbit. Real water has no
    // such structure at that scale either: what survives is brightness, not waveform. So the
    // residual goes out with the ripples and the foam noise, in the same measure, and the
    // open-water field below takes over what it was carrying.
    float residual_keep = 1.0 - filtered;
#else
    float residual_keep = 1.0;
#endif
    // The slope of the waves the vertex stage left out of the mesh (water_wave_mesh_fade), per
    // pixel: a tessellated draw's own params (packed in refraction_ior_flags.zw), or the baked
    // tile LOD rule. Shading them here rather than displacing them is what keeps a tile's
    // surface the same whichever LOD it is drawn at -- see water_baked_lod().
    //
    // A planet's sea takes the same treatment, through the one plane its ripples already use
    // rather than all three: the dominant plane is what every other per-pixel term here is
    // computed in, and following it keeps the residual consistent with them.
    if (residual_keep > 0.0) {
        uvec2 tess_bits = floatBitsToUint(material.refraction_ior_flags.zw);
        vec2 mesh_lod = tess_bits.x != 0u
                      ? vec2(max(unpackHalf2x16(tess_bits.x).x, 0.5) / max(camera.jitter_ndc.z, 1.0),
                             unpackHalf2x16(tess_bits.y).x)
                      : water_baked_lod(camera.jitter_ndc.z);
        slope += residual_keep *
                 water_gerstner_residual_slope(vec4(gfx_params.x * wave_scale, gfx_params.yzw), pos,
                                               gfx_time.w, view_dist, mesh_lod,
                                               camera.jitter_ndc.z / max(view_dist, 1e-3));
    }
#ifdef WATER_LOCAL_FRAME
    s.normal_ws = normalize(s.normal_ws - water_plane_lift(slope, plane));
#else
    s.normal_ws = normalize(s.normal_ws - vec3(slope, 0.0));
#endif
    // Running water is a little rougher than still, and smoother along its slicks.
    s.roughness = clamp(s.roughness * mix(1.0, slick, 0.5) + 0.05 * briskness, 0.02, 1.0);
    // Still water mirrors: a lake and a pool hold the sky sharper than a sea's chop.
    s.roughness *= 1.0 - 0.4 * (w_lake + w_pool);
    // Past the detail distance the ripples above are skipped, and the surface stands in for them
    // by going rougher -- the filtered look of the detail it no longer draws.
    //
    // How rough matters for more than blur. The grazing Fresnel the sky reflection is weighted by
    // tops out at max(1 - roughness, F0) (gfx/brdf.glsl's fresnel_schlick_roughness: at a grazing
    // angle its (1 - cos)^5 term is 1), so the floor is directly how much sky a distant surface
    // hands back. A curved world's sea is seen edge-on all the way to its horizon, and a mirror
    // roughness there hands back most of a sky an atmosphere shell has already painted pale --
    // opaque water reading as a continuation of the sky. 0.45 keeps the sea's own colour
    // dominant while still leaving the sun's glitter path and the cloud deck visible on it, and
    // it describes the surface honestly: a pixel of distant sea spans many waves, so the spread
    // of normals inside it is wide, not mirror-flat.
#ifdef WATER_LOCAL_FRAME
    const float far_roughness = 0.45;
    // `filtered` and the footprint it comes from are measured above, before the slope was added.
    s.roughness = mix(s.roughness, max(s.roughness, far_roughness), filtered);

    // --- Open water: the structure that survives once the waves no longer do ---
    //
    // `filtered` says this pixel spans more sea than it can draw, and the roughness floor above
    // is the whole of what stands in for the detail dropped there. That is honest for a lake seen
    // across a valley and wrong for an ocean seen across a world: at hundreds of metres a sea is
    // banded and mottled -- currents, turbidity, the wind's own patches -- and drawn perfectly
    // uniform it reads as a painted sheet rather than as water. So the detail going out is traded
    // for the structure that is actually resolvable at that range, in the same measure.
    //
    // Deliberately NOT another wave: anything periodic here beats against the pixel grid and
    // returns the very lattice the residual's own pixel fade (water_waves.glsl) exists to stop.
    float open_var = max(forward_globals.water_view.y, 0.0);
    if (open_var > 0.0 && filtered > 0.0) {
        float v = water_noise3(s.position_ws * (1.0 / WATER_OPEN_PERIOD)) * 0.65
                + water_noise3(s.position_ws * (2.7 / WATER_OPEN_PERIOD) + 11.3) * 0.35;
        // A running current draws its own bands, drawn out along it.
        if (speed > 0.05) {
            float bands = water_streak_noise(pos, flow * 0.3, t, 1.0 / 45.0, 90.0);
            v = mix(v, bands, clamp(speed / 0.5, 0.0, 1.0) * 0.8);
        }
        v = clamp((v - 0.5) * 2.0, -1.0, 1.0);
        float amount = filtered * open_var;
        // Roughness carries most of it. It is what decides how much sky and sun a distant pixel
        // of sea hands back (see far_roughness above), so varying it varies the glitter -- which
        // is what the eye reads as a sea's surface at a range where no single wave is visible.
        s.roughness = clamp(s.roughness + v * 0.22 * amount, 0.03, 1.0);
        // And a little in the colour, between a warmer shelf and a deeper blue, so the structure
        // stays legible on the half of the disc the sun is not glinting off.
        s.albedo = mix(s.albedo,
                       s.albedo * mix(vec3(0.72, 0.92, 1.08), vec3(1.26, 1.10, 0.95), v * 0.5 + 0.5),
                       amount);
    }
#else
    s.roughness = mix(max(s.roughness, 0.2), s.roughness, detail);
#endif

    // --- The underside, seen from below (water is two-sided; the backbone has already turned
    // the normal to face the viewer). Light leaving water refracts with the inverse IOR, so
    // inside Snell's window (~48.6 degrees from straight up) the world above shows through, bent;
    // outside it, total internal reflection turns the surface into a dark mirror of the water
    // below. The depth-based shore/contact terms are meaningless from this side (what lies
    // "behind" is above the water) -- UnderwaterPass fogs this surface by its in-water distance.
    // Only from BELOW, though: seen from above, a back face is a steep crest folding over on
    // itself (tessellated water resolves those), which should read as more water, not as a dark
    // underside mirror.
#ifdef WATER_LOCAL_FRAME
    // A planet's water has no world "below" to compare against -- its surface is a sphere -- so
    // the submerged test comes from the frame (forward_globals.water_view.x, the same fact that
    // selects UnderwaterPass's look). Facing ALONE is not that test: seen from above, the far
    // slope of every wave at a grazing angle, everything past the horizon tangent, and the
    // un-occluded far-side sea (open ocean emits no bed faces to hide it) are all back-facing,
    // and taking them for an underside turned the whole horizon band into a 0.12-alpha window
    // onto the sky -- the case the comment above says must read as more water.
    if (!gl_FrontFacing && forward_globals.water_view.x > 0.5) {
#else
    if (!gl_FrontFacing && camera.camera_pos.z < s.position_ws.z) {
#endif
        vec3  Vu     = normalize(camera.camera_pos - s.position_ws);
        float cos_v  = dot(Vu, s.normal_ws);
        float window = smoothstep(0.6, 0.72, cos_v);       // critical angle: cos = 0.66
        s.ior        = 1.0 / max(s.ior, 1.0001);
        s.alpha      = mix(0.97, 0.12, window);
        s.thickness  = 0.0;
        s.roughness  = mix(0.35, s.roughness, window);
        float f = clamp(ring_foam * foam_amount, 0.0, 1.0);
        s.albedo = mix(s.albedo, foam_color, f);
        s.alpha  = mix(s.alpha, 1.0, f * 0.8);
        return;
    }

    // --- Whitewater: rapids and obstacle wakes (turbulence), wave crests ---
    // Far away the broken foam patterns are replaced by their expected coverage (the fraction of
    // the noise range each threshold passes), blended in across the detail band -- so distant
    // rapids read as partly white, not as a solid sheet or as sparkle.
    float foam = max(0.7 * turb * step(0.05, turb),
                     clamp((crest - 0.47) / 0.35, 0.0, 1.0) * step(0.35, crest));
    if (detail > 0.0) {
        // Broken water is strung out down the current -- the faster it runs, the longer the
        // streaks -- and is never a flat sheet of white: a soft edge, a finer bubbling through it,
        // and a thin veil of aeration over the whole of what is churned hardest.
        float n_turb  = water_streak_noise(pos, flow, t, 1.7, 0.25 + 0.55 * briskness);
        float bubbles = water_flow_noise(pos * 2.9, flow * 2.9, t, 2.4);
        float th      = 1.0 - turb * 0.75;
        float white   = smoothstep(th - 0.10, th + 0.06, n_turb) * step(0.05, turb);
        // Holed by the bubbling, so broken water is lace over the dark water under it, not a sheet.
        white = max(white * (0.35 + 0.65 * smoothstep(0.2, 0.7, bubbles)), turb * turb * 0.35 * (0.4 + 0.6 * bubbles));
        float n_crest = water_noise(pos * 1.7 + wind * t * 2.0);
        float broken  = max(white, step(0.82, crest + n_crest * 0.35) * step(0.35, crest));
        foam = mix(foam, broken, detail);
    }

    // --- Water depth under this pixel, from the opaque scene depth ---
    vec4  view_pos = camera.view * vec4(s.position_ws, 1.0);
    vec4  clip     = camera.proj * view_pos;
    vec2  suv      = ssr_ndc_to_uv(clip.xy / clip.w);
    // Linearized directly (perspective: view z = -P32 / (ndc z + P22)) -- no per-pixel inverse().
    float ndc_z    = textureLod(u_hiz_map, clamp(suv, 0.0, 1.0), 0.0).r;
    float scene_z  = -camera.proj[3][2] / (ndc_z + camera.proj[2][2]);
    float ratio    = scene_z / min(view_pos.z, -1e-4);            // >= 1 when the scene is behind
    float ray_len  = length(view_pos.xyz) * max(ratio - 1.0, 0.0); // water traversed by the view ray
    vec3  V        = normalize(camera.camera_pos - s.position_ws);
#ifdef WATER_LOCAL_FRAME
    // `depth` stays the water COLUMN: the shore, contact and foam bands below are about where
    // the bed meets the surface, which is a vertical question however the pixel is viewed.
    float depth    = ray_len * abs(dot(V, s.normal_ws));          // ~depth along the surface's up
    // That projection collapses toward zero wherever the surface is seen edge-on -- all along the
    // limb of a curved sea -- whatever lies behind it, and the shore and contact bands then draw
    // a line of froth round the horizon. So on a curved world the column is also measured
    // RADIALLY, from where the ray reached: below the surface that is this water's bed and the
    // radial gap is its real depth; above it, the ray left the water past the limb and reached
    // land standing beyond it, there is no bed under this pixel, and what is left to measure is
    // how far off that land is. Whichever reads deeper wins, so a shore seen from an ordinary
    // angle -- where the projection holds -- keeps exactly the bands it had.
    if (lights.world_frame.w > 0.0) {
        float scene_dist = length(view_pos.xyz) * max(ratio, 1.0);
        vec3  reached    = camera.camera_pos - V * scene_dist;
        float radial     = length(s.position_ws - lights.world_frame.xyz) - length(reached - lights.world_frame.xyz);
        depth = max(depth, radial >= 0.0 ? radial : ray_len * WATER_BEYOND_LIMB_SHARE);
    }
    // Nothing opaque behind this pixel: the view ray crossed the sea and left the planet for
    // space. A ring of the ocean does exactly that seen from orbit -- the sea's silhouette
    // stands a sea level further out than the bed's, so over that ring there is no bed at all.
    // Both lengths above are then meaningless (`ray_len` runs to the far plane, and the column
    // it projects onto collapses as dot(V, N) goes to zero at the limb), so read the column as
    // unbounded: fully deep, no edge fade, and no shore band mistaking it for a beach.
    if (ndc_z >= 1.0 - 1e-6) {
        depth   = WATER_UNBOUNDED_DEPTH;
        ray_len = WATER_UNBOUNDED_DEPTH;
    }
    // Opacity integrates over the OPTICAL PATH, not the column: light crosses `ray_len` of
    // water, and at a grazing angle that is far longer than the depth under the surface. Keyed
    // on the column instead, the sea read thinnest exactly where it should go opaque.
    float path     = ray_len;
#else
    float depth    = ray_len * abs(V.z);                          // ~vertical water depth
    float path     = depth;
#endif

    // Shallow-to-deep: Beer-Lambert over the real depth, and opacity rising toward the
    // material's deep colour. `clarity` arrives in the (otherwise overwritten) thickness slot.
    float clarity = max(s.thickness, 1e-3);
    // A river carries its silt and goes cloudy within a few of its own depths; a lake is stained
    // dark and its bed is gone within an arm's depth; a pool on the rock is clear to its floor.
    clarity *= w_open + 0.45 * w_lake + 0.5 * w_river + 1.8 * w_pool;
    float deep    = 1.0 - exp(-path / clarity);
    float edge_fade = edge_depth;
#ifdef WATER_LOCAL_FRAME
    // Calm water -- a stream over its own bed -- thins out over a wider and ragged margin: its
    // shallows show the bed through them unevenly, so its edge reads as wetted ground rather than
    // as a line laid along whatever the mesh under it does.
    edge_fade = mix(edge_depth * (2.0 + 3.0 * water_noise(pos * 0.9 + 7.3)), edge_depth, wave_scale);
#endif
    float edge    = smoothstep(0.0, edge_fade, depth);
    // `edge` is the SHALLOW end's contact fade -- it hides the hard line where the surface meets
    // its bed -- so it is applied to the shallow term rather than to the finished alpha. Keyed on
    // the column, which a grazing ray over a CURVED sea can collapse toward zero even where the
    // optical path is hundreds of metres (the flat-plane cancellation of ray_len's 1/cos against
    // the cos does not hold across a long arc), multiplying it into the result let the horizon
    // fade out of water that is anything but shallow. Where `deep` is 1 the fade cannot apply;
    // where `deep` is 0 this is exactly what it always was.
#ifdef WATER_LOCAL_FRAME
    // Reaches 1.0, where a lake stops at 0.94: a planet's sea is seen against space, and a few
    // percent of a transmitted star field is plainly visible through it (bloom then finds it).
    s.alpha       = mix(s.alpha * edge, 1.0, deep);
#else
    s.alpha       = mix(s.alpha * edge, 0.94, deep);
#endif
    s.thickness   = min(path, clarity * 2.0) * edge;
#if defined(WATER_LOCAL_FRAME) && !defined(WATER_LAVA)
    // Each water's own colour, as a turn of the body's: so a sea of another fluid keeps its hue.
    // A lake is darker and greener -- stained, and deep for its size; a stream greener and toward
    // the brown of what it carries; a pool a clear pale teal.
    s.albedo *= w_open * vec3(1.0) + w_lake * vec3(0.62, 0.88, 0.78) + w_river * vec3(0.95, 1.12, 0.52) +
                w_pool * vec3(0.9, 1.1, 1.1);
    // Over a shallow shelf the sea is lit through to its bed and reads turquoise, not the deep's
    // blue; a stream's shallows are clouded rather than glass.
    float shelf = w_open * (1.0 - deep) * edge;
    s.albedo = mix(s.albedo, s.albedo * vec3(0.8, 1.9, 1.65) + vec3(0.0, 0.03, 0.03), shelf);
    s.alpha  = max(s.alpha, 0.3 * shelf + 0.25 * w_river * edge);
    // Light comes through a wave's thin crest: the sea's crests are paler and greener than its troughs.
    s.albedo = mix(s.albedo, s.albedo * vec3(1.15, 1.6, 1.45), clamp(crest, 0.0, 1.0) * 0.3 * w_open);
#endif

    // --- Shore and contact foam: a broken band hugging every intersection ---
    // How far the measured depth moves across this pixel. `depth` is a single tap of the depth
    // buffer, and water is a near-horizontal plane: toward the top and bottom of any view over
    // it the surface is seen edge-on, so one pixel spans metres of depth. A hard step() on that
    // is a coin flip that re-rolls whenever the camera moves, and the foam it gates is
    // near-white and nearly opaque -- which is what reads as white pixels flashing along every
    // water line. Softening each threshold by this much makes them gradients instead.
    //
    // Every softening below is BOUNDED by the band's own width. Spreading a threshold over more
    // depth than its band occupies does not antialias it, it drags the band across water it has
    // no business in -- and the same widening applied to the surface's alpha fade would make
    // deep water transparent. So this touches the foam THRESHOLDS only: the surface's colour,
    // its opacity and its roughness are left exactly as they are.
    float dblur    = fwidth(depth);

    float band     = 1.0 - clamp(depth / shore_depth, 0.0, 1.0);
    float contact_t = edge_depth * 1.5;
    float contact_w = clamp(dblur, 1e-5, contact_t);
    float contact  = 1.0 - smoothstep(max(contact_t - contact_w, 0.0), contact_t + contact_w, depth);
#ifdef WATER_LOCAL_FRAME
    // Water carrying none of the waves is a stream running over its own bed: it meets the bank
    // with no line of froth, only a darker wetting (the contact fade above) -- a white rim drawn
    // round every bank reads as an outline.
    contact *= mix(0.15, 1.0, wave_scale);
#endif
    // Expected coverage far away (see the whitewater note), the broken band up close.
    float shore    = max(clamp(band * band * 1.15, 0.0, 1.0), 0.75 * contact);
    if (detail > 0.0) {
        float n_shore = water_flow_noise(pos, drift * 0.5, t, 2.6);
        // The travelling lines run at two cycles per shore_depth of depth. Once a pixel spans
        // more than half a cycle they are below what it can resolve and only strobe, so they
        // ease out there rather than being sampled through.
        float lines   = step(0.86, sin(depth / shore_depth * 12.566 - t * 2.2) * 0.5 + 0.5 + n_shore * 0.25)
                      * (1.0 - smoothstep(0.25, 0.5, dblur * 2.0 / shore_depth));
        // The dither threshold the same way, in the band's own units.
        float band_w  = clamp(dblur / shore_depth, 1e-5, 0.5);
        float wet     = clamp(band * band * 1.15, 0.0, 1.0);
        float broken  = max(smoothstep(n_shore - band_w, n_shore + band_w, wet), lines * band);
        broken        = max(broken, contact * step(0.25, n_shore)); // contact line
        shore = mix(shore, broken, detail);
    }
#ifdef WATER_LOCAL_FRAME
    // A stream's shallows wet its bed; they do not froth (see the contact line above).
    shore *= mix(0.2, 1.0, wave_scale);
#endif
    foam = max(foam, shore * step(1e-3, band));

    foam = max(foam, ring_foam);
    foam = clamp(foam * foam_amount, 0.0, 1.0);
#ifdef WATER_LAVA
    // Molten rock. Everything above -- the waves, the flow, the shoreline band, the contact
    // line -- is reused as it stands; only what the surface DOES with it changes.
    //
    // `foam` is where water would froth: crests, shores, contacts. On lava that is exactly
    // where a skin forms and cools, so it becomes crust. The heat then shows between the
    // plates, which is what reads as molten instead of as tinted water: a uniform glow looks
    // like orange glass.
    vec3 crust  = s.albedo * 0.3;
    s.albedo    = mix(s.albedo, crust, foam);
    // Opaque: nothing is visible through lava at any depth, so there is no bed to show and no
    // refraction to carry. The underside the two-sided cull still draws is simply more lava.
    s.alpha     = 1.0;
    s.roughness = mix(0.5, 0.9, foam);
    // Hotter on a crest and cooler in a trough, so the glow moves with the surface rather than
    // sitting under it as a flat tint.
    float hot   = clamp(0.45 + 0.55 * (crest * 0.5 + 0.5), 0.0, 1.0);
    s.emission += heat_color * heat_strength * hot * (1.0 - 0.85 * foam);
#else
    s.albedo    = mix(s.albedo, foam_color, foam);
    s.alpha     = mix(s.alpha, 1.0, foam * 0.9);
    s.roughness = mix(s.roughness, 0.85, foam);

    // The night sheen. Water on a night side is opaque already -- `deep` saturates alpha to 1
    // over any real depth -- so what makes it read as a void is not transparency but the fact
    // that the only radiance its BRDF can reflect there is one dim directional term and an
    // authored near-black sky gradient. A real sea is instead the BRIGHTEST thing on a dark
    // landscape, because it mirrors the WHOLE sky: starlight, airglow, and the broad glade of a
    // moon whose disc the lighting carries no solid angle for. That is radiance the BRDF does
    // not model, which is what `emission` is for.
    //
    // Keyed on the same fill and the same terminator the ground's night light uses, so a sunlit
    // surface, a flat body of water and a world with no night light are each untouched.
    // Fresnel-weighted, so it rises toward grazing angles -- where a dark sea really does turn
    // into a mirror -- instead of washing the surface flat.
    // CLAMPED, because the fill is a fraction of daylight and nothing bounds how large a
    // caller may make it. An authored scene sets it directly and modestly (planet_demo's
    // `moon_intensity` is 0.045); a driven one derives it from a whole system's bounced light,
    // where several nearby bodies sum toward their own cap -- an order of magnitude more. The
    // sheen is linear in it, so the same ramp that reads as moonlight on a shore reads as
    // DAYLIGHT on a sea, which is a pale wash over a night-side ocean rather than a dark one.
    //
    // Compounding it: the ramp below rises toward grazing angles, which is right standing on a
    // shore -- only the far water is grazing. Seen from orbit the WHOLE sea is grazing, so every
    // pixel of it sits at the top of the ramp at once, and there is no dynamic range left to
    // make the limb read differently from the middle.
    //
    // The ceiling is a little above what an authored scene asks for, so those are untouched and
    // only a driven aggregate is bounded. Measured on `demos/solar_system_demo`'s attended world:
    // the sea's mean luma goes 59.9 -> 28.3 against 9.4 with the sheen off entirely, so it stays
    // plainly a surface and stops being a daylit one.
    const float k_sheen_max_fill = 0.12;
    float night_fill = min(lights.sky_extra.z, k_sheen_max_fill);
    if (night_fill > 0.0 && lights.world_frame.w > 0.0) {
        vec3  up     = gfx_world_up(s.position_ws, lights.world_frame);
        vec3  sun_to = normalize(-lights.dir_direction.xyz);
        float night  = 1.0 - gfx_world_day(up, sun_to);
        float fres   = pow(1.0 - clamp(dot(V, s.normal_ws), 0.0, 1.0), 5.0);
        s.emission  += lights.sky_moonlight_tint.rgb * night_fill * night * mix(0.12, 0.6, fres);
    }
#endif
}
#endif // GFX_SURFACE_FRAGMENT
