/**
 * @file character_create_test.cpp
 * @brief Add > Character end to end: one command leaves a rig object with a skinned body under
 *        it, each in a file of its own, and posing a bone bends the live body.
 */

#include <coopa/testing/test.h>

#include <toyengine/rig/rig_component.h>
#include <toyengine/rig/rig_loader.h>
#include <toyengine/scene/skinned_mesh_renderer.h>

#include <glm/gtc/quaternion.hpp>

#include "editor/support/editor_session.h"

COOPA_TEST_SUITE("character_create");

namespace toy::editor::testing {

using coopa::test::require;
using coopa::test::expect_near;

/** @brief The whole command, then a pose on the live result. */
COOPA_TEST(add_character_makes_a_skinned_body_that_follows_its_rig) {
    EditorSession session;
    auto& engine = session.engine;
    auto& app = session.app;
    auto& doc = app.document();
    tick(engine, 4);

    const ObjectId id = app.create_character();
    require(id != 0, "Add > Character created an object");
    app.sync().rebuild(engine, doc);
    tick(engine, 12);   // the rig and the skinned source load asynchronously

    // The files, read back through the runtime's own rig parser.
    const fs::path rig_file = session.project.assets() / "rigs" / "character.yaml";
    const fs::path mesh_file = session.project.assets() / "meshes" / "character.yaml";
    require(coopa::yaml::document_exists(rig_file), "it wrote rigs/character.yaml");
    require(coopa::yaml::document_exists(mesh_file), "it wrote meshes/character.yaml");
    const toy::rig::RigAsset asset = toy::rig::parse_rig(coopa::yaml::load_document(rig_file));
    expect(asset.bones.size() == 17 && asset.find_bone("upper_arm_r") >= 0, "the runtime parses the rig: 17 named bones");

    // The objects: Rig + SkeletalAnimator on the root, a skinned `body` under it.
    expect(doc.find_component(id, "Rig") >= 0 && doc.find_component(id, "SkeletalAnimator") >= 0,
           "the root carries the Rig and a SkeletalAnimator");
    ObjectId body = 0;
    doc.for_each_object([&](const Node& n, int) {
        const ObjectId child = SceneDocument::id_of(n);
        const std::optional<ObjectId> parent = doc.parent_of(child);
        if (parent && *parent == id) body = child;
    });
    require(body != 0, "the character has a body child");
    require(doc.find_component(body, "SkinnedMeshRenderer") >= 0, "...carrying a SkinnedMeshRenderer");

    doc.select(body);
    expect(app.pose_mode_target() == id, "Pose Mode is offered from the body, on the character");

    auto* root_live = app.sync().live(id);
    auto* rig = root_live ? root_live->get_component<toy::rig::Rig>() : nullptr;
    require(rig != nullptr && rig->is_loaded(), "the live Rig is loaded");
    auto* body_live = app.sync().live(body);
    auto* skin = body_live ? body_live->get_component<toy::scene::SkinnedMeshRenderer>() : nullptr;
    require(skin != nullptr, "the live body is skinned");

    const std::vector<toy::scene::SkinnedMeshRenderer::Vertex> rest = skin->skin_now();
    require(!rest.empty(), "the body has vertices");
    float top = -1e9f;
    for (const auto& v : rest) top = std::max(top, v.position.z);
    expect_near(top, 1.76f, 1e-3f, "at rest the body stands at its authored height");

    // Raise the right arm: the right hand moves, the left hand does not.
    const int arm = rig->find_bone("upper_arm_r");
    require(arm >= 0, "the rig has upper_arm_r");
    rig->pose(static_cast<size_t>(arm)).rotation = glm::angleAxis(glm::radians(70.0f), glm::vec3(0.0f, 0.0f, 1.0f)) *
                                                   glm::angleAxis(glm::radians(70.0f), glm::vec3(1.0f, 0.0f, 0.0f));
    const std::vector<toy::scene::SkinnedMeshRenderer::Vertex> posed = skin->skin_now();
    float right_hand = 0.0f, left_hand = 0.0f;
    for (size_t i = 0; i < rest.size(); ++i) {
        if (std::abs(rest[i].position.x) < 0.5f) continue;   // the hands, held out in the A-pose
        const float moved = glm::length(posed[i].position - rest[i].position);
        if (rest[i].position.x > 0.0f) right_hand = std::max(right_hand, moved);
        else left_hand = std::max(left_hand, moved);
    }
    expect(right_hand > 0.2f, "posing upper_arm_r carries the right hand (moved " + std::to_string(right_hand) + ")");
    expect(left_hand < 1e-4f, "...and leaves the left hand where it was (moved " + std::to_string(left_hand) + ")");
}

/** @brief Each Add > Mesh object gets a mesh file of its own, so editing one leaves the other. */
COOPA_TEST(two_added_primitives_do_not_share_a_mesh_file) {
    EditorSession session;
    auto& engine = session.engine;
    auto& app = session.app;
    auto& doc = app.document();
    tick(engine, 2);

    const ObjectId a = app.create_primitive("Cylinder");
    const ObjectId b = app.create_primitive("Cylinder");
    auto key_of = [&](ObjectId id) {
        const int ci = doc.find_component(id, "MeshRenderer");
        return ci < 0 ? std::string() : get_string(doc.find(id)->at("components").as_seq()[static_cast<size_t>(ci)], "mesh_path");
    };
    require(!key_of(a).empty() && !key_of(b).empty(), "both cylinders name a mesh");
    expect(key_of(a) != key_of(b), "...and not the same one (" + key_of(a) + " / " + key_of(b) + ")");
    expect(coopa::yaml::document_exists(session.project.assets() / "meshes" / (key_of(b) + ".yaml")), "the second file exists");
}

} // namespace toy::editor::testing
