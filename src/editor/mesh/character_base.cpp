#include "editor/mesh/character_base.h"

#include "editor/mesh/primitives.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace toy {
namespace editor {

namespace {

// The lattice. X planes run 0..8 with 4 on the centre line; `a` below is the distance from the
// centre in planes: 0 centre, 1 leg inside / neck side, 2 torso and leg outside, 3 arm inside,
// 4 arm outside. Y planes: 0 back, 1 middle, 2 front, 3 toe tip. Z planes: 0..14, sole to crown.
constexpr int k_nx = 9, k_ny = 4, k_nz = 15;
constexpr int k_centre = 4;

// Z plane heights for a 1.76 m character.
constexpr std::array<float, k_nz> k_z = {0.00f, 0.10f, 0.28f, 0.43f, 0.51f, 0.70f, 0.86f, 0.98f,
                                         1.10f, 1.18f, 1.36f, 1.47f, 1.54f, 1.65f, 1.76f};
// Named Z planes.
constexpr int k_ankle = 1, k_knee_lo = 3, k_knee_hi = 4, k_hand = 5, k_crotch = 6, k_hip = 7, k_waist = 8,
              k_ribs = 9, k_armpit = 10, k_shoulder = 11, k_jaw = 12;

constexpr float k_design_height = 1.76f;

// The A-pose: each arm is modelled hanging straight down and then swung out from its shoulder
// by this much, so the hands stand clear of the hips. Lattice space, before any scaling.
constexpr float k_arm_swing_degrees = 35.0f;
constexpr float k_shoulder_x = 0.2525f;
constexpr float k_shoulder_z = 1.42f;

/** @brief `p` (on the +X side, lattice space) swung out about the shoulder by the A-pose angle. */
glm::vec3 swing_arm(const glm::vec3& p) {
    const float angle = k_arm_swing_degrees * 3.14159265358979f / 180.0f;
    const float c = std::cos(angle), s = std::sin(angle);
    const float dx = p.x - k_shoulder_x, dz = p.z - k_shoulder_z;
    return {k_shoulder_x + dx * c - dz * s, p.y, k_shoulder_z + dx * s + dz * c};
}

/** @brief Whether the cell at column `c` (0..7), Y layer `l` (0..2), Z layer `j` (0..13) is body. */
bool occupied(int c, int l, int j) {
    if (c < 0 || c >= k_nx - 1 || l < 0 || l >= k_ny - 1 || j < 0 || j >= k_nz - 1) return false;
    const int r = (c >= k_centre) ? c - k_centre : (k_centre - 1) - c;   // 0 centre column .. 3 arm
    if (l == 2) return r == 1 && j == 0;                                  // the toes
    if (r == 0) return j >= k_crotch && j < k_nz - 1;                     // torso centre, neck, head
    if (r == 1) return j < k_shoulder;                                    // leg, then torso side
    if (r == 2) return j == k_armpit;                                     // the shoulder bridge
    return j >= k_hand && j < k_shoulder;                                 // the arm and hand
}

/** @brief The lattice point at (`a` planes from centre, Y plane `yi`, Z plane `k`), +X side, unscaled. */
glm::vec3 lattice_point(int a, int yi, int k) {
    static const std::array<float, 7> leg_in  = {0.050f, 0.050f, 0.050f, 0.045f, 0.045f, 0.035f, 0.035f};
    static const std::array<float, 6> leg_out = {0.150f, 0.145f, 0.160f, 0.155f, 0.160f, 0.175f};
    static const std::array<float, 6> leg_dep = {0.070f, 0.065f, 0.065f, 0.065f, 0.070f, 0.085f};
    // Indexed from k_crotch.
    static const std::array<float, 6> torso_in  = {0.035f, 0.070f, 0.075f, 0.075f, 0.080f, 0.055f};
    static const std::array<float, 6> torso_out = {0.175f, 0.170f, 0.150f, 0.155f, 0.185f, 0.160f};
    static const std::array<float, 6> torso_dep = {0.095f, 0.100f, 0.090f, 0.095f, 0.105f, 0.060f};
    // Indexed from k_hand.
    static const std::array<float, 7> arm_in  = {0.225f, 0.225f, 0.220f, 0.220f, 0.220f, 0.215f, 0.215f};
    static const std::array<float, 7> arm_out = {0.275f, 0.275f, 0.285f, 0.285f, 0.290f, 0.300f, 0.290f};
    static const std::array<float, 7> arm_dep = {0.030f, 0.040f, 0.045f, 0.045f, 0.050f, 0.055f, 0.050f};
    // Indexed from k_jaw: the neck's top ring, the widest ring of the head, the crown.
    static const std::array<float, 3> head_in  = {0.050f, 0.085f, 0.055f};
    static const std::array<float, 3> head_dep = {0.055f, 0.105f, 0.070f};

    const bool side_mid = (yi == 1);   // a vertex half way round a limb's side, pushed out to round it
    float x = 0.0f, d = 0.0f, z = k_z[static_cast<size_t>(k)];

    if (a >= 3) {
        const size_t i = static_cast<size_t>(std::clamp(k - k_hand, 0, 6));
        x = (a == 3) ? arm_in[i] : arm_out[i];
        d = arm_dep[i];
        if (side_mid && a == 4) x += 0.010f;
        if (side_mid && a == 3 && k < k_armpit) x -= 0.010f;
        if (a == 4 && k == k_shoulder) z -= 0.030f;   // the shoulder slopes down to the arm
    } else if (k < k_crotch) {
        const size_t i = static_cast<size_t>(k);
        x = (a == 0) ? 0.0f : (a == 1) ? leg_in[i] : leg_out[i];
        d = leg_dep[i];
        if (side_mid && a == 2) x += 0.012f;
        if (side_mid && a == 1) x -= 0.012f;
    } else if (k <= k_shoulder) {
        const size_t i = static_cast<size_t>(k - k_crotch);
        x = (a == 0) ? 0.0f : (a == 1) ? torso_in[i] : torso_out[i];
        d = torso_dep[i] * ((a == 2) ? 0.72f : (a == 1) ? 0.97f : 1.0f);
        if (side_mid && a == 2) x += 0.015f;
    } else {
        const size_t i = static_cast<size_t>(std::clamp(k - k_jaw, 0, 2));
        x = (a == 0) ? 0.0f : head_in[i];
        d = head_dep[i] * ((a == 0) ? 1.0f : 0.88f);
        if (side_mid && a == 1) x += 0.010f;
        if (a == 1 && k == k_nz - 1) z -= 0.015f;     // a slightly domed crown
    }

    float y = (yi == 0) ? -d : (yi == 1) ? 0.0f : d;
    if (yi == 3) {
        y = (k == 0) ? 0.200f : 0.170f;
        if (k == k_ankle) z = 0.060f;                 // the top of the foot slopes down to the toe
    }
    if (a >= 3) return swing_arm({x, y, z});
    return {x, y, z};
}

/** @brief One bone's share of a vertex. */
struct Share { std::string bone; float weight; };

/** @brief The bones holding the lattice vertex at (`a`, `yi`, `k`), with `side` "_l" / "_r" / "". */
std::vector<Share> lattice_weights(int a, int yi, int k, const std::string& side) {
    const std::string s = side.empty() ? std::string("_l") : side;   // only reached off-centre
    if (a >= 3) {
        if (k <= k_hand) return {{"hand" + s, 1.0f}};
        if (k == k_crotch) return {{"hand" + s, 0.5f}, {"lower_arm" + s, 0.5f}};
        if (k == k_hip) return {{"lower_arm" + s, 1.0f}};
        if (k == k_waist) return {{"lower_arm" + s, 0.75f}, {"upper_arm" + s, 0.25f}};
        if (k == k_ribs) return {{"upper_arm" + s, 0.75f}, {"lower_arm" + s, 0.25f}};
        if (a == 4) return {{"upper_arm" + s, 1.0f}};
        return (k == k_armpit) ? std::vector<Share>{{"upper_arm" + s, 0.7f}, {"chest", 0.3f}}
                               : std::vector<Share>{{"upper_arm" + s, 0.5f}, {"chest", 0.5f}};
    }
    if (k < k_crotch) {
        if (yi == 3 || k == 0) return {{"foot" + s, 1.0f}};
        if (k == k_ankle) return {{"foot" + s, 0.5f}, {"shin" + s, 0.5f}};
        if (k == k_knee_lo) return {{"shin" + s, 0.75f}, {"thigh" + s, 0.25f}};
        if (k == k_knee_hi) return {{"thigh" + s, 0.75f}, {"shin" + s, 0.25f}};
        return {{(k < k_knee_lo ? "shin" : "thigh") + s, 1.0f}};
    }
    if (k == k_crotch) {
        if (a == 0) return {{"pelvis", 1.0f}};
        return (a == 1) ? std::vector<Share>{{"pelvis", 0.6f}, {"thigh" + s, 0.4f}}
                        : std::vector<Share>{{"pelvis", 0.5f}, {"thigh" + s, 0.5f}};
    }
    if (k == k_hip) return (a == 2) ? std::vector<Share>{{"pelvis", 0.7f}, {"thigh" + s, 0.3f}} : std::vector<Share>{{"pelvis", 1.0f}};
    if (k == k_waist) return {{"spine", 0.7f}, {"pelvis", 0.3f}};
    if (k == k_ribs) return {{"spine", 0.5f}, {"chest", 0.5f}};
    if (k == k_armpit) return {{"chest", 1.0f}};
    if (k == k_shoulder) return (a == 2) ? std::vector<Share>{{"chest", 1.0f}} : std::vector<Share>{{"chest", 0.5f}, {"neck", 0.5f}};
    if (k == k_jaw) return {{"neck", 0.5f}, {"head", 0.5f}};
    return {{"head", 1.0f}};
}

/** @brief The mannequin's skeleton, fitted to the lattice. `sx` / `sy` / `sz` scale the axes. */
RigModel build_rig(float sx, float sy, float sz) {
    RigModel rig;
    rig.name = "character";
    auto p = [&](float x, float y, float z) { return glm::vec3(x * sx, y * sy, z * sz); };
    const int pelvis = rig.add_bone("pelvis", -1, p(0, 0, 0.95f), p(0, 0.10f, 0.95f));
    const int spine = rig.add_bone("spine", pelvis, p(0, 0, 1.05f), p(0, 0, 1.25f));
    const int chest = rig.add_bone("chest", spine, p(0, 0, 1.25f), p(0, 0, 1.49f));
    const int neck = rig.add_bone("neck", chest, p(0, 0, 1.49f), p(0, 0, 1.54f));
    rig.add_bone("head", neck, p(0, 0, 1.54f), p(0, 0, 1.66f));
    const std::array<std::pair<const char*, float>, 2> sides = {{{"_l", -1.0f}, {"_r", 1.0f}}};
    for (const auto& [suffix, sign] : sides) {
        // Down the middle of the arm, swung out with it.
        auto joint = [&](float z) {
            const glm::vec3 at = swing_arm({k_shoulder_x, 0.0f, z});
            return p(at.x * sign, 0.0f, at.z);
        };
        const int upper = rig.add_bone(std::string("upper_arm") + suffix, chest, joint(1.42f), joint(1.14f));
        const int lower = rig.add_bone(std::string("lower_arm") + suffix, upper, joint(1.14f), joint(0.86f));
        rig.add_bone(std::string("hand") + suffix, lower, joint(0.86f), joint(0.76f));
    }
    for (const auto& [suffix, sign] : sides) {
        const float x = 0.10f * sign;
        const int thigh = rig.add_bone(std::string("thigh") + suffix, pelvis, p(x, 0, 0.90f), p(x, 0, 0.47f));
        const int shin = rig.add_bone(std::string("shin") + suffix, thigh, p(x, 0, 0.47f), p(x, 0, 0.08f));
        rig.add_bone(std::string("foot") + suffix, shin, p(x, 0, 0.08f), p(x, 0.15f, 0.08f));
    }
    return rig;
}

} // namespace

CharacterBase build_character_base(const CharacterBaseParams& params) {
    const float sz = std::max(params.height, 0.05f) / k_design_height;
    const float sx = sz * std::max(params.width, 0.05f);
    const float sy = sz * std::max(params.depth, 0.05f);

    CharacterBase out;
    EditMesh& m = out.mesh;

    // Lattice vertices are made on first use, so only the body's surface ends up in the mesh.
    std::vector<int> index(static_cast<size_t>(k_nx * k_ny * k_nz), -1);
    struct Made { int xi, yi, k; };
    std::vector<Made> made;
    auto vertex = [&](int xi, int yi, int k) {
        int& slot = index[static_cast<size_t>((k * k_ny + yi) * k_nx + xi)];
        if (slot < 0) {
            glm::vec3 p = lattice_point(std::abs(xi - k_centre), yi, k);
            if (xi < k_centre) p.x = -p.x;
            slot = static_cast<int>(detail::add_vertex(m, {p.x * sx, p.y * sy, p.z * sz}));
            made.push_back({xi, yi, k});
        }
        return static_cast<uint32_t>(slot);
    };
    auto quad = [&](uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
        detail::add_face(m, {{a, {0.0f, 0.0f}}, {b, {1.0f, 0.0f}}, {c, {1.0f, 1.0f}}, {d, {0.0f, 1.0f}}});
    };

    for (int j = 0; j < k_nz - 1; ++j) {
        for (int l = 0; l < k_ny - 1; ++l) {
            for (int c = 0; c < k_nx - 1; ++c) {
                if (!occupied(c, l, j)) continue;
                const int x0 = c, x1 = c + 1, y0 = l, y1 = l + 1, z0 = j, z1 = j + 1;
                if (!occupied(c + 1, l, j)) quad(vertex(x1, y0, z0), vertex(x1, y1, z0), vertex(x1, y1, z1), vertex(x1, y0, z1));
                if (!occupied(c - 1, l, j)) quad(vertex(x0, y0, z0), vertex(x0, y0, z1), vertex(x0, y1, z1), vertex(x0, y1, z0));
                if (!occupied(c, l + 1, j)) quad(vertex(x1, y1, z0), vertex(x0, y1, z0), vertex(x0, y1, z1), vertex(x1, y1, z1));
                if (!occupied(c, l - 1, j)) quad(vertex(x0, y0, z0), vertex(x1, y0, z0), vertex(x1, y0, z1), vertex(x0, y0, z1));
                if (!occupied(c, l, j + 1)) quad(vertex(x0, y0, z1), vertex(x1, y0, z1), vertex(x1, y1, z1), vertex(x0, y1, z1));
                if (!occupied(c, l, j - 1)) quad(vertex(x0, y0, z0), vertex(x0, y1, z0), vertex(x1, y1, z0), vertex(x1, y0, z0));
            }
        }
    }
    m.sync_vertex_data();

    out.rig = build_rig(sx, sy, sz);
    // Every bone gets its group, in rig order, so the group list reads like the skeleton.
    for (const RigModelBone& b : out.rig.bones) m.group_index(b.name);
    for (size_t v = 0; v < made.size(); ++v) {
        const Made& at = made[v];
        const std::string side = (at.xi < k_centre) ? "_l" : (at.xi > k_centre) ? "_r" : "";
        for (const Share& share : lattice_weights(std::abs(at.xi - k_centre), at.yi, at.k, side)) {
            m.set_weight(static_cast<uint32_t>(v), m.group_index(share.bone), share.weight);
        }
    }
    return out;
}

} // namespace editor
} // namespace toy
