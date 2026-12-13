#version 450

// The impostor's G-buffer vertex entry point: the stock backbone with impostor_surface.glsl's
// hook, which stands a camera-facing quad on each instance and picks its atlas picture.
#define GFX_SURFACE_VERTEX
#include <gfx/surface/gbuffer_vs.glsl>
#include "impostor_surface.glsl"
