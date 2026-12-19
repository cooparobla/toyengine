/**
 * @file rig_bone_segments.h
 * @brief A rig asset's deform bones as the head -> tail segments automatic weighting reads.
 *
 * toy::scene::compute_auto_weights() weights a mesh against line segments, one set per bone. A
 * `toy::rig::Rig` keeps its bones in an asset rather than as scene objects, so this is where
 * they turn into segments: each bone contributes its own rest head -> tail, carried from rig
 * space into the space the mesh's vertices are in.
 *
 * Pure (no GPU, no UI, no SceneObject).
 */

#ifndef TOYENGINE_EDITOR_RIG_RIG_BONE_SEGMENTS_H
#define TOYENGINE_EDITOR_RIG_RIG_BONE_SEGMENTS_H

#include "rig_model.h"

#include <toyengine/scene/auto_skin_weights.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace toy {
namespace editor {

/**
 * @brief One BoneSegments per bone of `rig`, named after the bone, at the rest pose.
 *
 * A bone whose head and tail coincide has no length to weight against and is left out.
 *
 * @param rig         The rig asset's model; its heads and tails are in rig space.
 * @param rig_to_mesh Carries a rig-space point into the mesh's vertex space.
 * @param only        When not empty, the bone names to keep (a SkinnedMeshRenderer's `bones:`).
 * @return The segments, in `rig.bones` order.
 */
inline std::vector<toy::scene::BoneSegments> bone_segments_from_rig(const RigModel& rig, const glm::mat4& rig_to_mesh,
                                                                    const std::vector<std::string>& only = {}) {
    std::vector<toy::scene::BoneSegments> out;
    out.reserve(rig.bones.size());
    for (const RigModelBone& b : rig.bones) {
        if (b.name.empty()) continue;
        if (!only.empty() && std::find(only.begin(), only.end(), b.name) == only.end()) continue;
        const glm::vec3 head(rig_to_mesh * glm::vec4(b.head, 1.0f));
        const glm::vec3 tail(rig_to_mesh * glm::vec4(b.tail, 1.0f));
        if (glm::length(tail - head) < 1e-6f) continue;
        toy::scene::BoneSegments bone;
        bone.name = b.name;
        bone.segments.push_back({head, tail});
        out.push_back(std::move(bone));
    }
    return out;
}

} // namespace editor
} // namespace toy

#endif // TOYENGINE_EDITOR_RIG_RIG_BONE_SEGMENTS_H
