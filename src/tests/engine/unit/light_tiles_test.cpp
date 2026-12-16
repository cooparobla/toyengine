/**
 * @file light_tiles_test.cpp
 * @brief Point- and spot-light importance and the screen tiles a point light is binned into
 *        (render/light_tiles.h). The tiles are what the deferred and particle passes loop over,
 *        so a light binned short of where it shines is a light cut off along a tile edge: every
 *        check here is that the bin covers every pixel the light can reach.
 */

#include <coopa/testing/test.h>

#include <cmath>
#include <cstdint>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>
#include <toyengine/render/light_tiles.h>

#include "engine/support/checks.h"

COOPA_TEST_SUITE("light_tiles");

namespace {

constexpr uint32_t k_cols = 16, k_rows = 9;

glm::mat4 view_proj_looking_at(const glm::vec3& eye, const glm::vec3& at) {
    const glm::mat4 view = glm::lookAt(eye, at, glm::vec3(0.0f, 0.0f, 1.0f));
    const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 500.0f);
    return proj * view;
}

/// Screen uv (y down) of a world point, and whether it is in front of the camera.
bool to_uv(const glm::mat4& vp, const glm::vec3& p, glm::vec2& uv) {
    const glm::vec4 c = vp * glm::vec4(p, 1.0f);
    if (c.w <= 1e-4f) return false;
    const glm::vec2 ndc = glm::vec2(c) / c.w;
    uv = glm::vec2(ndc.x * 0.5f + 0.5f, -ndc.y * 0.5f + 0.5f);
    return true;
}

bool tile_has(const std::vector<uint32_t>& masks, uint32_t col, uint32_t row, uint32_t light) {
    return (masks[(row * k_cols + col) * 2u + (light >> 5u)] >> (light & 31u)) & 1u;
}

}  // namespace

COOPA_TEST(every_point_inside_a_light_lands_in_a_tile_it_was_binned_into) {
    const glm::mat4 vp = view_proj_looking_at(glm::vec3(0.0f, -30.0f, 12.0f), glm::vec3(0.0f));
    const glm::vec3 lights[] = {{0.0f, 0.0f, 0.0f}, {9.0f, 4.0f, 1.0f}, {-14.0f, 10.0f, 0.0f},
                                {3.0f, -20.0f, 2.0f}};
    const float range = 6.0f;
    std::vector<uint32_t> masks(k_cols * k_rows * 2u, 0u);
    for (uint32_t i = 0; i < 4; ++i) {
        toy::render::bin_point_light_tiles(masks.data(), 40u + i, vp, lights[i], range, k_cols, k_rows);
    }
    bool all = true;
    for (uint32_t i = 0; i < 4; ++i) {
        for (int k = 0; k < 400; ++k) {
            // A spread of points on and inside the sphere.
            const float a = 0.61803f * k * 6.2831853f, b = (k % 20) / 19.0f * 3.14159f;
            const float r = range * ((k % 7) / 6.0f);
            const glm::vec3 p = lights[i] + r * glm::vec3(std::sin(b) * std::cos(a),
                                                          std::sin(b) * std::sin(a), std::cos(b));
            glm::vec2 uv;
            if (!to_uv(vp, p, uv) || uv.x < 0.0f || uv.y < 0.0f || uv.x >= 1.0f || uv.y >= 1.0f) continue;
            const uint32_t col = static_cast<uint32_t>(uv.x * k_cols);
            const uint32_t row = static_cast<uint32_t>(uv.y * k_rows);
            if (!tile_has(masks, col, row, 40u + i)) all = false;
        }
    }
    expect(all, "light_tiles: every on-screen point a light reaches lies in one of its tiles");
}

COOPA_TEST(a_small_far_light_is_binned_into_few_tiles) {
    const glm::mat4 vp = view_proj_looking_at(glm::vec3(0.0f, -60.0f, 20.0f), glm::vec3(0.0f));
    std::vector<uint32_t> masks(k_cols * k_rows * 2u, 0u);
    toy::render::bin_point_light_tiles(masks.data(), 3u, vp, glm::vec3(0.0f), 2.0f, k_cols, k_rows);
    int tiles = 0;
    for (uint32_t r = 0; r < k_rows; ++r) {
        for (uint32_t c = 0; c < k_cols; ++c) tiles += tile_has(masks, c, r, 3u) ? 1 : 0;
    }
    expect(tiles > 0 && tiles <= 16, "light_tiles: a small light far off touches a handful of tiles");
}

COOPA_TEST(a_light_off_screen_or_around_the_camera_is_binned_as_it_should_be) {
    const glm::vec3 eye(0.0f, -30.0f, 12.0f);
    const glm::mat4 vp = view_proj_looking_at(eye, glm::vec3(0.0f));
    std::vector<uint32_t> masks(k_cols * k_rows * 2u, 0u);
    // Well behind the camera: no tile.
    toy::render::bin_point_light_tiles(masks.data(), 0u, vp, glm::vec3(0.0f, -80.0f, 30.0f), 4.0f, k_cols, k_rows);
    // Round the camera: every tile.
    toy::render::bin_point_light_tiles(masks.data(), 33u, vp, eye, 5.0f, k_cols, k_rows);
    bool none = true, every = true;
    for (uint32_t r = 0; r < k_rows; ++r) {
        for (uint32_t c = 0; c < k_cols; ++c) {
            none = none && !tile_has(masks, c, r, 0u);
            every = every && tile_has(masks, c, r, 33u);
        }
    }
    expect(none, "light_tiles: a light wholly behind the camera touches no tile");
    expect(every, "light_tiles: a light the camera stands in touches every tile");
}

COOPA_TEST(importance_prefers_near_bright_lights_in_view) {
    using toy::render::light_importance;
    const glm::vec3 cam(0.0f), white(1.0f);
    const float near_in  = light_importance({5, 0, 0}, 8.0f, white, 10.0f, cam, true);
    const float far_in   = light_importance({80, 0, 0}, 8.0f, white, 10.0f, cam, true);
    const float near_out = light_importance({5, 0, 0}, 8.0f, white, 10.0f, cam, false);
    const float dim_in   = light_importance({5, 0, 0}, 8.0f, white, 0.5f, cam, true);
    expect(near_in > far_in, "light_importance: a near light outranks a far one");
    expect(near_in > near_out, "light_importance: a light in view outranks the same light out of it");
    expect(near_in > dim_in, "light_importance: a bright light outranks a dim one");
    expect(light_importance({5, 0, 0}, 8.0f, white, 0.0f, cam, true) == 0.0f,
           "light_importance: a dark light scores nothing");
    expect(light_importance({5, 0, 0}, 0.0f, white, 10.0f, cam, true) == 0.0f,
           "light_importance: a rangeless light scores nothing");
}
