#include "editor/app/ui/weights.h"
#include "editor/app/ui/assets.h"

#include "editor/app/editor_app.h"

#include "editor/mesh/auto_weights.h"
#include "editor/mesh/cloth_paint.h"
#include "editor/mesh/weight_transfer.h"
#include "editor/rig/rig_bone_segments.h"
#include "editor/schema/component_schema.h"

#include <toyengine/rig/rig_component.h>
#include <toyengine/scene/skinned_mesh_renderer.h>

#include <algorithm>
#include <cmath>

namespace toy {
namespace editor {

AutoWeightSettings& WeightsPanel::auto_weight_settings() {
    return app_.auto_weights_;
}

namespace {

/** @brief The last component of a bone path ("Hips/Spine" -> "Spine"), which names the object. */
std::string bone_leaf(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    return (slash == std::string::npos) ? path : path.substr(slash + 1);
}

} // namespace

bool WeightsPanel::bind_targets_(ObjectId& skin, ObjectId& rig) {
    skin = rig = 0;
    if (app_.playing() || app_.asset_view_()) return false;

    // The active object first, so selecting mesh + rig binds the mesh whichever went last.
    std::vector<ObjectId> candidates;
    if (app_.doc_.primary()) candidates.push_back(app_.doc_.primary());
    for (ObjectId id : app_.doc_.selection()) if (id != app_.doc_.primary()) candidates.push_back(id);
    for (ObjectId id : candidates) {
        const Node* n = app_.doc_.find(id);
        if (n && !app_.object_mesh_key_(app_.instances_panel_->effective_(*n)).empty()) { skin = id; break; }
    }
    if (!skin) return false;

    for (ObjectId id : candidates) {
        if (id != skin && app_.doc_.is_ancestor(id, skin)) { rig = id; break; }
    }
    // An armature selected beside the mesh: the bind parents the mesh under it.
    if (!rig) {
        for (ObjectId id : candidates) {
            if (id != skin && app_.rig_edit_target_of_(id)) { rig = id; break; }
        }
    }
    if (!rig) rig = app_.timeline_panel_->rig_of_(skin);
    if (!rig) rig = skin_rig_of_(skin);
    if (!rig) {
        if (const std::optional<ObjectId> parent = app_.doc_.parent_of(skin)) rig = *parent;
    }
    if (!rig || rig == skin) { rig = 0; return false; }
    if (app_.rig_edit_target_of_(rig)) {
        if (rig_has_bones_(rig)) return true;
        rig = 0;
        return false;
    }

    // A rig with no joint under it has nothing to deform with.
    for (const auto& [id, depth] : app_.timeline_panel_->rig_objects_(rig)) {
        if (id != rig && id != skin && app_.is_joint_object_(id)) return true;
    }
    rig = 0;
    return false;
}

ObjectId WeightsPanel::skin_rig_of_(ObjectId skin) const {
    for (std::optional<ObjectId> cur = app_.doc_.parent_of(skin); cur && *cur != 0; cur = app_.doc_.parent_of(*cur)) {
        if (app_.rig_edit_target_of_(*cur)) return *cur;
    }
    return 0;
}

bool WeightsPanel::rig_has_bones_(ObjectId rig) const {
    if (app_.rig_edit_object_ == rig) return !app_.rig_edit_.model.bones.empty();
    if (const auto* live = app_.sync_.live(rig)) {
        if (const auto* component = live->get_component<toy::rig::Rig>()) {
            if (component->bone_count() > 0) return true;
        }
    }
    // A Rig component the live scene has not built yet (added this frame) still names its file.
    const int ci = app_.doc_.find_component(rig, "Rig");
    if (ci < 0) return false;
    const Node* n = app_.doc_.find(rig);
    return n && !get_string(n->at("components").as_seq()[static_cast<size_t>(ci)], "rig").empty();
}

std::optional<RigModel> WeightsPanel::rig_model_of_(ObjectId rig) const {
    if (app_.rig_edit_object_ == rig) return app_.rig_edit_.model;
    std::string rel;
    const int ci = app_.doc_.find_component(rig, "Rig");
    if (ci >= 0) {
        if (const Node* n = app_.doc_.find(rig)) rel = get_string(n->at("components").as_seq()[static_cast<size_t>(ci)], "rig");
    }
    if (rel.empty()) {
        if (const auto* live = app_.sync_.live(rig)) {
            if (const auto* component = live->get_component<toy::rig::Rig>()) rel = component->rig_path;
        }
    }
    if (rel.empty()) return std::nullopt;
    const fs::path dir = (app_.doc_.path().empty() ? app_.sync_.fallback_path : app_.doc_.path()).parent_path();
    const fs::path path = coopa::yaml::resolve_variant(app_.engine_.assets().source().resolve(rel, dir.string()));
    try {
        if (!coopa::yaml::document_exists(path)) return std::nullopt;
        return RigModel::from_node(coopa::yaml::load_document(path));
    } catch (const std::exception& e) {
        app_.log_error("Bind to Rig: " + std::string(e.what()));
        return std::nullopt;
    }
}

std::string WeightsPanel::private_mesh_key_(ObjectId skin, const std::string& key) {
    bool shared = false;
    app_.doc_.for_each_object([&](const Node& n, int) {
        if (SceneDocument::id_of(n) != skin && app_.object_mesh_key_(n) == key) shared = true;
    });
    if (!shared) return key;

    const fs::path source = app_.resolve_mesh_key_(key);
    const Node* obj = app_.doc_.find(skin);
    const std::string suffix = obj ? get_string(*obj, "name", "skin") : std::string("skin");
    const size_t slash = key.find_last_of('/');
    const std::string prefix = (slash == std::string::npos) ? std::string() : key.substr(0, slash + 1);
    const std::string stem = (slash == std::string::npos) ? key : key.substr(slash + 1);
    std::string copy_stem = stem + "_" + suffix;
    for (char& ch : copy_stem) if (ch == ' ' || ch == '/') ch = '_';
    fs::path target = source.parent_path() / (copy_stem + ".yaml");
    for (int i = 1; coopa::yaml::document_exists(target); ++i) {
        target = source.parent_path() / (copy_stem + "_" + std::to_string(i) + ".yaml");
    }
    try {
        coopa::yaml::save_document(target, coopa::yaml::load_document(source));
    } catch (const std::exception& e) {
        app_.log_error("Bind to Rig: could not copy the shared mesh: " + std::string(e.what()));
        return key;
    }
    app_.project_.refresh();
    app_.log_info("Bind to Rig: other objects draw " + stem + ", so this one binds its own copy, " + target.stem().string());
    return prefix + target.stem().string();
}

std::vector<std::string> WeightsPanel::skinned_bone_names_(ObjectId skin) {
    std::vector<std::string> out;
    const Node* n = app_.doc_.find(skin);
    if (!n) return out;
    const Node& eff = app_.instances_panel_->effective_(*n);
    if (!eff.contains("components") || !eff.at("components").is_sequence()) return out;
    for (const auto& c : eff.at("components").as_seq()) {
        if (component_type(c) != "SkinnedMeshRenderer" || !c.contains("bones")) continue;
        if (!c.at("bones").is_sequence()) continue;
        for (const auto& b : c.at("bones").as_seq()) {
            if (b.is_string()) out.push_back(bone_leaf(b.get_value<std::string>()));
        }
    }
    return out;
}

std::vector<BoneSegments> WeightsPanel::rig_bone_segments_(ObjectId rig, ObjectId skin) {
    std::vector<BoneSegments> out;
    if (!rig || !skin) return out;
    // The rest pose is the bind pose, so a rig the Timeline has posed goes back to rest first.
    if (app_.anim_posed_ && app_.anim_rig_ == rig) { app_.timeline_panel_->anim_restore_rest_pose_(); app_.anim_posed_ = false; }

    const coopa::scene::SceneObject* skin_live = app_.sync_.live(skin);
    if (!skin_live || !skin_live->get_transform()) return out;
    const glm::mat4 to_mesh = glm::inverse(skin_live->get_transform()->transform().get_world_matrix());
    auto into_mesh = [&](const glm::vec3& world) { return glm::vec3(to_mesh * glm::vec4(world, 1.0f)); };

    const std::vector<std::string> only = skinned_bone_names_(skin);
    if (app_.rig_edit_target_of_(rig)) {
        const std::optional<RigModel> model = rig_model_of_(rig);
        const coopa::scene::SceneObject* rig_live = app_.sync_.live(rig);
        if (!model || !rig_live || !rig_live->get_transform()) return out;
        return bone_segments_from_rig(*model, to_mesh * rig_live->get_transform()->transform().get_world_matrix(), only);
    }
    for (const auto& [id, depth] : app_.timeline_panel_->rig_objects_(rig)) {
        if (id == rig || id == skin || !app_.is_joint_object_(id)) continue;
        const Node* node = app_.doc_.find(id);
        const std::string name = node ? get_string(*node, "name") : std::string();
        if (name.empty()) continue;
        if (!only.empty() && std::find(only.begin(), only.end(), name) == only.end()) continue;
        const coopa::scene::SceneObject* live = app_.sync_.live(id);
        if (!live || !live->get_transform()) continue;
        const glm::vec3 head(live->get_transform()->transform().get_world_matrix()[3]);
        BoneSegments bone;
        bone.name = name;
        for (const glm::vec3& tail : app_.bone_tails_(id, app_.origin_size_for_(id) * 2.0f)) {
            bone.segments.push_back({into_mesh(head), into_mesh(tail)});
        }
        if (!bone.segments.empty()) out.push_back(std::move(bone));
    }
    return out;
}

void WeightsPanel::report_bind_(const AutoWeightReport& report, const std::string& rig_name, size_t bones) {
    if (quiet_bind_) return;
    app_.log_info("Bound to " + rig_name + ": " + std::to_string(bones) + " bone(s), " +
             std::to_string(report.weighted_vertices) + " vertex/vertices weighted");
    if (report.fell_back_to_envelope) {
        app_.log_info("...the mesh has no surface to spread weights over, so envelopes were used instead");
    }
    if (!report.unsolved.empty()) {
        std::string names;
        for (const std::string& n : report.unsolved) names += (names.empty() ? "" : ", ") + n;
        app_.log_error("Automatic Weights: no solution for " + names + " -- those bones got no weights");
    }
    if (!report.foreign_groups.empty()) {
        std::string names;
        for (const std::string& n : report.foreign_groups) names += (names.empty() ? "" : ", ") + n;
        app_.log_info("...the mesh also has vertex groups no bone claims (" + names +
                 "); their weights still count toward each vertex's total");
    }
}

bool WeightsPanel::bind_to_rig_(ObjectId skin, ObjectId rig, BindWeights kind) {
    if (app_.playing() || app_.asset_view_() || app_.edit_object_) return false;
    if (app_.in_pose_mode_()) {
        app_.log_error("Bind to Rig: leave Pose Mode first -- a bind is made at the rig's rest pose");
        return false;
    }
    const Node* obj = app_.doc_.find(skin);
    if (!obj) return false;
    std::string key = app_.object_mesh_key_(app_.instances_panel_->effective_(*obj));
    if (key.empty()) { app_.log_error("Bind to Rig: that object has no mesh to bind"); return false; }
    fs::path path = app_.resolve_mesh_key_(key);
    if (!coopa::yaml::document_exists(path) || app_.assets_panel_->refuse_engine_asset_(path)) return false;

    // Under a Rig component the skin's vertices are read in RIG space (SkinnedMeshRenderer::
    // compute_palette), so a skin that does not already sit exactly on its rig has the
    // difference baked into the mesh and ends up a direct child of the rig, untransformed.
    const bool asset_rig = app_.rig_edit_target_of_(rig) != 0;
    glm::mat4 skin_to_rig(1.0f);
    bool bake = false;
    if (asset_rig) {
        const coopa::scene::SceneObject* skin_live = app_.sync_.live(skin);
        const coopa::scene::SceneObject* rig_live = app_.sync_.live(rig);
        if (!skin_live || !rig_live || !skin_live->get_transform() || !rig_live->get_transform()) return false;
        skin_to_rig = glm::inverse(rig_live->get_transform()->transform().get_world_matrix()) *
                      skin_live->get_transform()->transform().get_world_matrix();
        for (int c = 0; c < 4 && !bake; ++c) {
            for (int r = 0; r < 4; ++r) {
                if (std::abs(skin_to_rig[c][r] - (c == r ? 1.0f : 0.0f)) > 1e-5f) { bake = true; break; }
            }
        }
    }

    std::vector<BoneSegments> bones;
    if (bake) {
        // Weighted after the bake, so against the rig's own space.
        if (const std::optional<RigModel> model = rig_model_of_(rig)) {
            bones = bone_segments_from_rig(*model, glm::mat4(1.0f), skinned_bone_names_(skin));
        }
    } else {
        bones = rig_bone_segments_(rig, skin);
    }
    if (bones.empty()) { app_.log_error("Bind to Rig: " + app_.timeline_panel_->anim_name_of_(rig, "the rig") + " has no bones to deform with"); return false; }
    if (bake) {
        key = private_mesh_key_(skin, key);
        path = app_.resolve_mesh_key_(key);
    }
    if (!app_.activate_scene_mesh_(path)) return false;

    AutoWeightSettings settings = app_.auto_weights_;
    settings.method = (kind == BindWeights::Envelope) ? AutoWeightMethod::Envelope : AutoWeightMethod::Heat;
    AutoWeightReport report;
    const char* label = (kind == BindWeights::EmptyGroups) ? "Bind to Rig (Empty Groups)"
                      : (kind == BindWeights::Envelope)   ? "Bind to Rig (Envelope Weights)"
                                                          : "Bind to Rig (Automatic Weights)";
    app_.mesh_.edit(label, [&](EditMesh& m, MeshSelection&) {
        if (bake) bake_transform(m, skin_to_rig);
        report = (kind == BindWeights::EmptyGroups) ? add_empty_bone_groups(m, bones)
                                                    : apply_auto_weights(m, bones, settings);
    });
    app_.commit_scene_mesh_();
    ensure_skinned_renderer_(skin, rig, key);
    if (asset_rig && (bake || !app_.doc_.is_ancestor(rig, skin))) {
        const std::optional<ObjectId> parent = app_.doc_.parent_of(skin);
        if (!parent || *parent != rig) app_.apply_(app_.doc_.reparent(skin, rig));
        app_.apply_(app_.doc_.set_transform(skin, glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Bind to Rig"));
    }
    release_static_mesh_(skin, path);
    report_bind_(report, app_.timeline_panel_->anim_name_of_(rig, "the rig"), bones.size());
    return true;
}

void WeightsPanel::ensure_skinned_renderer_(ObjectId skin, ObjectId rig, const std::string& mesh_key) {
    const Node* obj = app_.doc_.find(skin);
    if (!obj) return;
    // `rig:` is only written when neither of the engine's own fallbacks would land on this rig:
    // the nearest Animator above the skin, or the skin's topmost ancestor.
    std::string rig_path;
    // A Rig component is found by the engine from the skin's ancestors, and the bind leaves the
    // skin under it.
    if (!app_.rig_edit_target_of_(rig) && app_.timeline_panel_->rig_of_(skin) != rig) {
        ObjectId top = skin;
        for (std::optional<ObjectId> cur = app_.doc_.parent_of(skin); cur && *cur != 0; cur = app_.doc_.parent_of(*cur)) top = *cur;
        if (top != rig) rig_path = app_.timeline_panel_->rig_path_of_(0, rig);
    }

    const int smr = app_.doc_.find_component(skin, "SkinnedMeshRenderer");
    if (smr >= 0) {
        Node comp = obj->at("components").as_seq()[static_cast<size_t>(smr)];
        comp["mesh_path"] = Node(mesh_key);
        if (rig_path.empty()) erase_key(comp, "rig"); else comp["rig"] = Node(rig_path);
        app_.apply_(app_.doc_.set_component(skin, smr, comp, "Bind to Rig"));
    } else {
        Node comp = default_component("SkinnedMeshRenderer");
        comp["mesh_path"] = Node(mesh_key);
        if (!rig_path.empty()) comp["rig"] = Node(rig_path);
        app_.apply_(app_.doc_.add_component(skin, comp));
    }
    // The skinned mesh is the SkinnedMeshRenderer's; its MeshRenderer supplies the material and
    // the draw alone (ClothRenderer's convention), so a leftover mesh_path there would draw the
    // undeformed bind pose over the top.
    const int mr = app_.doc_.find_component(skin, "MeshRenderer");
    if (mr >= 0) {
        const Node& existing = app_.doc_.find(skin)->at("components").as_seq()[static_cast<size_t>(mr)];
        if (!get_string(existing, "mesh_path").empty()) {
            Node comp = existing;
            erase_key(comp, "mesh_path");
            app_.apply_(app_.doc_.set_component(skin, mr, comp, "Bind to Rig"));
        }
    } else {
        app_.apply_(app_.doc_.add_component(skin, default_component("MeshRenderer")));
    }
}

void WeightsPanel::release_static_mesh_(ObjectId skin, const fs::path& path) {
    if (const auto* live = app_.sync_.live(skin)) {
        // Only an object drawing the file STATICALLY: one already being skinned keeps its
        // dynamic mesh on that same MeshRenderer, and only its SkinnedMeshRenderer puts it back.
        const bool already_skinned = live->get_component<toy::scene::SkinnedMeshRenderer>() != nullptr;
        if (!already_skinned) {
            if (auto* mr = live->get_component<coopa::gfx::engine::components::MeshRenderer>()) {
                mr->set_mesh({});
            }
        }
    }
    app_.mesh_cache_.clear();
    app_.mesh_resolve_cache_.clear();
    app_.engine_.assets().unload(coopa::asset::AssetId::from_path(path.string()));
}

bool WeightsPanel::regenerate_weights_from_rig_(BindWeights kind) {
    if (app_.playing() || !app_.mesh_.open()) return false;
    const ObjectId skin = app_.edit_object_;
    if (!skin) {
        app_.log_error("Automatic Weights: open the mesh from its object in the scene -- the rig under it is where the weights come from");
        return false;
    }
    ObjectId rig = app_.timeline_panel_->rig_of_(skin);
    if (!rig) rig = skin_rig_of_(skin);
    if (!rig) {
        if (const std::optional<ObjectId> parent = app_.doc_.parent_of(skin)) rig = *parent;
    }
    const std::vector<BoneSegments> bones = rig ? rig_bone_segments_(rig, skin) : std::vector<BoneSegments>{};
    if (bones.empty()) { app_.log_error("Automatic Weights: no rig with bones above this mesh"); return false; }

    AutoWeightSettings settings = app_.auto_weights_;
    settings.method = (kind == BindWeights::Envelope) ? AutoWeightMethod::Envelope : AutoWeightMethod::Heat;
    AutoWeightReport report;
    const char* label = (kind == BindWeights::EmptyGroups) ? "Vertex Groups from Rig"
                      : (kind == BindWeights::Envelope)   ? "Envelope Weights from Rig"
                                                          : "Automatic Weights from Rig";
    app_.mesh_.edit(label, [&](EditMesh& m, MeshSelection&) {
        report = (kind == BindWeights::EmptyGroups) ? add_empty_bone_groups(m, bones)
                                                    : apply_auto_weights(m, bones, settings);
    });
    if (app_.active_group_ >= app_.mesh_.mesh.groups.size()) app_.active_group_ = 0;
    report_bind_(report, app_.timeline_panel_->anim_name_of_(rig, "the rig"), bones.size());
    return true;
}

ObjectId WeightsPanel::body_of_rig_(ObjectId rig, ObjectId except) const {
    ObjectId body = 0;
    app_.doc_.for_each_object([&](const Node& n, int) {
        const ObjectId id = SceneDocument::id_of(n);
        if (body || id == except || id == rig || !app_.doc_.is_ancestor(rig, id)) return;
        if (app_.doc_.find_component(id, "SkinnedMeshRenderer") < 0) return;
        if (app_.doc_.find_component(id, "CharacterCloth") >= 0) return;
        body = id;
    });
    return body;
}

bool WeightsPanel::transfer_weights_onto_open_mesh_() {
    if (app_.playing() || !app_.mesh_.open() || !app_.edit_object_) return false;
    const ObjectId skin = app_.edit_object_;
    const ObjectId rig = skin_rig_of_(skin);
    const ObjectId body = rig ? body_of_rig_(rig, skin) : 0;
    if (!body) {
        app_.log_error("Transfer from Body: no other skinned mesh under this mesh's rig to take weights from");
        return false;
    }
    const Node* body_node = app_.doc_.find(body);
    const fs::path body_path = app_.resolve_mesh_key_(app_.object_mesh_key_(app_.instances_panel_->effective_(*body_node)));
    EditMesh source;
    try {
        source = mesh_from_node(coopa::yaml::load_document(body_path));
    } catch (const std::exception& e) {
        app_.log_error("Transfer from Body: " + std::string(e.what()));
        return false;
    }
    const glm::mat4 body_to_skin = glm::inverse(app_.world_of_(skin)) * app_.world_of_(body);
    WeightTransferReport report;
    app_.mesh_.edit("Transfer Weights from Body", [&](EditMesh& m, MeshSelection&) {
        report = transfer_weights(m, source, body_to_skin, 4);
    });
    if (app_.active_group_ >= app_.mesh_.mesh.groups.size()) app_.active_group_ = 0;
    app_.log_info("Transfer from Body: " + std::to_string(report.weighted_vertices) + " vertices took weights from " +
                  app_.timeline_panel_->anim_name_of_(body, "the body") + " (farthest " + std::to_string(report.max_distance) + " m from it)");
    return report.weighted_vertices > 0;
}

bool WeightsPanel::make_garment_(ObjectId garment, ObjectId rig) {
    if (app_.playing() || app_.asset_view_() || app_.edit_object_) return false;
    if (!app_.rig_edit_target_of_(rig)) {
        app_.log_error("Make Garment: select the garment mesh and a character with a Rig");
        return false;
    }
    const ObjectId body = body_of_rig_(rig, garment);
    // Read before the bind: the bind moves the garment's vertices into the rig's space, which
    // is where the body's are measured from here on.
    EditMesh source;
    glm::mat4 body_to_rig(1.0f);
    if (body) {
        const Node* body_node = app_.doc_.find(body);
        try {
            source = mesh_from_node(coopa::yaml::load_document(
                app_.resolve_mesh_key_(app_.object_mesh_key_(app_.instances_panel_->effective_(*body_node)))));
        } catch (const std::exception& e) {
            app_.log_error("Make Garment: " + std::string(e.what()));
            return false;
        }
        body_to_rig = glm::inverse(app_.world_of_(rig)) * app_.world_of_(body);
    }
    quiet_bind_ = body != 0;   // the weights come from the transfer below, which reports them
    const bool bound = bind_to_rig_(garment, rig, body ? BindWeights::EmptyGroups : BindWeights::Automatic);
    quiet_bind_ = false;
    if (!bound) return false;

    const Node* obj = app_.doc_.find(garment);
    if (!obj) return false;
    const std::string key = app_.object_mesh_key_(app_.instances_panel_->effective_(*obj));
    const fs::path path = app_.resolve_mesh_key_(key);
    if (!app_.activate_scene_mesh_(path)) return false;
    WeightTransferReport report;
    const float k_free_hem = 0.15f;   // metres the hem may travel
    bool seeded = false;
    app_.mesh_.edit("Make Garment", [&](EditMesh& m, MeshSelection&) {
        if (body) report = transfer_weights(m, source, body_to_rig, 4);
        if (!m.has_cloth()) {
            seeded = true;
            // Pinned along the top edge and free at the hem: a starting point to paint from.
            glm::vec3 lo, hi;
            m.bounds(lo, hi);
            cloth_channel_data(m, ClothChannel::MaxDistance);
            gradient_cloth_channel(m, ClothChannel::MaxDistance, glm::vec3(0, 0, hi.z), glm::vec3(0, 0, lo.z), 0.0f, k_free_hem);
        }
    });
    if (seeded) {
        // Cloth Paint opens on Max Distance with the heat map spanning the seeded range, so the
        // pinned top reads blue and the free hem red, and the brush lays down the hem's value.
        app_.active_cloth_channel_ = static_cast<int>(ClothChannel::MaxDistance);
        app_.cloth_display_max_[0] = k_free_hem;
        app_.cloth_paint_value_[0] = k_free_hem;
    }
    app_.commit_scene_mesh_();
    if (app_.doc_.find_component(garment, "CharacterCloth") < 0) {
        app_.apply_(app_.doc_.add_component(garment, default_component("CharacterCloth")));
    }
    // Cloth draws both faces, or the inside of a skirt is see-through.
    release_static_mesh_(garment, path);
    app_.log_info("Make Garment: " + app_.timeline_panel_->anim_name_of_(garment, "the garment") +
                  (body ? " follows " + app_.timeline_panel_->anim_name_of_(body, "the body") + "'s weights (" +
                              std::to_string(report.weighted_vertices) + " vertices)"
                        : std::string(" has automatic weights (the rig has no skinned body to copy from)")));
    app_.doc_.select(garment);
    // Cloth Paint shows its heat map on the live object, so it opens once the scene has been
    // rebuilt with the garment's new components -- entering first would lose the heat map to
    // that rebuild.
    app_.queue_rebuild_();
    app_.deferred_.push_back([&app = app_, garment] {
        if (app.document().find(garment) == nullptr) return;
        app.document().select(garment);
        app.set_interaction_mode(InteractionMode::ClothPaint);
    });
    return true;
}

void WeightsPanel::draw_auto_weights_panel_(imm::Context& ctx) {
    using I = imm::Icon;
    if (!ctx.collapsing_header("Auto Weights", false, nullptr, I::WeightPaint)) return;
    AutoWeightSettings& s = app_.auto_weights_;
    int method = static_cast<int>(s.method);
    if (ctx.combo("Falloff", &method, {"Bone Heat", "Envelope"})) s.method = static_cast<AutoWeightMethod>(method);
    ctx.tooltip("Falloff\nBone Heat spreads each bone's hold over the surface, so it cannot leak across a gap.\n"
                "Envelope measures straight-line distance instead -- rougher, but it needs no closed surface");
    if (s.method == AutoWeightMethod::Heat) {
        ctx.checkbox("Ignore Hidden Bones", &s.visibility);
        ctx.tooltip("Ignore Hidden Bones\nA bone only weights skin it can be seen from, so a bone passing\n"
                    "close behind a surface does not claim it");
    } else {
        ctx.slider_float("Reach", &s.envelope_falloff, 0.1f, 4.0f, "%.2f");
        ctx.tooltip("Reach\nHow far a bone pulls, as a multiple of its own length");
    }
    ctx.drag_int("Max Influences", &s.max_influences, 0.1f, 1, 4);
    ctx.tooltip("Max Influences\nBones kept per vertex. The engine skins at most four");
    ctx.slider_float("Weight Limit", &s.weight_limit, 0.0f, 0.5f, "%.3f");
    ctx.tooltip("Weight Limit\nWeights fainter than this are faded out and dropped");
    ctx.drag_int("Smooth", &s.smooth_iterations, 0.1f, 0, 10);
    ctx.tooltip("Smooth\nBlur passes over the result, for a softer handover at each joint");

    ObjectId skin = 0, rig = 0;
    const bool can_bind = app_.edit_object_ != 0 || bind_targets_(skin, rig);
    if (ctx.button("Generate from Rig", -1, can_bind, I::WeightPaint)) {
        regenerate_weights_from_rig_(s.method == AutoWeightMethod::Envelope ? BindWeights::Envelope
                                                                           : BindWeights::Automatic);
    }
    ctx.tooltip("Generate from Rig\nReplace this mesh's bone vertex groups with freshly generated weights");
    if (!can_bind) ctx.label_dim("Open the mesh from a rigged object to generate weights.");
}

} // namespace editor
} // namespace toy
