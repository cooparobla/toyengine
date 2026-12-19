/**
 * @file weight_transfer_test.cpp
 * @brief Weights carried from a body onto a garment by the nearest point on the body's
 *        surface: the closest-point math, the interpolation across a triangle, and the result
 *        staying normalised within the engine's four influences.
 */

#include <coopa/testing/test.h>

#include "editor/mesh/weight_transfer.h"

#include <cmath>

COOPA_TEST_SUITE("weight_transfer");

namespace toy::editor::testing {

using namespace coopa::test;

namespace {

/** @brief An open tube along +Z from 0 to `length`, `rings` rings of `sides` vertices. */
EditMesh tube(float radius, float length, int sides, int rings) {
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

} // namespace

/** @brief The closest point is a vertex, a point on an edge, or a point inside the face. */
COOPA_TEST(closest_point_lands_on_a_vertex_an_edge_or_the_face) {
    const glm::vec3 a(0, 0, 0), b(1, 0, 0), c(0, 1, 0);
    glm::vec3 w = closest_point_barycentric({-1, -1, 0}, a, b, c);
    expect_near(w.x, 1.0f, 1e-6f, "beyond corner a: the corner itself");
    w = closest_point_barycentric({0.5f, -2, 0}, a, b, c);
    expect_near(w.x, 0.5f, 1e-6f, "below edge ab: half way along it");
    expect_near(w.y, 0.5f, 1e-6f, "...shared between a and b");
    w = closest_point_barycentric({0.25f, 0.25f, 3}, a, b, c);
    expect_near(w.y, 0.25f, 1e-6f, "above the face: straight down onto it");
    expect_near(w.z, 0.25f, 1e-6f, "...at the same place in the triangle");
    expect_near(w.x + w.y + w.z, 1.0f, 1e-6f, "the weights always sum to 1");
}

/** @brief A sleeve round a limb takes the limb's weights at each height, blended between rings. */
COOPA_TEST(a_garment_takes_the_weights_of_the_body_beside_it) {
    EditMesh body = tube(0.1f, 2.0f, 12, 3);   // rings at z = 0, 1, 2
    const uint32_t lower = body.group_index("lower"), upper = body.group_index("upper");
    body.weights.assign(body.positions.size(), {});
    for (uint32_t v = 0; v < body.positions.size(); ++v) {
        const float z = body.positions[v].z;
        if (z < 0.5f) body.set_weight(v, lower, 1.0f);
        else if (z > 1.5f) body.set_weight(v, upper, 1.0f);
        else { body.set_weight(v, lower, 0.5f); body.set_weight(v, upper, 0.5f); }
    }

    EditMesh sleeve = tube(0.15f, 2.0f, 12, 5);   // rings at z = 0, 0.5, 1, 1.5, 2
    sleeve.group_index("stale");
    const WeightTransferReport report = transfer_weights(sleeve, body, glm::mat4(1.0f));
    expect(report.weighted_vertices == sleeve.positions.size(), "every sleeve vertex is weighted");
    expect_near(report.max_distance, 0.05f, 0.01f, "the sleeve stands 5 cm off the limb");

    const uint32_t s_lower = sleeve.group_index("lower"), s_upper = sleeve.group_index("upper");
    bool sums = true;
    for (uint32_t v = 0; v < sleeve.positions.size(); ++v) {
        float sum = 0.0f;
        for (const VertexWeight& w : sleeve.weights[v]) sum += w.weight;
        sums &= std::abs(sum - 1.0f) < 1e-5f && sleeve.weights[v].size() <= 4;
        const float z = sleeve.positions[v].z;
        // Linear between the body's rings: all lower at 0, half and half at 1, all upper at 2.
        const float want_upper = z <= 1.0f ? 0.5f * z : 0.5f + 0.5f * (z - 1.0f);
        expect_near(sleeve.weight(v, s_upper), want_upper, 0.02f, "the upper weight follows the body at height " + std::to_string(z));
        expect_near(sleeve.weight(v, s_lower), 1.0f - want_upper, 0.02f, "...and the lower weight is the rest");
    }
    expect(sums, "every vertex sums to 1 within four influences");
}

/** @brief The source is read through the given transform, and an unweighted source writes nothing. */
COOPA_TEST(the_source_transform_is_applied_and_an_unweighted_source_does_nothing) {
    EditMesh body = tube(0.1f, 1.0f, 8, 2);
    const uint32_t g = body.group_index("bone");
    body.weights.assign(body.positions.size(), {});
    for (uint32_t v = 0; v < body.positions.size(); ++v) body.set_weight(v, g, 1.0f);
    EditMesh far_sleeve = tube(0.15f, 1.0f, 8, 2);
    for (glm::vec3& p : far_sleeve.positions) p.x += 10.0f;
    glm::mat4 shift(1.0f);
    shift[3] = glm::vec4(10.0f, 0.0f, 0.0f, 1.0f);
    const WeightTransferReport report = transfer_weights(far_sleeve, body, shift);
    expect_near(report.max_distance, 0.05f, 0.02f, "with the body carried 10 m over, the sleeve is beside it again");

    EditMesh bare = tube(0.1f, 1.0f, 8, 2);
    EditMesh target = tube(0.15f, 1.0f, 8, 2);
    expect(transfer_weights(target, bare, glm::mat4(1.0f)).weighted_vertices == 0, "a body with no weights transfers none");
}

} // namespace toy::editor::testing
