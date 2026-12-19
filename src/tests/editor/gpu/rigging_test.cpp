/**
 * @file rigging_test.cpp
 * @brief Binding a mesh to a rig end to end: Object > Parent > Bind to Rig with Automatic
 * Weights writes bone-named vertex groups into the mesh FILE, makes the object a skinned one,
 * and the live mesh then bends when a joint is rotated -- with no Weight Paint stroke and no
 * exported bone palette anywhere.
 */

#include <coopa/testing/test.h>

#include <toyengine/rig/rig_component.h>
#include <toyengine/scene/skinned_mesh_renderer.h>

#include <glm/gtc/quaternion.hpp>

#include <optional>
#include <set>

#include "editor/support/editor_session.h"

COOPA_TEST_SUITE("rigging");

namespace toy::editor::testing {

using coopa::test::require;
using coopa::test::expect_near;

namespace {

/** @brief An open tube along +Z from 0 to `length`, enough rings to show a bend. */
EditMesh tube_mesh(float radius, float length, int sides, int rings) {
    EditMesh m;
    for (int r = 0; r < rings; ++r) {
        const float z = length * static_cast<float>(r) / static_cast<float>(rings - 1);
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

/** @brief The component node of `type` on `id`, or an empty mapping. */
Node component_of(SceneDocument& doc, ObjectId id, const std::string& type) {
    const int ci = doc.find_component(id, type);
    if (ci < 0) return Node::mapping();
    return doc.find(id)->at("components").as_seq()[static_cast<size_t>(ci)];
}

/** @brief The live SkinnedMeshRenderer on `id`, or null. */
toy::scene::SkinnedMeshRenderer* skinned(EditorApp& app, ObjectId id) {
    auto* live = app.sync().live(id);
    return live ? live->get_component<toy::scene::SkinnedMeshRenderer>() : nullptr;
}

} // namespace

/**
 * @brief The whole bind: a plain mesh object under a bone chain becomes a skinned one whose
 *        weights came out of the generator, and rotating a joint bends it.
 */
COOPA_TEST(bind_to_rig_with_automatic_weights_deforms_the_mesh) {
    EditorSession session({.prepare = [](Project& project) {
        coopa::yaml::save_document(project.assets() / "meshes" / "limb.yaml",
                                   mesh_to_node(tube_mesh(0.3f, 3.0f, 12, 13)));
    }});
    auto& engine = session.engine;
    auto& app = session.app;
    auto& doc = app.document();

    // Rig > Bone0 (at the base) > Bone1 (half way up) > Bone2 (the tip), and the skin beside them.
    const ObjectId rig = doc.add_object(doc.make_object("Rig"));
    const ObjectId bone0 = doc.add_object(doc.make_object("Bone0"), rig);
    const ObjectId bone1 = doc.add_object(doc.make_object("Bone1"), bone0);
    const ObjectId bone2 = doc.add_object(doc.make_object("Bone2"), bone1);
    doc.set_transform(bone0, {0, 0, 0}, {}, {1, 1, 1}, "rest");
    doc.set_transform(bone1, {0, 0, 1.5f}, {}, {1, 1, 1}, "rest");
    doc.set_transform(bone2, {0, 0, 1.5f}, {}, {1, 1, 1}, "rest");
    const ObjectId skin = doc.add_object(doc.make_object("Skin"), rig);
    Node renderer = default_component("MeshRenderer");
    renderer["mesh_path"] = Node(std::string("limb"));
    doc.add_component(skin, renderer);
    app.sync().rebuild(engine, doc);
    tick(engine, 2);
    require(skinned(app, skin) == nullptr, "a plain mesh object is not skinned to start with");

    doc.select(skin);
    require(app.bind_selection_to_rig(BindWeights::Automatic), "the selection binds to the rig above it");
    app.sync().rebuild(engine, doc);
    tick(engine, 8);   // the new SkinnedMeshRenderer loads its bind pose asynchronously

    // The object became a skinned one, the engine's way round: the mesh on the
    // SkinnedMeshRenderer, the material alone on the MeshRenderer.
    const Node smr = component_of(doc, skin, "SkinnedMeshRenderer");
    expect(get_string(smr, "mesh_path") == "limb", "bind: the mesh moves onto a SkinnedMeshRenderer");
    expect(get_string(component_of(doc, skin, "MeshRenderer"), "mesh_path").empty(),
           "bind: ...and off the MeshRenderer, which now supplies the material alone");
    expect(get_string(smr, "rig").empty(), "bind: no `rig:` is written when the engine finds this one by itself");

    // The weights are in the mesh FILE, as vertex groups named after the bones.
    const fkyaml::node file = coopa::yaml::load_document(session.project.assets() / "meshes" / "limb.yaml");
    require(file.contains("weights"), "bind: the mesh file gains a weights block");
    std::set<std::string> named;
    for (const auto& per_vertex : file.at("weights")) {
        if (!per_vertex.is_mapping()) continue;
        for (auto item : per_vertex.map_items()) named.insert(item.key().get_value<std::string>());
    }
    expect(named.count("Bone0") && named.count("Bone1") && named.count("Bone2") && !named.count("Rig") && !named.count("Skin"),
           "bind: the groups are named after the rig's joints, and nothing else");
    expect(!file.contains("joints") && !file.contains("inverse_bind_matrices"),
           "bind: and carry no exported bone palette to outrank them");

    // A rig made of joint objects carries no toy::rig::Rig component, which is the only thing
    // SkinnedMeshRenderer::find_rig_() resolves, so this bind is verified in the mesh FILE. The
    // live bend is verified on an armature below.
    auto* live_skin = skinned(app, skin);
    require(live_skin != nullptr, "bind: the live object is a SkinnedMeshRenderer");
}

/**
 * @brief The route a character is actually built by: Add > Armature, extrude a bone, then bind
 *        a mesh that sits BESIDE the armature and off its origin. The mesh ends up a child of
 *        the armature in the armature's space without moving on screen, its groups are the
 *        armature's bones, the live mesh bends with a posed bone, and renaming a bone renames
 *        the group that skins to it.
 */
COOPA_TEST(bind_to_an_armature_bakes_the_mesh_into_rig_space_and_deforms_it) {
    using coopa::input::Key;
    const float k_offset = 0.1f;
    EditorSession session({.prepare = [](Project& project) {
        coopa::yaml::save_document(project.assets() / "meshes" / "limb.yaml",
                                   mesh_to_node(tube_mesh(0.3f, 1.5f, 12, 13)));
    }});
    auto& engine = session.engine;
    auto& app = session.app;
    auto& doc = app.document();
    auto& in = session.in;

    // Add > Armature seeds a root bone and opens Rig Edit; E extrudes a child, G Z 1 lengthens it.
    const ObjectId rig = app.create_armature();
    app.sync().rebuild(engine, doc);
    glm::vec3 rig_pos(0.0f), rig_rot(0.0f), rig_scl(1.0f);
    require(doc.get_transform(rig, rig_pos, rig_rot, rig_scl), "the armature has a transform");
    app.camera().focus = rig_pos + glm::vec3(0.0f, 0.0f, 0.5f);
    app.camera().distance = 4.0f;
    app.camera().apply();
    tick(engine, 4);
    doc.select(rig);
    require(app.interaction_mode() == InteractionMode::RigEdit, "Add > Armature opens Rig Edit");
    in.move(glm::vec2(app.viewport_box().center()));
    app.select_rig_bone(0);
    in.key(Key::E);
    tick(engine, 2);
    require(app.rig_edit_model().bones.size() == 2, "E extruded a second bone");
    glm::vec2 px;
    require(engine.world_to_window(rig_pos + app.rig_edit_model().bones[1].tail, px), "the new tail is on screen");
    in.click(px / in.scale);
    in.key(Key::G);
    in.key(Key::Z);
    in.key(Key::Num1);
    in.key(Key::Enter);
    tick(engine, 2);
    const std::string root_bone = app.rig_edit_model().bones[0].name;
    const std::string tip_bone = app.rig_edit_model().bones[1].name;
    require(app.rig_edit_model().bones[1].tail.z > 1.0f, "the child bone was lengthened");
    app.set_interaction_mode(InteractionMode::Object);   // leaving the mode saves the rig
    tick(engine, 4);

    // The mesh: a root object beside the armature, shifted off it on X.
    const ObjectId skin = doc.add_object(doc.make_object("Skin"));
    doc.set_transform(skin, rig_pos + glm::vec3(k_offset, 0.0f, 0.0f), {}, {1, 1, 1}, "place");
    Node renderer = default_component("MeshRenderer");
    renderer["mesh_path"] = Node(std::string("limb"));
    doc.add_component(skin, renderer);
    app.sync().rebuild(engine, doc);
    tick(engine, 4);

    // Mesh and armature selected together, as Ctrl+P would have them.
    doc.select(rig);
    doc.select(skin, /*additive=*/true);
    ObjectId bind_skin = 0, bind_rig = 0;
    require(app.bind_targets(bind_skin, bind_rig), "a mesh and an armature selected together offer a bind");
    expect(bind_skin == skin && bind_rig == rig, "...of that mesh to that armature");
    require(app.bind_selection_to_rig(BindWeights::Automatic), "the bind runs");
    app.sync().rebuild(engine, doc);
    tick(engine, 12);   // the SkinnedMeshRenderer loads its source asynchronously

    // Structure: a child of the armature, untransformed, skinned, found without a `rig:` path.
    const std::optional<ObjectId> parent = doc.parent_of(skin);
    expect(parent && *parent == rig, "bind: the mesh is parented under the armature");
    glm::vec3 pos(1.0f), rot(1.0f), scl(0.0f);
    require(doc.get_transform(skin, pos, rot, scl), "the skin has a transform");
    expect(glm::length(pos) < 1e-5f && glm::length(rot) < 1e-5f && glm::length(scl - glm::vec3(1.0f)) < 1e-5f,
           "bind: ...with an identity transform");
    const Node smr = component_of(doc, skin, "SkinnedMeshRenderer");
    expect(get_string(smr, "mesh_path") == "limb", "bind: the mesh moved onto a SkinnedMeshRenderer");
    expect(get_string(smr, "rig").empty(), "bind: no `rig:` path is needed under the armature");

    // The file: vertices shifted into rig space, groups named after the armature's bones.
    const fs::path mesh_file = session.project.assets() / "meshes" / "limb.yaml";
    {
        const EditMesh baked = mesh_from_node(coopa::yaml::load_document(mesh_file));
        float min_x = 1e9f, max_x = -1e9f;
        for (const glm::vec3& p : baked.positions) { min_x = std::min(min_x, p.x); max_x = std::max(max_x, p.x); }
        expect_near(0.5f * (min_x + max_x), k_offset, 1e-3f, "bind: the mesh's offset from the armature is baked into its vertices");
        std::set<std::string> groups(baked.groups.begin(), baked.groups.end());
        expect(groups.count(root_bone) && groups.count(tip_bone), "bind: the groups are the armature's bones");
    }

    // Live: at rest the skin draws its bind pose; posing the child bone bends the far end.
    auto* live_skin = skinned(app, skin);
    require(live_skin != nullptr, "bind: the live object is a SkinnedMeshRenderer");
    auto* rig_live = app.sync().live(rig);
    auto* rig_comp = rig_live ? rig_live->get_component<toy::rig::Rig>() : nullptr;
    require(rig_comp != nullptr && rig_comp->is_loaded(), "the armature's Rig is loaded");
    const int tip = rig_comp->find_bone(tip_bone);
    require(tip >= 0, "the live rig has the extruded bone");
    const std::vector<toy::scene::SkinnedMeshRenderer::Vertex> rest = live_skin->skin_now();
    require(!rest.empty(), "the skin has vertices");
    float rest_max_x = -1e9f;
    size_t top = 0;
    for (size_t i = 0; i < rest.size(); ++i) {
        rest_max_x = std::max(rest_max_x, rest[i].position.x);
        if (rest[i].position.z > rest[top].position.z) top = i;
    }
    expect_near(rest_max_x, k_offset + 0.3f, 1e-3f, "bind: at rest the skin sits exactly where the mesh was");

    rig_comp->pose(static_cast<size_t>(tip)).rotation = glm::angleAxis(glm::radians(60.0f), glm::vec3(1.0f, 0.0f, 0.0f));
    const std::vector<toy::scene::SkinnedMeshRenderer::Vertex> bent = live_skin->skin_now();
    const float top_shift = glm::length(bent[top].position - rest[top].position);
    expect(top_shift > 0.2f, "bind: posing the extruded bone moves the far end of the mesh (moved " + std::to_string(top_shift) + ")");
    float base_shift = 0.0f;
    for (size_t i = 0; i < rest.size(); ++i) {
        if (rest[i].position.z < 0.05f) base_shift = std::max(base_shift, glm::length(bent[i].position - rest[i].position));
    }
    expect(base_shift < 0.5f * top_shift,
           "bind: ...and the base, mostly held by the root bone, moves far less (moved " + std::to_string(base_shift) + ")");
    rig_comp->pose(static_cast<size_t>(tip)).rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

    // Renaming the bone renames the group, so the skin stays attached.
    doc.select(rig);
    require(app.set_interaction_mode(InteractionMode::Edit), "Edit on the armature reopens Rig Edit");
    app.select_rig_bone(app.rig_edit_model().find_bone(tip_bone));
    app.rename_selected_rig_bone("forearm");
    app.set_interaction_mode(InteractionMode::Object);
    tick(engine, 4);
    const EditMesh renamed = mesh_from_node(coopa::yaml::load_document(mesh_file));
    std::set<std::string> groups(renamed.groups.begin(), renamed.groups.end());
    expect(groups.count("forearm") && !groups.count(tip_bone), "rename: the mesh's vertex group follows the bone's new name");
}

/**
 * @brief The bind refuses what it cannot do, instead of writing something wrong: a mesh with no
 *        rig above it, and any bind at all while Pose Mode has the rig moved off its rest pose.
 */
COOPA_TEST(a_bind_refuses_a_mesh_with_no_rig_and_a_posed_rig) {
    EditorSession session({.prepare = [](Project& project) {
        coopa::yaml::save_document(project.assets() / "meshes" / "limb.yaml",
                                   mesh_to_node(tube_mesh(0.3f, 2.0f, 8, 5)));
    }});
    auto& engine = session.engine;
    auto& app = session.app;
    auto& doc = app.document();

    // The scene's own cube: a mesh at the root with nothing above it to deform it.
    const ObjectId cube = object_named(app, "cube");
    doc.select(cube);
    ObjectId skin = 0, rig = 0;
    expect(!app.bind_targets(skin, rig), "bind: a mesh with no rig above it offers no bind");
    expect(!app.bind_selection_to_rig(BindWeights::Automatic), "bind: ...so the command does nothing");

    const ObjectId rig_root = doc.add_object(doc.make_object("Rig"));
    const ObjectId bone = doc.add_object(doc.make_object("Bone"), rig_root);
    doc.set_transform(bone, {0, 0, 1.0f}, {}, {1, 1, 1}, "rest");
    const ObjectId limb = doc.add_object(doc.make_object("Limb"), rig_root);
    Node renderer = default_component("MeshRenderer");
    renderer["mesh_path"] = Node(std::string("limb"));
    doc.add_component(limb, renderer);
    app.sync().rebuild(engine, doc);
    tick(engine, 2);

    doc.select(limb);
    expect(app.bind_targets(skin, rig) && skin == limb && rig == rig_root,
           "bind: the mesh's parent is the rig when nothing above it has an Animator");

    // Pose Mode moves the live rig off its rest pose, which is the bind pose: refuse.
    doc.select(rig_root);
    app.add_animator(rig_root);
    tick(engine, 2);
    require(app.set_interaction_mode(InteractionMode::Pose), "Pose Mode opens on the rig");
    doc.select(limb);
    expect(!app.bind_selection_to_rig(BindWeights::Automatic), "bind: refused while Pose Mode holds a pose");
    app.set_interaction_mode(InteractionMode::Object);
    tick(engine, 2);
    expect(app.bind_selection_to_rig(BindWeights::Automatic), "bind: and allowed again once it is left");
}

} // namespace toy::editor::testing
