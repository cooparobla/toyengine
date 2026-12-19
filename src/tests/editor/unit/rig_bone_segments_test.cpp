/**
 * @file rig_bone_segments_test.cpp
 * @brief A rig asset's bones as weighting segments: one per bone at its rest head and tail,
 *        carried into the mesh's space, with zero-length and filtered-out bones left out.
 */

#include <coopa/testing/test.h>

#include <glm/gtc/matrix_transform.hpp>

#include "editor/mesh/auto_weights.h"
#include "editor/rig/rig_bone_segments.h"

COOPA_TEST_SUITE("rig_bone_segments");

namespace toy::editor::testing {

using namespace coopa::test;
using namespace toy::editor;

namespace {

/** @brief root (0 -> 1 on Z), a connected child (1 -> 2 on Z) and a bone with no length. */
RigModel chain() {
    RigModel m;
    const int root = m.add_bone("root", -1, {0, 0, 0}, {0, 0, 1});
    m.extrude_bone(root, "tip", {0, 0, 2});
    m.add_bone("dot", -1, {1, 1, 1}, {1, 1, 1});
    return m;
}

} // namespace

/** @brief Each bone with a length becomes one named head -> tail segment, in bone order. */
COOPA_TEST(a_rig_gives_one_segment_per_bone_with_a_length) {
    const std::vector<BoneSegments> segs = bone_segments_from_rig(chain(), glm::mat4(1.0f));
    require(segs.size() == 2, "the zero-length bone is left out, the other two are kept");
    expect(segs[0].name == "root" && segs[1].name == "tip", "segments are named after their bones, in order");
    require(segs[0].segments.size() == 1 && segs[1].segments.size() == 1, "one segment per bone");
    expect_near(segs[1].segments[0].first.z, 1.0f, 1e-6f, "the child's head is the parent's tail");
    expect_near(segs[1].segments[0].second.z, 2.0f, 1e-6f, "...and it runs to its own tail");
}

/** @brief The rig-to-mesh matrix is applied to both ends. */
COOPA_TEST(segments_are_carried_into_the_mesh_space) {
    const glm::mat4 shift = glm::translate(glm::mat4(1.0f), glm::vec3(5.0f, 0.0f, 0.0f));
    const std::vector<BoneSegments> segs = bone_segments_from_rig(chain(), shift);
    require(!segs.empty(), "segments came back");
    expect_near(segs[0].segments[0].first.x, 5.0f, 1e-6f, "the head moved with the matrix");
    expect_near(segs[0].segments[0].second.x, 5.0f, 1e-6f, "...and so did the tail");
    expect_near(segs[0].segments[0].second.z, 1.0f, 1e-6f, "...keeping its height");
}

/** @brief A `bones:` list narrows the set to exactly those names. */
COOPA_TEST(an_only_list_keeps_just_the_named_bones) {
    const std::vector<BoneSegments> segs = bone_segments_from_rig(chain(), glm::mat4(1.0f), {"tip"});
    require(segs.size() == 1, "one bone survives the filter");
    expect(segs[0].name == "tip", "...the named one");
}

/** @brief Baking a transform moves the positions and keeps the faces facing the same way. */
COOPA_TEST(bake_transform_moves_points_and_keeps_winding_under_a_mirror) {
    EditMesh m;
    m.positions = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
    Face f;
    for (uint32_t v : {0u, 1u, 2u, 3u}) {
        f.corners.push_back(Corner{v, glm::vec2(0.0f), glm::vec4(1.0f), glm::vec3(0.0f), glm::vec4(0.0f), glm::vec3(0.0f)});
    }
    m.faces.push_back(f);
    m.sync_vertex_data();
    const glm::vec3 before = m.face_normal(0);

    bake_transform(m, glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 3.0f)));
    expect_near(m.positions[2].z, 3.0f, 1e-6f, "a translation moves every vertex");
    expect_near(glm::dot(m.face_normal(0), before), 1.0f, 1e-5f, "...and leaves the face normal alone");

    bake_transform(m, glm::scale(glm::mat4(1.0f), glm::vec3(-1.0f, 1.0f, 1.0f)));
    expect_near(m.positions[1].x, -1.0f, 1e-6f, "a mirror flips X");
    expect_near(glm::dot(m.face_normal(0), before), 1.0f, 1e-5f, "...and the reversed winding keeps the face pointing +Z");
}

} // namespace toy::editor::testing
