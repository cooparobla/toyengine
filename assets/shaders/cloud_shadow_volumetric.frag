#version 450

// The cloud shadow map for the volumetric clouds (CloudShadowPass): one texel per patch of the
// layer's base plane over a square around the camera (on a curved world, of the plane across the
// light -- see curved_transmittance()), holding how much of the sun's light gets
// through the layer above it -- a march toward the light through the same density field the
// view march draws (sky_cloud_density.glsl, without the detail erosion: its effect on optical
// depth over the slab is noise). No jitter: the map is smooth and still, so the shadows it casts
// can never flicker. cloud_shadow.glsl reads it for every surface, the water and the fog.

#define CLOUD_UBO_SET 0
#define CLOUD_UBO_BINDING 3
#include "sky_cloud_common.glsl"

layout(location = 0) in vec2 in_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D u_weather;
layout(set = 0, binding = 1) uniform sampler3D u_shape;
layout(set = 0, binding = 2) uniform sampler3D u_detail;   // unread (no detail erosion); the density code declares it

#include "sky_cloud_density.glsl"
#include "cloud_shadow.glsl"         // cloud_shadow_basis(): the plane a curved world's map lies in

layout(push_constant) uniform ShadowMapParams {
    vec4 map;     // xy = the map's corner (world), z = its side (world m), w = march steps
    vec4 light;   // xyz = unit direction TO the light the scene is lit by, w = the map's resolution (texels)
} pc;

/// A curved world's map (`cf.world_frame.w > 0`): each texel a line along the light through the
/// plane across it (cloud_shadow.glsl's cloud_shadow_basis()), and its transmittance through the
/// deck's shell from where it leaves the shell's base toward the light to where it leaves its top.
/// Points are camera-relative, in cloud units, as the view march's are.
float curved_transmittance(float scale, vec3 L) {
    vec3 e0, e1;
    cloud_shadow_basis(L, e0, e1);
    vec2 uv = pc.map.xy + (gl_FragCoord.xy / pc.light.w) * pc.map.z;
    vec3 B = (e0 * uv.x + e1 * uv.y - cf.camera.xyz) / scale;
    g_march_origin = cf.camera.xyz / scale;
    g_center = cf.world_frame.xyz / scale;
    g_radius = cf.world_frame.w / scale;
    g_spin = vec4(normalize(cf.spin.xyz), cf.spin.w);
    float r_in = g_radius + cf.slab.x, r_out = r_in + cf.slab.y;
    vec3 oc = B - g_center;
    float b = dot(oc, L);
    float c2 = dot(oc, oc);
    float d_out = b * b - (c2 - r_out * r_out);
    if (d_out <= 0.0) return 1.0;            // the line passes over the deck
    float t_end = -b + sqrt(d_out);
    float d_in = b * b - (c2 - r_in * r_in);
    // Where it leaves the base toward the light; a line that passes over the base meets the deck
    // only about its lowest point.
    float t_start = d_in > 0.0 ? -b + sqrt(d_in) : -b;
    if (t_end <= t_start) return 1.0;
    // Capped at a few thicknesses for a low sun, as on a flat world.
    float len = min(t_end - t_start, cf.slab.y * 4.0);
    int steps = int(pc.map.w);
    float dl = len / float(steps);
    float foot = max(pc.map.z / pc.light.w / scale, dl * 0.25);
    float od = 0.0;
    for (int i = 0; i < steps; ++i) {
        vec3 p = B + L * (t_start + dl * (float(i) + 0.5));
        bool e;
        od += cloud_density(p, layer_height(p), foot, max(dl, 200.0), false, e) * dl;
    }
    return exp(-od * CLOUD_SIGMA);
}

void main() {
    float scale = cf.look.x;
    vec3 L = pc.light.xyz;
    if (cf.world_frame.w > 0.0) { out_color = vec4(curved_transmittance(scale, L)); return; }
    if (L.z < 0.02) { out_color = vec4(1.0); return; }

    // This texel's point on the layer's base (cloud space), on the same planet-curved shell the
    // view march uses (centred under the camera).
    vec2 xy = (pc.map.xy + (gl_FragCoord.xy / pc.light.w) * pc.map.z) / scale;
    vec3 cam = cf.camera.xyz / scale;
    // A flat world: the shell pinned under the camera, as the view march's is.
    g_center = vec3(cam.xy, -ATMO_BOTTOM_R);
    g_radius = ATMO_BOTTOM_R;
    g_spin   = vec4(0.0, 0.0, 1.0, 0.0);
    // This march's points are world positions already, so the field needs no carrying back into
    // the world -- which is what makes its domain the same one the view march reads.
    g_march_origin = vec3(0.0);
    float r_base = ATMO_BOTTOM_R + cf.slab.x;
    vec2 dxy = xy - cam.xy;
    float z = sqrt(max(r_base * r_base - dot(dxy, dxy), 0.0)) - ATMO_BOTTOM_R;
    vec3 p0 = vec3(xy, z);

    // Up through the slab toward the light (capped at a few thicknesses for a low sun).
    float len = cf.slab.y / max(L.z, 0.25);
    int steps = int(pc.map.w);
    float dl = len / float(steps);
    float foot = max(pc.map.z / pc.light.w / scale, dl * 0.25);
    float od = 0.0;
    for (int i = 0; i < steps; ++i) {
        vec3 p = p0 + L * (dl * (float(i) + 0.5));
        bool e;
        // A long step length softens the field's surface (sky_cloud_density.glsl's CONTRAST): the
        // shadows' edges are a soft penumbra a few texels wide rather than a texel staircase.
        od += cloud_density(p, layer_height(p), foot, max(dl, 200.0), false, e) * dl;
    }
    out_color = vec4(exp(-od * CLOUD_SIGMA));
}
