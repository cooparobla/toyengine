#ifndef TOY_CLOUD_SHADOW_GLSL
#define TOY_CLOUD_SHADOW_GLSL

// cloud_shadow.glsl -- the clouds' shadow on a point (render cloud_shadows): how much of the
// directional light reaches it through the cloud layer, 1 = all of it.
//
// The cloud shadow map (CloudShadowPass) holds the light's transmittance through the layer at
// each point of the layer's base plane, over a square around the camera. A point looks it up
// where its ray toward the light crosses that plane. Fades out across the map's outer tenth (so
// the shadowed square has no edge), as the light sinks low (`layer.z`, set by the CPU per cloud
// type: a grazing light smears the shadows into long streaks, and across a wall the lookup would
// sweep the map in bands), and for a point risen into the layer itself (its light no longer
// crosses all of it).
//
// The caller samples the sampler2D `cloud_shadow_map` (the shadow set's binding 4) itself.
//
// `params`: xy = the map's corner (world), z = 1 / its side, w = strength (0 = off).
// `layer`:  x = the layer's base height (world z), y = its thickness, z = the low-light fade.
// `frame`:  the world's shape (LightUBO::world_frame): w = 0 flat; w > 0 a world curving about
//           xyz with radius w.
// `L`:      unit direction TO the light.
//
// On a curved world the layer is a shell and the map is drawn ALONG the light instead: a square
// of the plane across the light (cloud_shadow_basis()), each texel the transmittance of the line
// through it toward the light, over the shell above the ground. A point reads the texel its own
// line falls in; heights are measured above the sphere, and the low light is its own sun's.
//
// The lookup's uv and weight (cloud_shadow_lookup) are split from the read itself, which callers
// do inline: textureLod(cloud_shadow_map, uv, 0.0).r. A function that samples a global from inside
// a deeper call chain trips SPIRV-Cross's MSL argument passing in the froxel volumetrics shader.
// `weight` is 0 when the point takes no cloud shadow (then `uv` is irrelevant).
/// The plane across the light a curved world's map is drawn in: two unit axes perpendicular to
/// `L` and to each other. CloudShadowPass::light_basis() is the same function.
void cloud_shadow_basis(vec3 L, out vec3 e0, out vec3 e1) {
    vec3 ref = abs(L.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    e0 = normalize(cross(ref, L));
    e1 = cross(L, e0);
}

void cloud_shadow_lookup(vec4 params, vec4 layer, vec4 frame, vec3 L, vec3 P, out vec2 uv, out float weight) {
    uv = vec2(0.5);
    weight = 0.0;
    if (params.w <= 0.0) return;
    if (frame.w > 0.0) {
        vec3 rel = P - frame.xyz;
        float r = length(rel);
        // The light below this point's horizon: the world's own shadow, not the clouds'.
        if (dot(rel, L) < 0.02 * r) return;
        vec3 e0, e1;
        cloud_shadow_basis(L, e0, e1);
        uv = (vec2(dot(P, e0), dot(P, e1)) - params.xy) * params.z;
        vec2 e = min(uv, 1.0 - uv);
        float edge = smoothstep(0.0, 0.1, min(e.x, e.y));
        float inside = 1.0 - clamp((r - frame.w - layer.x) / max(layer.y, 1e-3), 0.0, 1.0);
        weight = params.w * edge * inside * layer.z;
        return;
    }
    if (L.z < 0.02) return;
    vec2 q = P.xy + L.xy * ((layer.x - P.z) / L.z);
    uv = (q - params.xy) * params.z;
    vec2 e = min(uv, 1.0 - uv);
    float edge = smoothstep(0.0, 0.1, min(e.x, e.y));
    float inside = 1.0 - clamp((P.z - layer.x) / max(layer.y, 1e-3), 0.0, 1.0);
    weight = params.w * edge * inside * layer.z;
}

#endif // TOY_CLOUD_SHADOW_GLSL
