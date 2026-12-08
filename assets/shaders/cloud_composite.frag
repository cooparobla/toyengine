#version 450

// The volumetric cloud layer over GEOMETRY pixels (CloudOverlayPass): a cloud between a high
// camera and the ground, or in front of a mountain. Drawn over the lit, fogged and translucent
// scene with premultiplied alpha (rgb = in-scattered light, a = 1 - transmittance). Bare sky
// pixels are left alone: the lighting pass already composited the layer over the sky
// (sky_physical.glsl).
//
// A depth-aware upsample of the half-resolution layer (sky_cloud_resolve.frag): each tap packs
// the clouds' distance (cloud space, sky_cloud_common.glsl), and a tap whose clouds lie behind this
// pixel's surface is dropped -- so the layer never bleeds onto a tower that rises into it from
// the blocks around its silhouette, which were marched to the ground behind.
//
// A transparent surface counts wherever it is, not only over sky. Water drawn over open sky is
// a surface the clouds belong in front of (the lighting pass had already put them on that sky,
// and the water then drew over them); water drawn over a sea BED is the same surface, and the
// bed behind it is no use for ordering against. So the two candidates are combined rather than
// chosen between. See the surface/coverage block in main().

#include "sky_cloud_common.glsl"

layout(location = 0) in vec2 in_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D g_normal;     // nearest
layout(set = 0, binding = 1) uniform sampler2D g_position;   // nearest: world position
layout(set = 0, binding = 2) uniform sampler2D u_clouds;     // nearest: the reconstructed layer
layout(set = 0, binding = 3) uniform sampler2D u_coverage;   // nearest: transparent coverage

layout(push_constant) uniform CompositeParams {
    vec4 camera;   // xyz = camera position (world), w = cloud scale (world m per cloud m)
    vec4 region;   // x = the fraction of the cloud target the march filled
                   // y = 1 when u_coverage holds this frame's transparent coverage, else 0
} pc;

void main() {
    vec3 N = texture(g_normal, in_uv).rgb;
    // The surface this pixel's clouds have to stay behind: the NEAREST of the opaque geometry and
    // any transparent surface drawn over it (TransparentPass's coverage attachment: reciprocal
    // camera distance, 0 = nothing there). With neither, this is bare sky and the lighting pass
    // has already done the whole job.
    //
    // The nearest rather than one or the other, and water with a bed behind it is why: the
    // opaque distance there is the BED's, which is further away than the water, so every cloud
    // sample lying between the two passed the test below and was blended over a surface that had
    // already been drawn -- clouds inside the sea.
    //
    // The two can never disagree about which is in front. Transparents are depth-TESTED and
    // never depth-written, so a fragment that reached the coverage attachment at all was already
    // nearer than the opaque geometry at that pixel; the min can only pull `surface` nearer,
    // never push it away.
    const float k_no_surface = 1e30;
    float surface = dot(N, N) >= 0.001
                        ? distance(texture(g_position, in_uv).xyz, pc.camera.xyz)
                        : k_no_surface;
    float coverage = pc.region.y > 0.5 ? texture(u_coverage, in_uv).r : 0.0;
    if (coverage > 0.0) surface = min(surface, 1.0 / coverage);
    if (surface >= k_no_surface) discard;

    ivec2 tsize = textureSize(u_clouds, 0);
    ivec2 size = clamp(ivec2(floor(vec2(tsize) * pc.region.x + 0.5)), ivec2(1), tsize);
    vec2 p = in_uv * vec2(size) - 0.5;
    ivec2 i = ivec2(floor(p));
    vec2 f = p - vec2(i);
    vec4 sum = vec4(0.0);
    float wsum = 0.0;
    for (int y = 0; y <= 1; ++y) {
        for (int x = 0; x <= 1; ++x) {
            ivec2 q = clamp(i + ivec2(x, y), ivec2(0), size - 1);
            vec4 s = texelFetch(u_clouds, q, 0);
            if (s.a < 0.0) continue;
            float trans = cloud_trans(s.a);
            // Clouds behind the surface: not this pixel's (a clear texel holds no depth to test).
            //
            // The tolerance absorbs the depth difference across one half-resolution tap. The
            // relative term alone is 2% of the VIEW distance, which at a kilometre out is twenty
            // metres -- deeper than a lake, so a surface with water in front of it stopped
            // clipping anything. Capping it by the layer's own depth keeps the far-away case
            // honest while leaving the near case exactly as it was: where the layer is thick
            // next to how far away the surface is, which is every flat scene, the 2% still wins
            // and this reads bit for bit the same.
            float slack = min(surface * 0.02, max(pc.region.z * 0.5, 1.0)) + 0.25;
            if (trans < 0.999 && cloud_depth(s.a) * pc.camera.w > surface + slack) continue;
            float w = (x == 1 ? f.x : 1.0 - f.x) * (y == 1 ? f.y : 1.0 - f.y) + 1e-4;
            sum += vec4(s.rgb, trans) * w;
            wsum += w;
        }
    }
    if (wsum <= 0.0) discard;
    vec4 c = sum / wsum;
    float alpha = 1.0 - c.a;
    if (alpha <= 1e-4) discard;
    out_color = vec4(c.rgb, alpha);
}
