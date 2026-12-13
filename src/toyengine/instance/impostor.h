/**
 * @file impostor.h
 * @brief Bakes an impostor: a mesh drawn from several sides into one atlas, so a far instance of
 *        it is a single camera-facing quad wearing the picture taken from nearest the camera.
 *
 * `bake_impostor()` is a software rasteriser and nothing else. It takes the triangles of one or
 * more parts, each with its place in the object and its material's flat colour, stands a ring of
 * orthographic views around the object's up axis (+Z) and draws every part into each view with a
 * depth buffer. Two RGBA8 images come back, the views side by side in a row:
 *
 *   - `albedo`: the colour seen, sRGB encoded and shaded a little by how far each surface faces
 *     up, so the shape reads even in flat light; alpha is coverage;
 *   - `normals`: the surface normal seen, in the view's own frame (x to the view's right, y up,
 *     z toward the viewer) and encoded the way a tangent-space normal map is, so a quad whose
 *     tangent frame is the billboard's own is lit as the mesh would be.
 *
 * A texel outside the silhouette has zero alpha and carries the colour of the silhouette's edge
 * beside it, so a filtered or mip-mapped sample across the cut-out's edge never mixes in black.
 *
 * The same quad serves every view: it is as wide as the object's widest turn about its up axis
 * and as tall as the object, plus the margin the atlas keeps round each picture.
 *
 * Pure CPU and deterministic: no device, no asset, no thread. Putting the atlas on the GPU and
 * drawing it is `InstancePainterSystem`'s (instance_painter_system.h) and the `impostor` surface
 * shader's (assets/shaders/impostor_surface.glsl).
 */

#ifndef TOYENGINE_INSTANCE_IMPOSTOR_H
#define TOYENGINE_INSTANCE_IMPOSTOR_H

#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

namespace toy {
namespace instance {

/**
 * @struct ImpostorPart
 * @brief One mesh of the object being baked: its triangles, where it sits and what colour it is.
 */
struct ImpostorPart {
    /** @brief Vertex positions, in the part's own space. */
    std::vector<glm::vec3> positions;
    /** @brief One normal per position; empty shades every triangle by its face normal. */
    std::vector<glm::vec3> normals;
    /** @brief Triangle list: three indices into `positions` per triangle. */
    std::vector<std::uint32_t> indices;
    /** @brief The part's transform into the object's space. */
    glm::mat4 local{1.0f};
    /** @brief The material's base colour, linear. */
    glm::vec3 albedo{0.8f};
    /** @brief The material's emitted radiance, linear; black for a surface that does not glow. */
    glm::vec3 emissive{0.0f};
};

/**
 * @struct ImpostorParams
 * @brief How an impostor is baked.
 */
struct ImpostorParams {
    /** @brief Views stood around the up axis, evenly; view 0 looks at the object from its +X. */
    int views = 8;
    /** @brief Edge of one view's square picture, pixels. */
    int tile = 64;
    /** @brief Pixels kept clear round the silhouette in every picture. */
    int margin = 2;
    /** @brief Samples per pixel edge: coverage and colour are the mean of this many squared. */
    int supersample = 3;
    /**
     * @brief How deep the baked shading goes, 0..1: a surface facing straight down keeps
     *        `1 - shade` of its colour and one facing straight up all of it.
     */
    float shade = 0.25f;
};

/**
 * @struct ImpostorAtlas
 * @brief A baked impostor: the two images and the quad they are drawn on.
 */
struct ImpostorAtlas {
    /** @brief Image width, pixels: `views * tile`. */
    int width = 0;
    /** @brief Image height, pixels: `tile`. */
    int height = 0;
    /** @brief How many views the row holds. */
    int views = 0;
    /** @brief Edge of one view's picture, pixels. */
    int tile = 0;
    /** @brief RGBA8, row 0 the top of the object: sRGB colour, alpha the coverage. */
    std::vector<std::uint8_t> albedo;
    /** @brief RGBA8, the same layout: the normal in the view's frame as `n * 0.5 + 0.5`, alpha the coverage. */
    std::vector<std::uint8_t> normals;
    /** @brief Half the quad's width, object units. */
    float half_width = 0.0f;
    /** @brief The quad's height, object units. */
    float quad_height = 0.0f;
    /** @brief Where the quad's bottom edge sits on the object's up axis, object units. */
    float pivot = 0.0f;
    /** @brief The emitted radiance averaged over everything the views saw, linear. */
    glm::vec3 emissive{0.0f};

    /** @brief True when nothing was baked: no triangles, or a parameter that allows no picture. */
    bool empty() const { return albedo.empty(); }
};

/**
 * @brief Bakes the impostor of an object made of `parts`.
 *
 * @param parts  The object's meshes. A part with no triangles, or an index past its positions,
 *               contributes nothing.
 * @param params Views, picture size, margin, supersampling and shading depth.
 * @return The atlas, or an empty one when there is nothing to draw.
 */
ImpostorAtlas bake_impostor(const std::vector<ImpostorPart>& parts, const ImpostorParams& params = {});

/**
 * @brief Which atlas view a viewer sees: the one baked from nearest its direction.
 *
 * The shader makes the same choice per instance; this is that arithmetic for the CPU.
 *
 * @param angle The viewer's direction about the object's up axis, radians from its +X toward
 *              its +Y.
 * @param views How many views the atlas holds.
 * @return The view's index, `0 .. views - 1`.
 */
int impostor_view_for(float angle, int views);

/**
 * @brief Whether a chunk draws a prototype as its impostor.
 *
 * A chunk swaps to the impostor once its nearest point is past `impostor_start`, and swaps back
 * only when it has come `k_impostor_hysteresis` of the way nearer, so a camera resting on the
 * boundary does not flip the chunk every frame.
 *
 * @param distance       From the camera to the nearest point of the chunk's instances, metres.
 * @param impostor_start The prototype's swap distance, metres; 0 never swaps.
 * @param shown          Whether the chunk drew the impostor the last time it was asked.
 * @return True to draw the impostor, false to draw the meshes.
 */
bool impostor_wanted(float distance, float impostor_start, bool shown);

/** @brief The share of `impostor_start` a chunk comes back inside before it returns to meshes. */
inline constexpr float k_impostor_hysteresis = 0.9f;

} // namespace instance
} // namespace toy

#endif // TOYENGINE_INSTANCE_IMPOSTOR_H
