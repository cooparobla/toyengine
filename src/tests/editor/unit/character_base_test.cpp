/**
 * @file character_base_test.cpp
 * @brief The starter character is a mesh worth continuing to edit: quads only, closed and
 *        facing outward, exactly mirrored across X, with a closed edge loop round every limb,
 *        and weighted to a mirrored rig with at most the four influences the engine skins.
 */

#include <coopa/testing/test.h>

#include "editor/mesh/character_base.h"
#include "editor/rig/bone_names.h"
#include "editor/support/mesh_checks.h"

#include <cmath>
#include <map>
#include <set>

COOPA_TEST_SUITE("character_base");

namespace toy::editor::testing {

using namespace coopa::test;

namespace {

/** @brief The index of the vertex mirrored across X from `v`, or -1. */
int mirror_of(const EditMesh& m, uint32_t v) {
    const glm::vec3 want(-m.positions[v].x, m.positions[v].y, m.positions[v].z);
    for (size_t i = 0; i < m.positions.size(); ++i) {
        if (glm::length(m.positions[i] - want) < 1e-5f) return static_cast<int>(i);
    }
    return -1;
}

/** @brief Vertex -> the vertices it shares an edge with. */
std::map<uint32_t, std::set<uint32_t>> neighbours(const EditMesh& m) {
    std::map<uint32_t, std::set<uint32_t>> out;
    for (const Face& f : m.faces) {
        for (size_t i = 0; i < f.corners.size(); ++i) {
            const uint32_t a = f.corners[i].v, b = f.corners[(i + 1) % f.corners.size()].v;
            out[a].insert(b);
            out[b].insert(a);
        }
    }
    return out;
}

/** @brief Whether the +X vertices at height `z` between `x_lo` and `x_hi` form one closed loop. */
bool closed_loop_at(const EditMesh& m, float z, float x_lo, float x_hi, size_t& count) {
    std::set<uint32_t> ring;
    for (size_t v = 0; v < m.positions.size(); ++v) {
        const glm::vec3& p = m.positions[v];
        if (std::abs(p.z - z) < 1e-4f && p.x > x_lo && p.x < x_hi) ring.insert(static_cast<uint32_t>(v));
    }
    count = ring.size();
    if (ring.size() < 4) return false;
    const auto near = neighbours(m);
    for (uint32_t v : ring) {
        size_t in_ring = 0;
        for (uint32_t n : near.at(v)) in_ring += ring.count(n);
        if (in_ring != 2) return false;
    }
    // One loop, not two: walk it and see that it visits every vertex.
    std::set<uint32_t> seen;
    uint32_t cur = *ring.begin();
    while (seen.insert(cur).second) {
        for (uint32_t n : near.at(cur)) if (ring.count(n) && !seen.count(n)) { cur = n; break; }
    }
    return seen.size() == ring.size();
}

} // namespace

/** @brief Quads only, closed, consistently wound, one piece with no handles, facing outward. */
COOPA_TEST(the_body_is_a_closed_all_quad_surface_facing_out) {
    const CharacterBase c = build_character_base();
    const EditMesh& m = c.mesh;
    require(!m.faces.empty(), "the body has faces");
    bool quads = true;
    for (const Face& f : m.faces) quads &= f.corners.size() == 4;
    expect(quads, "every face is a quad");
    expect(m.faces.size() < 400, "it stays low-poly (" + std::to_string(m.faces.size()) + " faces)");
    expect(closed_and_consistent(m), "it is closed with consistent winding");
    expect(euler(m) == 2, "it is one surface with no handles (V-E+F = " + std::to_string(euler(m)) + ")");

    // Signed volume: positive when the faces point outward.
    float volume = 0.0f;
    for (const Face& f : m.faces) {
        const glm::vec3& a = m.positions[f.corners[0].v];
        for (size_t i = 1; i + 1 < f.corners.size(); ++i) {
            volume += glm::dot(a, glm::cross(m.positions[f.corners[i].v], m.positions[f.corners[i + 1].v])) / 6.0f;
        }
    }
    expect(volume > 0.01f, "its faces point outward (signed volume " + std::to_string(volume) + ")");

    glm::vec3 lo, hi;
    m.bounds(lo, hi);
    expect_near(lo.z, 0.0f, 1e-5f, "it stands on Z = 0");
    expect_near(hi.z, 1.76f, 1e-4f, "and is as tall as asked");
}

/** @brief Every vertex has its mirror image, and the centre line is a row of vertices. */
COOPA_TEST(the_body_is_mirrored_across_x_with_a_centre_loop) {
    const EditMesh m = build_character_base().mesh;
    bool mirrored = true;
    size_t on_centre = 0;
    for (size_t v = 0; v < m.positions.size(); ++v) {
        mirrored &= mirror_of(m, static_cast<uint32_t>(v)) >= 0;
        on_centre += std::abs(m.positions[v].x) < 1e-6f ? 1 : 0;
    }
    expect(mirrored, "every vertex has a mirror image across X");
    expect(on_centre >= 8, "a row of vertices lies exactly on X = 0 (" + std::to_string(on_centre) + ")");
}

/** @brief A closed edge loop runs round each limb on both sides of every joint. */
COOPA_TEST(every_limb_carries_closed_edge_loops_at_its_joints) {
    const EditMesh m = build_character_base().mesh;
    size_t n = 0;
    expect(closed_loop_at(m, 0.43f, 0.0f, 0.20f, n), "a loop below the knee (" + std::to_string(n) + " vertices)");
    expect(closed_loop_at(m, 0.51f, 0.0f, 0.20f, n), "a loop above the knee (" + std::to_string(n) + " vertices)");
    expect(closed_loop_at(m, 0.10f, 0.0f, 0.20f, n), "a loop at the ankle (" + std::to_string(n) + " vertices)");
    expect(closed_loop_at(m, 1.54f, -1.0f, 1.0f, n), "a loop round the neck (" + std::to_string(n) + " vertices)");
    expect(closed_loop_at(m, 1.10f, -0.20f, 0.20f, n), "a loop round the waist (" + std::to_string(n) + " vertices)");
}

/** @brief The arms stand out from the body (an A-pose), each ringed by loops at its joints. */
COOPA_TEST(the_arms_are_held_out_in_an_a_pose_with_loops_at_their_joints) {
    const CharacterBase c = build_character_base();
    const EditMesh& m = c.mesh;
    const RigModelBone& hand = c.rig.bones[static_cast<size_t>(c.rig.find_bone("hand_r"))];
    const RigModelBone& thigh = c.rig.bones[static_cast<size_t>(c.rig.find_bone("thigh_r"))];
    expect(hand.head.x > thigh.head.x + 0.3f, "the hand stands well out from the hip (" + std::to_string(hand.head.x) + " m from centre)");
    expect(hand.head.z < c.rig.bones[static_cast<size_t>(c.rig.find_bone("upper_arm_r"))].head.z, "...and below the shoulder");

    // A joint's loop: the vertices shared between the bone above it and the bone below it form
    // one closed ring of six.
    const auto near = neighbours(m);
    auto ring_between = [&](const std::string& a, const std::string& b) {
        std::set<uint32_t> ring;
        for (uint32_t v = 0; v < m.weights.size(); ++v) {
            bool has_a = false, has_b = false;
            for (const VertexWeight& w : m.weights[v]) {
                has_a |= m.groups[w.group] == a;
                has_b |= m.groups[w.group] == b;
            }
            if (has_a && has_b && m.positions[v].x > 0.0f) ring.insert(v);
        }
        return ring;
    };
    for (const auto& [above, below] : {std::pair<const char*, const char*>{"lower_arm_r", "hand_r"}}) {
        const std::set<uint32_t> ring = ring_between(above, below);
        bool closed = ring.size() == 6;
        for (uint32_t v : ring) {
            size_t in_ring = 0;
            for (uint32_t n : near.at(v)) in_ring += ring.count(n);
            closed &= in_ring == 2;
        }
        expect(closed, std::string("a closed loop of six rings the joint between ") + above + " and " + below + " (" +
                           std::to_string(ring.size()) + " vertices)");
    }
}

/** @brief Every vertex is held, by rig bones only, summing to 1, within the engine's four. */
COOPA_TEST(every_vertex_is_weighted_to_the_rig_and_the_sides_mirror) {
    const CharacterBase c = build_character_base();
    const EditMesh& m = c.mesh;
    require(m.weights.size() == m.positions.size(), "weights run parallel to the vertices");
    for (const std::string& g : m.groups) {
        expect(c.rig.find_bone(g) >= 0, "group '" + g + "' names a bone of the rig");
    }
    bool held = true, sums = true, few = true, sides = true;
    for (size_t v = 0; v < m.weights.size(); ++v) {
        float sum = 0.0f;
        for (const VertexWeight& w : m.weights[v]) sum += w.weight;
        held &= !m.weights[v].empty();
        sums &= std::abs(sum - 1.0f) < 1e-5f;
        few &= m.weights[v].size() <= 4;

        const int other = mirror_of(m, static_cast<uint32_t>(v));
        if (other < 0) { sides = false; continue; }
        for (const VertexWeight& w : m.weights[v]) {
            const std::string& name = m.groups[w.group];
            const std::string want = mirrored_bone_name(name).value_or(name);
            bool found = false;
            for (const VertexWeight& o : m.weights[static_cast<size_t>(other)]) {
                found |= m.groups[o.group] == want && std::abs(o.weight - w.weight) < 1e-6f;
            }
            sides &= found;
        }
    }
    expect(held, "every vertex has at least one weight");
    expect(sums, "every vertex's weights sum to 1");
    expect(few, "no vertex has more than four influences");
    expect(sides, "a vertex's mirror image is held by the mirrored bones, by the same amounts");
}

/** @brief The rig pairs its sides by name and position, and every bone holds some of the body. */
COOPA_TEST(the_rig_is_mirrored_by_name_and_every_bone_holds_skin) {
    const CharacterBase c = build_character_base();
    require(c.rig.bones.size() == 17, "the mannequin's seventeen bones");
    for (const RigModelBone& b : c.rig.bones) {
        const auto other = mirrored_bone_name(b.name);
        if (!other) {
            expect(std::abs(b.head.x) < 1e-6f && std::abs(b.tail.x) < 1e-6f, "centre bone '" + b.name + "' lies on X = 0");
            continue;
        }
        const int oi = c.rig.find_bone(*other);
        require(oi >= 0, "'" + b.name + "' has its partner '" + *other + "'");
        const RigModelBone& o = c.rig.bones[static_cast<size_t>(oi)];
        expect(glm::length(glm::vec3(-o.head.x, o.head.y, o.head.z) - b.head) < 1e-6f, "'" + b.name + "' mirrors its partner's head");
        expect(b.parent >= 0 && static_cast<size_t>(b.parent) < c.rig.bones.size(), "'" + b.name + "' has a parent");
    }
    expect(c.rig.bones[static_cast<size_t>(c.rig.find_bone("upper_arm_l"))].head.x < 0.0f, "the _l side is on -X, as the mannequin's is");
    std::set<uint32_t> used;
    for (const auto& per_vertex : c.mesh.weights) for (const VertexWeight& w : per_vertex) used.insert(w.group);
    expect(used.size() == c.rig.bones.size(), "every bone holds at least one vertex (" + std::to_string(used.size()) + " of 17)");
}

/** @brief The size parameters scale the body and the rig together. */
COOPA_TEST(height_and_build_scale_mesh_and_rig_together) {
    CharacterBaseParams p;
    p.height = 0.88f;
    p.width = 2.0f;
    const CharacterBase small = build_character_base(p);
    const CharacterBase base = build_character_base();
    glm::vec3 lo, hi, blo, bhi;
    small.mesh.bounds(lo, hi);
    base.mesh.bounds(blo, bhi);
    expect_near(hi.z, 0.88f, 1e-4f, "half the height is half as tall");
    expect_near(hi.x, bhi.x, 1e-4f, "half the height at double the width is as wide as the default");
    expect_near(small.rig.bones[0].head.z, base.rig.bones[0].head.z * 0.5f, 1e-5f, "the rig scales with the mesh");
}

} // namespace toy::editor::testing
