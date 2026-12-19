/**
 * @file character_base.h
 * @brief A starter humanoid: a very simple body mesh and a matching rig, already weighted,
 *        meant to be reshaped in Edit Mode rather than used as it comes.
 *
 * The mesh is box-modelled on a bent lattice: each body part is a run of lattice cells and the
 * surface is the cells' outer faces. That is what gives it the properties a mesh needs to be
 * pleasant to keep editing:
 *
 * - **Quads only**, and closed (every edge has exactly two faces).
 * - **Edge loops everywhere**: every lattice plane that crosses a limb is a closed loop around
 *   it, so Loop Cut and Edge Slide work on any part, and each joint (ankle, knee, hip, waist,
 *   shoulder, elbow, wrist, neck) sits between two loops.
 * - **Exactly mirrored across X**, with a loop of vertices on X = 0, so Edit Mode's X symmetry
 *   and Weight Paint's mirror both pair every vertex.
 *
 * The character stands in an A-pose: arms swung out from the shoulders, hands well clear of the
 * hips. That is what lets a garment modelled round the waist be bound by closeness -- with the
 * arms hanging straight down, the hands would be the nearest skin to its sides.
 *
 * The rig takes the mannequin's bone names (`assets/rigs/mannequin.yaml`) and conventions: +Z
 * up, facing +Y, the `_l` side on -X. Its spine and legs rest in the mannequin's directions; its
 * arms do not, so a clip keyed for the mannequin's arms does not carry over.
 *
 * Weights are assigned by the generator from each vertex's place on the lattice -- at most two
 * bones per vertex, summing to 1 -- so the result does not depend on an automatic-weights solve.
 *
 * Pure (no GPU, no UI, no SceneObject).
 */

#ifndef TOYEDITOR_MESH_CHARACTER_BASE_H
#define TOYEDITOR_MESH_CHARACTER_BASE_H

#include "edit_mesh.h"

#include "editor/rig/rig_model.h"

namespace toy::editor {

/** @brief What Add > Character's Adjust Last Operation panel edits. */
struct CharacterBaseParams {
    float height = 1.76f;   ///< Sole to crown, metres. Everything scales with it.
    float width = 1.0f;     ///< Sideways build: scales X on top of the height.
    float depth = 1.0f;     ///< Front-to-back build: scales Y on top of the height.

    bool operator==(const CharacterBaseParams& o) const {
        return height == o.height && width == o.width && depth == o.depth;
    }
};

/** @brief The starter character: its body and the skeleton the body's vertex groups name. */
struct CharacterBase {
    EditMesh mesh;   ///< Weighted body; one vertex group per bone that holds any of it.
    RigModel rig;    ///< Rest skeleton in the same space as the mesh.
};

/**
 * @brief Builds the starter character standing on Z = 0, centred on X = 0, facing +Y.
 * @param params Overall size and build.
 * @return The body mesh and its rig.
 */
CharacterBase build_character_base(const CharacterBaseParams& params = {});

} // namespace toy::editor

#endif // TOYEDITOR_MESH_CHARACTER_BASE_H
