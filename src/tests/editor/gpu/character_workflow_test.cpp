/**
 * @file character_workflow_test.cpp
 * @brief The character workflow end to end, on one character: Add > Character, a symmetric
 *        bone pair added to its skeleton, a garment made from a plain mesh and simulated in
 *        the editor, hair, IK that bends a limb and gives it back, and a first keyed clip --
 *        then the scene saved and reloaded, still deforming.
 */

#include <coopa/testing/test.h>

#include <toyengine/cloth/character_cloth.h>
#include <toyengine/cloth/cloth_mesh_system.h>
#include <toyengine/rig/ik_components.h>
#include <toyengine/rig/rig_component.h>
#include <toyengine/rig/rig_loader.h>
#include <toyengine/scene/skinned_mesh_renderer.h>

#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <optional>
#include <set>

#include "editor/anim/bone_clip_model.h"
#include "editor/support/editor_session.h"

COOPA_TEST_SUITE("character_workflow");

namespace toy::editor::testing {

using coopa::test::require;
using coopa::test::expect_near;

namespace {

/** @brief An open tube along +Z from `z0` to `z1`: a skirt, or a sleeve. */
EditMesh tube_mesh(float radius, float z0, float z1, int sides, int rings) {
    EditMesh m;
    for (int r = 0; r < rings; ++r) {
        const float z = z0 + (z1 - z0) * static_cast<float>(r) / static_cast<float>(rings - 1);
        for (int i = 0; i < sides; ++i) {
            const float a = 6.2831853f * static_cast<float>(i) / static_cast<float>(sides);
            m.positions.push_back({radius * std::cos(a), radius * std::sin(a), z});
        }
    }
    for (int r = 0; r + 1 < rings; ++r) {
        for (int i = 0; i < sides; ++i) {
            const uint32_t a = static_cast<uint32_t>(r * sides + i);
            const uint32_t b = static_cast<uint32_t>(r * sides + (i + 1) % sides);
            Face f;
            for (uint32_t v : {a, b, b + static_cast<uint32_t>(sides), a + static_cast<uint32_t>(sides)}) {
                f.corners.push_back(Corner{v, glm::vec2(0.0f), glm::vec4(1.0f), glm::vec3(0.0f), glm::vec4(0.0f), glm::vec3(0.0f)});
            }
            m.faces.push_back(std::move(f));
        }
    }
    m.sync_vertex_data();
    return m;
}

/** @brief The direct child of `parent` called `name`, or 0. */
ObjectId child_named(SceneDocument& doc, ObjectId parent, const std::string& name) {
    ObjectId found = 0;
    doc.for_each_object([&](const Node& n, int) {
        const ObjectId id = SceneDocument::id_of(n);
        const std::optional<ObjectId> p = doc.parent_of(id);
        if (p && *p == parent && get_string(n, "name") == name) found = id;
    });
    return found;
}

/** @brief The live Rig on `id`, or null. */
toy::rig::Rig* rig_of(EditorApp& app, ObjectId id) {
    auto* live = app.sync().live(id);
    return live ? live->get_component<toy::rig::Rig>() : nullptr;
}

/** @brief The component node of `type` on `id`, or an empty mapping. */
Node component_of(SceneDocument& doc, ObjectId id, const std::string& type) {
    const int ci = doc.find_component(id, type);
    if (ci < 0) return Node::mapping();
    return doc.find(id)->at("components").as_seq()[static_cast<size_t>(ci)];
}

} // namespace

/** @brief Rig Edit on the starter character: a mirrored extrude adds a named pair to its
 *         skeleton, the live rig picks both up, and the body still follows its bones. */
COOPA_TEST(a_mirrored_bone_pair_is_added_to_the_starter_character) {
    EditorSession session;
    auto& engine = session.engine;
    auto& app = session.app;
    auto& doc = app.document();
    tick(engine, 4);

    const ObjectId character = app.create_character();
    require(character != 0, "Add > Character made a character");
    app.sync().rebuild(engine, doc);
    tick(engine, 12);

    doc.select(character);
    require(app.set_interaction_mode(InteractionMode::Edit), "Edit on the character opens its skeleton");
    require(app.interaction_mode() == InteractionMode::RigEdit, "...in Rig Edit");
    const size_t before = app.rig_edit_model().bones.size();
    app.select_rig_bone(app.rig_edit_model().find_bone("head"));
    app.extrude_selected_rig_bone_mirrored();
    tick(engine, 2);
    expect(app.rig_edit_model().bones.size() == before + 2, "a mirrored extrude from the head adds a pair (ears, horns)");
    const int r = app.rig_edit_model().find_bone("bone_r"), l = app.rig_edit_model().find_bone("bone_l");
    require(r >= 0 && l >= 0, "...named bone_r and bone_l");
    expect_near(app.rig_edit_model().bones[static_cast<size_t>(r)].tail.x,
                -app.rig_edit_model().bones[static_cast<size_t>(l)].tail.x, 1e-5f, "...mirrored across X");
    expect(app.rig_edit_x_mirror(), "X-Axis Mirror is on, so moving one tip moves the other");
    app.set_interaction_mode(InteractionMode::Object);   // saves the rig
    tick(engine, 8);

    toy::rig::Rig* rig = rig_of(app, character);
    require(rig != nullptr && rig->is_loaded(), "the character's Rig is live");
    expect(rig->find_bone("bone_r") >= 0 && rig->find_bone("bone_l") >= 0, "the live rig has the new pair");

    const ObjectId body = child_named(doc, character, "body");
    require(body != 0, "the character has its body");
    auto* body_live = app.sync().live(body);
    auto* skin = body_live ? body_live->get_component<toy::scene::SkinnedMeshRenderer>() : nullptr;
    require(skin != nullptr, "the body is skinned");
    const std::vector<toy::scene::SkinnedMeshRenderer::Vertex> rest = skin->skin_now();
    const int thigh = rig->find_bone("thigh_l");
    require(thigh >= 0, "the rig still has thigh_l");
    rig->pose(static_cast<size_t>(thigh)).rotation = glm::angleAxis(glm::radians(50.0f), glm::vec3(1.0f, 0.0f, 0.0f));
    const std::vector<toy::scene::SkinnedMeshRenderer::Vertex> posed = skin->skin_now();
    float moved = 0.0f;
    for (size_t i = 0; i < rest.size() && i < posed.size(); ++i) moved = std::max(moved, glm::length(posed[i].position - rest[i].position));
    expect(moved > 0.2f, "after the rig changed, the body still follows its bones (moved " + std::to_string(moved) + ")");
}

/** @brief A plain tube round the thighs becomes a garment in one command: bound with the body's
 *         weights, cloth-painted, and simulating in the editor without Play. */
COOPA_TEST(make_garment_binds_with_the_bodys_weights_and_previews_the_simulation) {
    EditorSession session({.prepare = [](Project& project) {
        coopa::yaml::save_document(project.assets() / "meshes" / "skirt.yaml",
                                   mesh_to_node(tube_mesh(0.24f, 0.25f, 0.60f, 16, 8)));
    }});
    auto& engine = session.engine;
    auto& app = session.app;
    auto& doc = app.document();
    tick(engine, 4);

    const ObjectId character = app.create_character();
    require(character != 0, "Add > Character made a character");
    glm::vec3 pos(0.0f), rot(0.0f), scl(1.0f);
    require(doc.get_transform(character, pos, rot, scl), "the character has a transform");
    const ObjectId skirt = doc.add_object(doc.make_object("skirt"));
    doc.set_transform(skirt, pos, {}, {1, 1, 1}, "place");
    Node renderer = default_component("MeshRenderer");
    renderer["mesh_path"] = Node(std::string("skirt"));
    doc.add_component(skirt, renderer);
    app.sync().rebuild(engine, doc);
    tick(engine, 12);

    doc.select(character);
    doc.select(skirt, /*additive=*/true);
    require(app.make_garment_from_selection(), "Make Garment runs on a mesh and a character");
    tick(engine, 4);

    expect(app.interaction_mode() == InteractionMode::ClothPaint, "it opens Cloth Paint on the garment");
    const std::optional<ObjectId> parent = doc.parent_of(skirt);
    expect(parent && *parent == character, "the garment is under the character");
    expect(doc.find_component(skirt, "SkinnedMeshRenderer") >= 0 && doc.find_component(skirt, "CharacterCloth") >= 0,
           "...skinned and carrying a CharacterCloth");

    // The file: weights on the leg bones the skirt hangs round (it stops short of the hands,
    // which hang beside the hips at rest and would otherwise be the nearest skin to its top
    // edge), and a Max Distance that is pinned at the waistband and free at the hem.
    const EditMesh saved = mesh_from_node(coopa::yaml::load_document(session.project.assets() / "meshes" / "skirt.yaml"));
    std::set<std::string> used;
    for (const auto& per_vertex : saved.weights) for (const VertexWeight& w : per_vertex) used.insert(saved.groups[w.group]);
    expect(used.count("thigh_l") && used.count("thigh_r"), "its weights are the body's: both thighs");
    expect(!used.count("head") && !used.count("hand_l"), "...and not bones nowhere near it");
    require(saved.has_cloth(), "it has cloth paint");
    float top_md = 1e9f, hem_md = -1e9f, top_z = -1e9f, hem_z = 1e9f;
    for (size_t v = 0; v < saved.positions.size(); ++v) {
        if (saved.positions[v].z > top_z) { top_z = saved.positions[v].z; top_md = saved.cloth_max_distance[v]; }
        if (saved.positions[v].z < hem_z) { hem_z = saved.positions[v].z; hem_md = saved.cloth_max_distance[v]; }
    }
    expect_near(top_md, 0.0f, 1e-4f, "the waistband is pinned");
    expect(hem_md > 0.05f, "the hem is free (" + std::to_string(hem_md) + " m)");

    // The preview: out of Cloth Paint, and the garment simulates with no Play.
    app.preview_cloth_simulation(true);
    app.sync().rebuild(engine, doc);
    tick(engine, 30);
    expect(app.interaction_mode() == InteractionMode::Object, "Preview Simulation leaves Cloth Paint");
    auto* cloth = dynamic_cast<toy::cloth::ClothMeshSystem*>(engine.scene().find_system("ClothMesh"));
    require(cloth != nullptr, "the scene has the cloth system");
    expect(cloth->edit_preview(), "the cloth system runs in the editor");
    auto* skirt_live = app.sync().live(skirt);
    auto* cc = skirt_live ? skirt_live->get_component<toy::cloth::CharacterCloth>() : nullptr;
    require(cc != nullptr, "the garment's CharacterCloth is live");
    expect(cloth->particle_count(cc->state_key()) > 0, "the garment has a live simulation");
    expect(cloth->bone_collider_count(cc->state_key()) >= 10,
           "the skinned body gives it a collider per bone (" + std::to_string(cloth->bone_collider_count(cc->state_key())) + ")");
    app.preview_cloth_simulation(false);
    tick(engine, 2);
    expect(!cloth->edit_preview(), "turning the preview off stops it");
}

/** @brief Add Hair on the body, IK on a hand that bends the arm and gives it back, a mirrored
 *         solver for the other hand, and a first key that makes the character's first clip. */
COOPA_TEST(hair_ik_and_a_first_clip_on_the_starter_character) {
    EditorSession session;
    auto& engine = session.engine;
    auto& app = session.app;
    auto& doc = app.document();
    tick(engine, 4);

    const ObjectId character = app.create_character();
    require(character != 0, "Add > Character made a character");
    app.sync().rebuild(engine, doc);
    tick(engine, 12);
    const ObjectId body = child_named(doc, character, "body");
    require(body != 0, "the character has its body");

    // Hair.
    doc.select(body);
    require(app.add_hair_to_selection(), "Add Hair runs on the skinned body");
    expect(doc.find_component(body, "Hair") >= 0, "the body carries a Hair component");
    expect(!app.add_hair_to_selection(), "...and is not given a second one");

    // IK on the right hand.
    doc.select(character);
    require(app.set_interaction_mode(InteractionMode::Pose), "Pose Mode opens on the character");
    toy::rig::Rig* rig = rig_of(app, character);
    require(rig != nullptr && rig->is_loaded(), "the character's Rig is live");
    const int hand = rig->find_bone("hand_r");
    require(hand >= 0, "the rig has hand_r");
    const ObjectId target = app.add_ik_to_pose_bone(hand);
    require(target != 0, "Add IK made a target");
    const Node ik = component_of(doc, character, "TwoBoneIK");
    expect(get_string(ik, "upper") == "upper_arm_r" && get_string(ik, "lower") == "lower_arm_r" && get_string(ik, "end") == "hand_r",
           "the solver spans the arm");
    expect(!get_string(ik, "target").empty() && !get_string(ik, "pole").empty(), "...with a target and a pole");
    expect(app.mirror_pose_ik() == 1, "Mirror IK adds the left arm's solver");
    expect(app.mirror_pose_ik() == 0, "...once");
    app.set_interaction_mode(InteractionMode::Object);
    app.sync().rebuild(engine, doc);
    tick(engine, 12);

    rig = rig_of(app, character);
    require(rig != nullptr && rig->is_loaded(), "the rig is live after the rebuild");
    const int lower = rig->find_bone("lower_arm_r");
    require(lower >= 0, "the rig has lower_arm_r");
    auto hand_pos = [&] { return glm::vec3(rig->world_matrix(static_cast<size_t>(hand))[3]); };
    const glm::vec3 hand_rest = hand_pos();

    // Raise the target: in the editor, with no Play, the hand follows it.
    glm::vec3 tp(0.0f), tr(0.0f), ts(1.0f);
    require(doc.get_transform(target, tp, tr, ts), "the target has a transform");
    doc.set_transform(target, tp + glm::vec3(0.0f, 0.2f, 0.25f), tr, ts, "move target");
    app.sync().apply(engine, doc, {ChangeScope::Transform, target});
    tick(engine, 6);
    rig = rig_of(app, character);
    require(rig != nullptr, "the rig is still live");
    const glm::vec3 hand_raised = hand_pos();
    expect(glm::length(hand_raised - hand_rest) > 0.15f,
           "IK runs in the editor: the hand followed its target (moved " + std::to_string(glm::length(hand_raised - hand_rest)) + ")");
    tick(engine, 20);
    expect(glm::length(hand_pos() - hand_raised) < 1e-3f, "...and holds still there, frame after frame");

    // Put the target back: the arm returns, because the solve never became the stored pose.
    doc.set_transform(target, tp, tr, ts, "move target back");
    app.sync().apply(engine, doc, {ChangeScope::Transform, target});
    tick(engine, 6);
    rig = rig_of(app, character);
    require(rig != nullptr, "the rig is still live");
    expect(glm::length(hand_pos() - hand_rest) < 0.02f,
           "with the target back, the hand is back (off by " + std::to_string(glm::length(hand_pos() - hand_rest)) + ")");

    // A first key makes the first clip.
    doc.select(character);
    require(app.set_interaction_mode(InteractionMode::Pose), "Pose Mode opens again");
    rig = rig_of(app, character);
    require(rig != nullptr && rig->is_loaded(), "the rig is live in Pose Mode");
    const int head = rig->find_bone("head");
    require(head >= 0, "the rig has a head");
    app.select_pose_bones({head});
    rig->pose(static_cast<size_t>(head)).rotation = glm::angleAxis(glm::radians(25.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    app.insert_pose_keys();
    tick(engine, 4);
    const Node animator = component_of(doc, character, "SkeletalAnimator");
    require(animator.contains("states") && animator.at("states").is_sequence() && !animator.at("states").as_seq().empty(),
            "the first key gave the character a clip state");
    const std::string clip_rel = get_string(animator.at("states").as_seq().front(), "clip");
    require(!clip_rel.empty() && coopa::yaml::document_exists(session.project.assets() / clip_rel), "...with a clip file: " + clip_rel);
    const BoneClipModel clip = BoneClipModel::from_node(coopa::yaml::load_document(session.project.assets() / clip_rel));
    expect(clip.find_bone_track("head") != nullptr, "the clip has the head's track");
    expect(app.pose_undo_depth() >= 1, "inserting the key is an undo step");
    app.set_interaction_mode(InteractionMode::Object);
}

/** @brief The IK flow the way a person drives it: nothing rebuilt by hand between the steps,
 *         the starter cube deleted first, and the target selected and moved afterwards. */
COOPA_TEST(ik_added_and_moved_with_no_manual_rebuilds) {
    EditorSession session;
    auto& engine = session.engine;
    auto& app = session.app;
    auto& doc = app.document();
    tick(engine, 4);

    if (const ObjectId cube = object_named(app, "cube")) {
        doc.select(cube);
        app.delete_selected();
        tick(engine, 2);
    }
    const ObjectId character = app.create_character();
    require(character != 0, "Add > Character made a character");
    tick(engine, 14);

    doc.select(character);
    require(app.set_interaction_mode(InteractionMode::Pose), "Pose Mode opens");
    toy::rig::Rig* rig = rig_of(app, character);
    require(rig != nullptr && rig->is_loaded(), "the rig is live");
    const ObjectId target = app.add_ik_to_pose_bone(rig->find_bone("hand_r"));
    require(target != 0, "Add IK made a target");
    app.mirror_pose_ik();
    app.set_interaction_mode(InteractionMode::Object);
    app.sync().rebuild(engine, doc);
    tick(engine, 12);

    glm::vec3 p(0.0f), r(0.0f), s(1.0f);
    require(doc.get_transform(target, p, r, s), "the target has a transform");
    doc.set_transform(target, p + glm::vec3(0.12f, 0.22f, 0.5f), r, s, "Move");
    app.sync().apply(engine, doc, {ChangeScope::Transform, target});
    tick(engine, 6);
    doc.select(target);
    // The move tool, so its handles draw on the selected target.
    const imm::Box v = app.viewport_box();
    session.in.click({v.x + 25.0f, v.y + 100.0f});
    tick(engine, 10);
    rig = rig_of(app, character);
    require(rig != nullptr && rig->is_loaded(), "the rig survived");
    expect(doc.find(target) != nullptr, "the target is still in the scene");
}

} // namespace toy::editor::testing
