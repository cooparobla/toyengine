/**
 * @file weights.h
 * @brief Binding a mesh to a rig, Blender's "Armature Deform with Automatic Weights": the rig's
 *        joints become vertex groups and every vertex is weighted to the bones around it, so a
 *        rig put under a mesh deforms it without a single stroke of Weight Paint.
 *
 * The weights come from toy::scene::compute_auto_weights() through mesh/auto_weights.h; this
 * file resolves WHAT to bind -- which object is the skin, which is the rig, and where that
 * rig's bones run at its REST pose, since the rest pose is the bind pose. Object Mode's
 * Object > Parent menu binds (adding the SkinnedMeshRenderer as it goes); Weight Paint's
 * Weights menu and its Auto Weights panel re-run the generator on an already bound mesh.
 *
 * One class per panel, owning its own state (see editor/app/README.md). EditorApp holds it
 * behind a forward declaration, so editing this header recompiles this panel and
 * editor_app.cpp -- not every panel.
 */

#ifndef TOYEDITOR_APP_UI_WEIGHTS_H
#define TOYEDITOR_APP_UI_WEIGHTS_H

#include "editor/app/editor_panel.h"

#include "editor/mesh/auto_weights.h"   // AutoWeightReport, AutoWeightSettings
#include "editor/rig/rig_model.h"

#include <optional>
#include <string>

namespace toy::editor {

/** @brief See the file doc. */
class WeightsPanel : public EditorPanel {
public:
    using EditorPanel::EditorPanel;

    /// EditorApp owns this panel and drives it; the declarations below keep the access level
    /// they had inside EditorApp's body.
    friend class EditorApp;

    // Called by sibling panels, so part of this panel's interface.
    bool bind_targets_(ObjectId& skin, ObjectId& rig);
    bool bind_to_rig_(ObjectId skin, ObjectId rig, BindWeights kind);

    // Called by sibling panels, so part of this panel's interface.
    bool regenerate_weights_from_rig_(BindWeights kind);

    /**
     * @brief The skinned body a garment under `rig` would take its weights from: the first
     *        object under the rig with a SkinnedMeshRenderer and no CharacterCloth, other
     *        than `except`.
     * @return 0 when the rig has no such body.
     */
    ObjectId body_of_rig_(ObjectId rig, ObjectId except) const;

    /** @brief Weight Paint's Weights > Transfer from Body, on the open mesh. */
    bool transfer_weights_onto_open_mesh_();

    /**
     * @brief Object > Parent > Make Garment: binds `garment` to `rig` with the body's weights,
     *        makes it cloth, and opens Cloth Paint on it.
     *
     * The garment's weights are transferred from the rig's skinned body (automatic weights
     * when the rig has none), its Max Distance is seeded pinned at the top and free at the
     * hem when the mesh has no cloth paint yet, and it gains a CharacterCloth.
     */
    bool make_garment_(ObjectId garment, ObjectId rig);

    /// Set while a larger command runs a bind as one of its steps and reports the outcome
    /// itself: the bind's own status lines would only describe an intermediate state.
    bool quiet_bind_ = false;
    void draw_auto_weights_panel_(imm::Context& ctx);

public:
    /** @brief What a bind writes into the vertex groups (Blender's three parenting options). */

private:

    /**
     * @brief The skin mesh and the rig a bind would use, from the selection.
     *
     * The skin is the selected object with a mesh (the active one first). The rig is another
     * selected object that is an ancestor of it, else another selected object carrying a `Rig`
     * (an armature beside the mesh), else the nearest Animator or `Rig` above it, else its
     * parent.
     *
     * @return False when the selection offers no mesh, or no rig with a bone in it.
     */

    /**
     * @brief `rig`'s deform bones, their segments in `skin`'s object space, at the rest pose.
     *
     * A rig carrying a `Rig` component supplies its asset's bones (rig/rig_bone_segments.h).
     * The rest of this describes a rig made of joint objects.
     *
     * Every joint under the rig deforms (is_joint_object_(): not a mesh, a camera or a light),
     * except the rig root itself -- the skin already hangs off that, so weighting it would only
     * take weight from the first real bone. A `bones:` list on the SkinnedMeshRenderer narrows
     * the set to exactly those, as the engine's palette does. The segments are the ones the
     * viewport draws as bone glyphs: joint -> each child joint.
     */
    std::vector<BoneSegments> rig_bone_segments_(ObjectId rig, ObjectId skin);

    /** @brief The nearest object above `skin` carrying a `Rig` component, or 0. */
    ObjectId skin_rig_of_(ObjectId skin) const;

    /**
     * @brief Whether `rig` carries a `Rig` component with at least one bone to bind to.
     *
     * Reads the live component when there is one and the document's `rig:` path otherwise, so
     * it costs no file load and can gate a menu item every frame.
     */
    bool rig_has_bones_(ObjectId rig) const;

    /**
     * @brief The rest skeleton of the `Rig` component on `rig`: the model Rig Edit holds open
     *        when that is this rig, else the rig asset file loaded afresh.
     * @return nullopt when `rig` has no Rig component or its asset cannot be read.
     */
    std::optional<RigModel> rig_model_of_(ObjectId rig) const;

    /**
     * @brief A mesh key naming a private copy of `key`'s file for `skin`, when another object
     *        in the scene draws the same file; `key` itself when `skin` is its only user.
     *
     * A bind that bakes the mesh into rig space rewrites the file, which would move every
     * other object drawing it.
     */
    std::string private_mesh_key_(ObjectId skin, const std::string& key);

    /** @brief The SkinnedMeshRenderer's `bones:` entries on `skin` (by name; empty = all joints). */
    std::vector<std::string> skinned_bone_names_(ObjectId skin);

    /**
     * @brief Binds `skin` to `rig`: weights its mesh file and makes the object a skinned one.
     *
     * Writes the weights as one undoable mesh edit, saves the mesh (Object Mode's usual
     * commit), then ensures the object carries `SkinnedMeshRenderer { mesh_path }` with its
     * MeshRenderer left holding the material alone -- and `rig:` only when neither of the
     * engine's fallbacks would find this rig on their own.
     *
     * Under a `Rig` component the skin's vertices are read in the rig's space, so the bind
     * bakes the skin's offset from the rig into the mesh and leaves the object a direct child
     * of the rig with an identity transform: the mesh stays where it was on screen.
     */

    /** @brief Moves `skin`'s mesh onto a SkinnedMeshRenderer, adding one if it has none. */
    void ensure_skinned_renderer_(ObjectId skin, ObjectId rig, const std::string& mesh_key);

    /**
     * @brief Lets go of `path` as a static mesh, so the SkinnedMeshRenderer can claim it.
     *
     * An AssetManager slot is keyed by the file's path alone and refuses to reinterpret one C++
     * type's payload as another's, so while anything still holds the file as a
     * `data::Mesh`, loading it as a `SkinnedMeshSource` fails and the bound mesh never appears.
     * Binding is exactly the moment the object stops using the file statically: drop the live
     * MeshRenderer's handle and evict the slot before the rebuild asks for the skinned form.
     * A file some OTHER object still draws statically keeps its slot pinned, so the eviction is
     * a no-op and the AssetManager logs the type clash -- one mesh file cannot be both at once.
     */
    void release_static_mesh_(ObjectId skin, const fs::path& path);

    /** @brief Logs what a bind wrote, and what it could not. */
    void report_bind_(const AutoWeightReport& report, const std::string& rig_name, size_t bones);

    /** @brief Weight Paint's Weights menu: re-generates the open mesh's weights from its rig. */

    /** @brief Properties > Tool > Auto Weights (Weight Paint): the generator's settings and button. */

public:
    /** @brief Object > Parent > Make Garment, on the selection's mesh and rig. */
    bool make_garment_from_selection() {
        ObjectId skin = 0, rig = 0;
        return bind_targets_(skin, rig) && make_garment_(skin, rig);
    }

    /** @brief Object > Parent > Bind to Rig: binds the selection's mesh to its rig. */
    bool bind_selection_to_rig(BindWeights kind) {
        ObjectId skin = 0, rig = 0;
        return bind_targets_(skin, rig) && bind_to_rig_(skin, rig, kind);
    }
    /** @brief Weights > Automatic Weights from Rig, on the mesh already open in Weight Paint. */
    bool regenerate_weights_from_rig(BindWeights kind) { return regenerate_weights_from_rig_(kind); }
    /** @brief The settings the bind commands and the Auto Weights panel share. */
    AutoWeightSettings& auto_weight_settings();
    /** @brief The skin and rig a bind would use (both 0 when the selection offers none). */
    bool bind_targets(ObjectId& skin, ObjectId& rig) { return bind_targets_(skin, rig); }

private:
};

} // namespace toy::editor

#endif // TOYEDITOR_APP_UI_WEIGHTS_H
