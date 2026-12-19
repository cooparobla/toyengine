/**
 * @file bone_attachment_edit_mode_test.cpp
 * @brief A rigged character's bone-parented mesh parts must be SPREAD ALONG THE RIG in the
 *        editor, not piled at its origin.
 *
 * A bone is not a SceneObject, so the scene graph alone cannot place a rig's parts -- only
 * BoneAttachment (order 345, after RigPoseSystem at 340) can. Both of those systems therefore
 * have to run while the scene is NOT simulating, which is exactly how the editor holds it
 * (Scene::set_simulating(false)). When they did not, every part of the mannequin collapsed onto
 * its authored local offset at the rig's own origin and the editor drew a blob of capsules
 * instead of a humanoid -- with no error, no failing test, and a correct-looking rig asset.
 */

#include <coopa/testing/test.h>

#include <toyengine/rig/bone_attachment.h>
#include <toyengine/rig/rig_component.h>

#include "editor/support/editor_session.h"

COOPA_TEST_SUITE("bone_attachment_edit_mode");

namespace toy::editor::testing {

using namespace coopa::test;

/** @brief The mannequin prefab, placed in the editor's (non-simulating) scene: its parts ride
 *         their bones, so the set of part positions spans the rig's full height. */
COOPA_TEST(bone_parented_parts_ride_their_bones_in_edit_mode) {
    EditorSession session;
    auto& engine = session.engine;
    auto& app = session.app;
    auto& doc = app.document();

    Node mannequin = doc.make_object("mannequin");
    mannequin["prefab"] = Node(std::string("objects/characters/mannequin"));
    const ObjectId id = doc.add_object(mannequin);
    app.sync().rebuild(engine, doc);
    tick(engine, 8);

    coopa::test::require(!engine.scene().is_simulating(), "the editor holds the scene NOT simulating (the whole point here)");

    auto* live = app.sync().live(id);
    coopa::test::require(live != nullptr, "the mannequin instance is live");
    auto* rig = live->get_component<toy::rig::Rig>();
    coopa::test::require(rig && rig->is_loaded(), "its Rig loaded");

    // Every BoneAttachment under it must have resolved to its bone...
    std::vector<toy::rig::BoneAttachment*> attachments;
    for (toy::rig::BoneAttachment* a : engine.scene().get_components<toy::rig::BoneAttachment>()) attachments.push_back(a);
    coopa::test::require(attachments.size() >= 4, "the mannequin has several bone-parented parts (got " +
                                                      std::to_string(attachments.size()) + ")");
    for (toy::rig::BoneAttachment* a : attachments) {
        expect(a->rig() != nullptr && a->bone_index() >= 0,
               "BoneAttachment on bone '" + a->bone + "' resolved its rig and bone index in edit mode");
    }

    // ...and the parts' WORLD positions must span the rig, not sit in a pile at its origin.
    float lo = 1e9f, hi = -1e9f;
    for (toy::rig::BoneAttachment* a : attachments) {
        auto* tc = a->owner ? a->owner->get_transform() : nullptr;
        if (!tc) continue;
        const float z = glm::vec3(tc->get_world_matrix()[3]).z;
        lo = std::min(lo, z);
        hi = std::max(hi, z);
    }
    // The mannequin is ~1.8 m tall; pelvis sits near 0.95 m and the head near 1.6 m, so a
    // correctly-placed set spans well over half a metre. A collapsed pile spans ~0.
    expect(hi - lo > 0.5f, "the parts span the rig's height rather than piling at its origin (span " +
                               std::to_string(hi - lo) + " m)");
    expect(hi > 1.0f, "...reaching up the rig (highest part at z " + std::to_string(hi) + " m)");
}

/** @brief Object > Parent > Bone: a prop beside a character ends up riding the bone, without
 *         moving on screen, and follows when the bone is posed. */
COOPA_TEST(parent_to_bone_keeps_the_prop_in_place_and_makes_it_follow) {
    EditorSession session;
    auto& engine = session.engine;
    auto& app = session.app;
    auto& doc = app.document();

    Node mannequin = doc.make_object("mannequin");
    mannequin["prefab"] = Node(std::string("objects/characters/mannequin"));
    const ObjectId character = doc.add_object(mannequin);
    const ObjectId prop = doc.add_object(doc.make_object("prop"));
    doc.set_transform(prop, {0.6f, 0.1f, 1.0f}, {0, 0, 30.0f}, {1, 1, 1}, "place");
    app.sync().rebuild(engine, doc);
    tick(engine, 6);

    auto world_pos = [&](ObjectId id) {
        auto* live = app.sync().live(id);
        return live ? glm::vec3(live->get_transform()->transform().get_world_matrix()[3]) : glm::vec3(1e9f);
    };
    const glm::vec3 before = world_pos(prop);

    doc.select(character);
    doc.select(prop, /*additive=*/true);
    coopa::test::require(doc.primary() == prop, "the prop is the active object");
    expect(app.bone_parent_rig() == character, "a prop selected with a character can be parented to its bones");
    coopa::test::require(app.parent_to_bone(prop, character, "hand_r"), "Parent to Bone runs");
    tick(engine, 6);

    const std::optional<ObjectId> parent = doc.parent_of(prop);
    expect(parent && *parent == character, "the prop is under the character");
    expect(doc.find_component(prop, "BoneAttachment") >= 0, "...with a BoneAttachment");
    expect(glm::length(world_pos(prop) - before) < 1e-3f,
           "...and has not moved (off by " + std::to_string(glm::length(world_pos(prop) - before)) + ")");

    auto* live = app.sync().live(character);
    auto* rig = live ? live->get_component<toy::rig::Rig>() : nullptr;
    coopa::test::require(rig != nullptr && rig->is_loaded(), "the character's rig is loaded");
    const int arm = rig->find_bone("upper_arm_r");
    coopa::test::require(arm >= 0, "the rig has upper_arm_r");
    rig->pose(static_cast<std::size_t>(arm)).rotation = glm::angleAxis(glm::radians(60.0f), glm::vec3(1.0f, 0.0f, 0.0f));
    tick(engine, 3);
    expect(glm::length(world_pos(prop) - before) > 0.1f, "posing the arm carries the prop with the hand");
}

} // namespace toy::editor::testing
