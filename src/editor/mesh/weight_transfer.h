/**
 * @file weight_transfer.h
 * @brief Copies skin weights from one mesh onto another by closeness: each vertex of the
 *        target takes the weights of the nearest point on the source's surface.
 *
 * This is how a garment gets weights that match the body under it. Weighting a garment against
 * the bones on its own gives it a different falloff from the body's, so the two slide apart at
 * every joint; taking the body's weights makes the cloth's skinned pose follow the skin it
 * covers.
 *
 * The nearest point is found on the source's triangles, not among its vertices: a long limb's
 * vertices are far apart, and the nearest VERTEX to a point half way along it can belong to a
 * different bone than the surface right beside that point.
 *
 * Pure (no GPU, no UI, no SceneObject).
 */

#ifndef TOYEDITOR_MESH_WEIGHT_TRANSFER_H
#define TOYEDITOR_MESH_WEIGHT_TRANSFER_H

#include "edit_mesh.h"

#include <glm/glm.hpp>

#include <cstddef>

namespace toy::editor {

/** @brief What a transfer did, for the status line. */
struct WeightTransferReport {
    size_t weighted_vertices = 0;   ///< Target vertices that came out with at least one weight.
    size_t groups = 0;              ///< Vertex groups the target ended up using.
    float max_distance = 0.0f;      ///< The farthest any target vertex was from the source surface.
};

/**
 * @brief Replaces `dst`'s weights with ones interpolated from the nearest point on `src`.
 *
 * Groups are matched by NAME and created on `dst` as needed. Each vertex keeps its
 * `max_influences` strongest weights, renormalised to sum to 1. `dst`'s explicit skinning
 * palette is dropped, as a bind drops it, so the groups are what the renderer reads.
 *
 * @param dst            Mesh to weight in place.
 * @param src            Weighted mesh to read; left untouched.
 * @param src_to_dst     Carries a point of `src`'s space into `dst`'s.
 * @param max_influences Weights kept per vertex (the engine skins four).
 * @return What was written; all zero when `src` has no triangles or no weights.
 */
WeightTransferReport transfer_weights(EditMesh& dst, const EditMesh& src, const glm::mat4& src_to_dst, int max_influences = 4);

/** @brief The point of triangle (`a`, `b`, `c`) closest to `p`, as barycentric weights of a, b, c. */
glm::vec3 closest_point_barycentric(const glm::vec3& p, const glm::vec3& a, const glm::vec3& b, const glm::vec3& c);

} // namespace toy::editor

#endif // TOYEDITOR_MESH_WEIGHT_TRANSFER_H
