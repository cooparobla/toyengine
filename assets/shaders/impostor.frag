#version 450

// The impostor's G-buffer fragment stage: the stock backbone, which samples the atlas as the
// material's albedo map, cuts the quad out on its alpha and decodes its normal map through the
// billboard's tangent frame (impostor_surface.glsl). Either face of the quad keeps that normal:
// the frame already points at the camera.
//
// Every fetch is biased half a mip level sharper. The cut-out is a threshold on filtered
// coverage, and a level averaged over more of the picture than the quad covers drops thin
// shapes under the threshold sooner than they leave the screen.
#define GFX_SURFACE_KEEP_BACKFACE_NORMAL
#define GFX_SURFACE_SAMPLE(tex, uv) texture(tex, uv, -0.5)
#define GFX_SURFACE_SAMPLE_NORMAL(tex, uv) texture(tex, uv, -0.5)
#include <gfx/surface/gbuffer_fs.glsl>
