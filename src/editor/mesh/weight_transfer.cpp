#include "editor/mesh/weight_transfer.h"

#include "editor/mesh/auto_weights.h"

#include <algorithm>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace toy {
namespace editor {

glm::vec3 closest_point_barycentric(const glm::vec3& p, const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) {
    // Ericson, Real-Time Collision Detection 5.1.5: classify p against the triangle's Voronoi
    // regions (three vertices, three edges, the face).
    const glm::vec3 ab = b - a, ac = c - a, ap = p - a;
    const float d1 = glm::dot(ab, ap), d2 = glm::dot(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) return {1.0f, 0.0f, 0.0f};
    const glm::vec3 bp = p - b;
    const float d3 = glm::dot(ab, bp), d4 = glm::dot(ac, bp);
    if (d3 >= 0.0f && d4 <= d3) return {0.0f, 1.0f, 0.0f};
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
        const float v = (d1 - d3) != 0.0f ? d1 / (d1 - d3) : 0.0f;
        return {1.0f - v, v, 0.0f};
    }
    const glm::vec3 cp = p - c;
    const float d5 = glm::dot(ab, cp), d6 = glm::dot(ac, cp);
    if (d6 >= 0.0f && d5 <= d6) return {0.0f, 0.0f, 1.0f};
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
        const float w = (d2 - d6) != 0.0f ? d2 / (d2 - d6) : 0.0f;
        return {1.0f - w, 0.0f, w};
    }
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
        const float denom = (d4 - d3) + (d5 - d6);
        const float w = denom != 0.0f ? (d4 - d3) / denom : 0.0f;
        return {0.0f, 1.0f - w, w};
    }
    const float sum = va + vb + vc;
    if (sum == 0.0f) return {1.0f, 0.0f, 0.0f};   // a degenerate triangle
    const float v = vb / sum, w = vc / sum;
    return {1.0f - v - w, v, w};
}

WeightTransferReport transfer_weights(EditMesh& dst, const EditMesh& src, const glm::mat4& src_to_dst, int max_influences) {
    WeightTransferReport report;
    const std::vector<uint32_t> tris = mesh_triangles(src);
    if (tris.size() < 3 || src.groups.empty() || src.weights.size() < src.positions.size()) return report;

    std::vector<glm::vec3> points(src.positions.size());
    for (size_t i = 0; i < points.size(); ++i) points[i] = glm::vec3(src_to_dst * glm::vec4(src.positions[i], 1.0f));

    // Source group -> target group, by name, made on first use so unused groups are not added.
    std::vector<int> group_map(src.groups.size(), -1);
    auto target_group = [&](uint32_t g) {
        if (group_map[g] < 0) group_map[g] = static_cast<int>(dst.group_index(src.groups[g]));
        return static_cast<uint32_t>(group_map[g]);
    };

    dst.sync_vertex_data();
    dst.weights.assign(dst.positions.size(), {});
    dst.joints.clear();
    dst.joint_weights.clear();
    erase_key(dst.passthrough, "inverse_bind_matrices");

    const size_t keep = static_cast<size_t>(std::clamp(max_influences, 1, 4));
    std::vector<std::pair<uint32_t, float>> blend;   // source group, weight
    for (size_t v = 0; v < dst.positions.size(); ++v) {
        const glm::vec3& p = dst.positions[v];
        float best = std::numeric_limits<float>::max();
        size_t best_tri = 0;
        glm::vec3 best_bary(1.0f, 0.0f, 0.0f);
        for (size_t t = 0; t + 2 < tris.size(); t += 3) {
            const glm::vec3& a = points[tris[t]];
            const glm::vec3& b = points[tris[t + 1]];
            const glm::vec3& c = points[tris[t + 2]];
            const glm::vec3 bary = closest_point_barycentric(p, a, b, c);
            const glm::vec3 q = a * bary.x + b * bary.y + c * bary.z;
            const float d2 = glm::dot(q - p, q - p);
            if (d2 < best) { best = d2; best_tri = t; best_bary = bary; }
        }
        report.max_distance = std::max(report.max_distance, std::sqrt(best));

        blend.clear();
        for (int corner = 0; corner < 3; ++corner) {
            const float share = best_bary[corner];
            if (share <= 0.0f) continue;
            for (const VertexWeight& w : src.weights[tris[best_tri + static_cast<size_t>(corner)]]) {
                auto it = std::find_if(blend.begin(), blend.end(), [&](const auto& e) { return e.first == w.group; });
                if (it == blend.end()) blend.push_back({w.group, w.weight * share});
                else it->second += w.weight * share;
            }
        }
        std::sort(blend.begin(), blend.end(), [](const auto& x, const auto& y) { return x.second > y.second; });
        if (blend.size() > keep) blend.resize(keep);
        float sum = 0.0f;
        for (const auto& e : blend) sum += e.second;
        if (sum <= 1e-8f) continue;
        for (const auto& e : blend) {
            if (e.second / sum > 1e-5f) dst.set_weight(static_cast<uint32_t>(v), target_group(e.first), e.second / sum);
        }
        ++report.weighted_vertices;
    }
    for (int g : group_map) report.groups += g >= 0 ? 1 : 0;
    return report;
}

} // namespace editor
} // namespace toy
