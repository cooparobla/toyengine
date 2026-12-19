/**
 * @file ik_system.h
 * @brief IkSystem: solves every rig-space ChainIK / TwoBoneIK / LookAtIK each frame, between
 *        the Animation phase (300, where SkeletalAnimator writes the animated pose) and
 *        RigPoseSystem/BoneAttachment/TransformResolve.
 *
 * Order within a frame: every solver, by `priority` (lower first); equal priorities run
 * every ChainIK, then every TwoBoneIK, then every LookAtIK, each in scene pre-order -- a
 * spine settles before the arms hanging from it, and a head turn rides on both. Mirrors
 * toy::anim::IkSystem's ordering exactly; there is no driver pass here (toyengine's FootIK
 * stays an toy::anim::IkDriver, since its pre/post-solve split is about ground probes, not
 * about this module's bone addressing -- see toyengine/scene/foot_ik.h).
 */

#ifndef TOYENGINE_RIG_IK_SYSTEM_H
#define TOYENGINE_RIG_IK_SYSTEM_H

#include <toyengine/rig/ik_components.h>
#include <coopa/scene/scene.h>
#include <coopa/scene/scene_system.h>

#include <algorithm>
#include <iterator>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace toy {
namespace rig {

/** @brief IkSystem's update order: between the Animation phase (300) and RigPoseSystem (340). */
constexpr int k_ik_update_order = 320;

/**
 * @class IkSystem
 * @brief Runs every rig-space IK solver once per frame, in Play and in edit mode (see file doc).
 */
class IkSystem : public coopa::scene::ISceneSystem {
public:
    const char* system_name() const override { return "RigIK"; }

    /// @brief True: an IK setup is visible while it is authored, with no Play needed.
    bool runs_in_edit_mode() const override { return true; }

    void execute(coopa::scene::Scene& scene, const coopa::scene::FrameContext& ctx) override {
        _solvers.clear();
        for (const auto& root : scene.root_objects()) {
            root->for_each_recursive([this](const coopa::scene::SceneObject& obj) {
                if (!obj.active()) return;
                for (const auto& comp : obj.components()) {
                    if (auto* ik = dynamic_cast<IkComponent*>(comp.get())) _solvers.push_back(ik);
                }
            });
        }
        std::stable_sort(_solvers.begin(), _solvers.end(), [](const IkComponent* a, const IkComponent* b) {
            if (a->priority != b->priority) return a->priority < b->priority;
            return static_cast<int>(a->ik_kind()) < static_cast<int>(b->ik_kind());
        });
        const float dt = ctx.delta_time;
        if (scene.is_simulating()) {
            _edit.clear();
            for (IkComponent* s : _solvers) s->solve(dt);
            return;
        }

        // Edit mode. No clip rewrites the pose each frame here, so a solve left in the pose
        // buffer would be the next frame's input: a weight below 1 would creep to the target,
        // and moving a target away would never give the limb back. Each rig's pose from BEFORE
        // the solve is therefore kept, and put back before the next one -- except on a bone
        // something else has written since (a pose edit, a scrubbed clip), which is taken as
        // that bone's pose from then on.
        // An editor rebuilds objects as they are edited (a target moved through the inspector is
        // destroyed and made again), so the rig, target and pole a solver resolved last frame
        // may be gone. Each solver resolves them afresh every edit-mode frame.
        for (IkComponent* s : _solvers) {
            s->rebind();
            s->bind();
        }
        std::vector<Rig*> rigs;
        for (IkComponent* s : _solvers) {
            if (Rig* r = s->rig(); r && std::find(rigs.begin(), rigs.end(), r) == rigs.end()) rigs.push_back(r);
        }
        for (auto it = _edit.begin(); it != _edit.end();) {
            it = (std::find(rigs.begin(), rigs.end(), it->first) == rigs.end()) ? _edit.erase(it) : std::next(it);
        }
        for (Rig* r : rigs) {
            EditPose& kept = _edit[r];
            const std::size_t n = r->bone_count();
            // The mutable accessor sizes the pose buffer to the asset when a rig has loaded but
            // not yet been read; the const one below assumes that has happened.
            if (n > 0) (void)r->pose(0);
            if (kept.solved.size() == n && kept.unsolved.size() == n) {
                for (std::size_t i = 0; i < n; ++i) {
                    const Rig::PoseChannel& cur = std::as_const(*r).pose(i);
                    if (same_(cur, kept.solved[i]) && !same_(cur, kept.unsolved[i])) r->pose(i) = kept.unsolved[i];
                }
            }
            kept.unsolved.resize(n);
            for (std::size_t i = 0; i < n; ++i) kept.unsolved[i] = std::as_const(*r).pose(i);
        }
        for (IkComponent* s : _solvers) s->solve(dt);
        for (Rig* r : rigs) {
            EditPose& kept = _edit[r];
            const std::size_t n = r->bone_count();
            kept.solved.resize(n);
            for (std::size_t i = 0; i < n; ++i) kept.solved[i] = std::as_const(*r).pose(i);
        }
    }

    /** @brief This frame's solvers in solve order. */
    const std::vector<IkComponent*>& solve_order() const { return _solvers; }

    /**
     * @brief In edit mode: bone `i` of `rig`'s pose as it stood before this frame's IK solve,
     *        or null when `rig` has no solver or the scene is simulating.
     *
     * What an editor reads to key or show the pose the user authored, separately from where
     * IK put the bone.
     */
    const Rig::PoseChannel* unsolved_pose(const Rig* rig, std::size_t i) const {
        for (const auto& [r, kept] : _edit) {
            if (r == rig && i < kept.unsolved.size()) return &kept.unsolved[i];
        }
        return nullptr;
    }

private:
    /// One rig's pose either side of the edit-mode solve. Keyed by pointer, and dropped the
    /// frame no solver names that rig any more, so an entry is never read after its rig died.
    struct EditPose {
        std::vector<Rig::PoseChannel> unsolved;
        std::vector<Rig::PoseChannel> solved;
    };

    static bool same_(const Rig::PoseChannel& a, const Rig::PoseChannel& b) {
        return a.location == b.location && a.rotation == b.rotation && a.scale == b.scale;
    }

    std::vector<IkComponent*> _solvers;
    std::unordered_map<Rig*, EditPose> _edit;
};

/**
 * @brief Constructs an IkSystem and registers it at k_ik_update_order (320).
 * @return Non-owning pointer to the installed system.
 */
inline IkSystem* install_ik_system(coopa::scene::Scene& scene) {
    auto sys = std::make_unique<IkSystem>();
    IkSystem* raw = sys.get();
    scene.add_system(std::move(sys), k_ik_update_order);
    return raw;
}

} // namespace rig
} // namespace toy

#endif // TOYENGINE_RIG_IK_SYSTEM_H
