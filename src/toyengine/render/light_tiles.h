/**
 * @file light_tiles.h
 * @brief Point- and spot-light importance and the coarse screen tiles a point light reaches.
 *
 * Pure: no device, no scene. ToyRenderPipeline::rank_lights_() orders a frame's lights by
 * light_importance() before the LightUBO's fixed arrays truncate them, and
 * bin_point_light_tiles() writes the tile masks (LightUBO::point_tile_masks) that let the
 * deferred and particle passes loop only over the lights that can reach a pixel.
 */

#ifndef TOYENGINE_RENDER_LIGHT_TILES_H
#define TOYENGINE_RENDER_LIGHT_TILES_H

#include <algorithm>
#include <cmath>
#include <cstdint>

#include <glm/glm.hpp>

namespace toy::render {

/**
 * @brief How much a light matters to this frame, 0 for one that adds nothing.
 *
 * The local-shadow score: the light's range over its distance past that range (a light the
 * camera stands inside scores 4), times the square root of its luminous strength. A light
 * whose sphere lies outside the view is kept at a fiftieth of its score, so it still wins a
 * slot when the budget is not full -- a light off screen can still light a transparent or a
 * probe -- and loses it to anything in view.
 *
 * @param pos The light's world position.
 * @param range Its range (world units).
 * @param color Its linear colour.
 * @param intensity Its intensity.
 * @param cam_pos The camera's world position.
 * @param in_view Whether its range sphere touches the view frustum.
 * @return float The score, larger is more important; 0 for a dark or rangeless light.
 */
inline float light_importance(const glm::vec3& pos, float range, const glm::vec3& color,
                              float intensity, const glm::vec3& cam_pos, bool in_view) {
    if (!(range > 0.0f) || !(intensity > 0.0f)) return 0.0f;
    const float lum = glm::dot(color, glm::vec3(0.2126f, 0.7152f, 0.0722f)) * intensity;
    if (!(lum > 0.0f)) return 0.0f;
    const float d = glm::length(pos - cam_pos);
    float score = range / std::max(d - range, 0.25f * range) * std::sqrt(lum);
    if (!in_view) score *= 0.02f;
    return score;
}

/**
 * @brief The screen tiles a point light's range sphere can reach, as an inclusive rectangle.
 *
 * Conservative: the eight corners of the sphere's bounding box are projected and the
 * rectangle round them is widened by one tile, so the jittered and unjittered projections
 * agree. A box wholly behind the camera covers no tile, and one reaching from in front of it to
 * behind it the whole screen. Screen uv runs 0..1 with
 * y DOWN (ssr_ndc_to_uv()'s convention), so row 0 is the top of the screen.
 *
 * @param view_proj The main camera's projection * view.
 * @param pos The light's world position.
 * @param range Its range.
 * @param cols Tile columns.
 * @param rows Tile rows.
 * @param[out] c0 First column. @param[out] r0 First row.
 * @param[out] c1 Last column. @param[out] r1 Last row.
 * @return bool False when the sphere is wholly off screen (no tile).
 */
inline bool point_light_tile_rect(const glm::mat4& view_proj, const glm::vec3& pos, float range,
                                  uint32_t cols, uint32_t rows,
                                  uint32_t& c0, uint32_t& r0, uint32_t& c1, uint32_t& r1) {
    glm::vec2 lo(1e30f), hi(-1e30f);
    int behind = 0;
    for (int k = 0; k < 8; ++k) {
        const glm::vec3 corner = pos + range * glm::vec3((k & 1) ? 1.0f : -1.0f,
                                                         (k & 2) ? 1.0f : -1.0f,
                                                         (k & 4) ? 1.0f : -1.0f);
        const glm::vec4 clip = view_proj * glm::vec4(corner, 1.0f);
        if (clip.w <= 1e-4f) { ++behind; continue; }
        const glm::vec2 ndc = glm::vec2(clip) / clip.w;
        const glm::vec2 uv(ndc.x * 0.5f + 0.5f, -ndc.y * 0.5f + 0.5f);
        lo = glm::min(lo, uv);
        hi = glm::max(hi, uv);
    }
    // Wholly behind the camera: nothing on screen. Partly: its projection is unbounded.
    if (behind == 8) return false;
    if (behind > 0) {
        c0 = 0; r0 = 0; c1 = cols - 1; r1 = rows - 1;
        return true;
    }
    if (hi.x < 0.0f || hi.y < 0.0f || lo.x > 1.0f || lo.y > 1.0f) return false;
    auto tile = [](float uv, uint32_t n) {
        return static_cast<int>(std::floor(uv * static_cast<float>(n)));
    };
    const int n_c = static_cast<int>(cols), n_r = static_cast<int>(rows);
    c0 = static_cast<uint32_t>(std::clamp(tile(lo.x, cols) - 1, 0, n_c - 1));
    c1 = static_cast<uint32_t>(std::clamp(tile(hi.x, cols) + 1, 0, n_c - 1));
    r0 = static_cast<uint32_t>(std::clamp(tile(lo.y, rows) - 1, 0, n_r - 1));
    r1 = static_cast<uint32_t>(std::clamp(tile(hi.y, rows) + 1, 0, n_r - 1));
    return true;
}

/**
 * @brief Sets light `index`'s bit in every tile its range sphere can reach.
 *
 * @param masks Two uint32 a tile (lights 0..31, then 32..63), `cols * rows` tiles, row-major
 *        from the top of the screen.
 * @param index The light's global index, 0..63.
 * @param view_proj, pos, range, cols, rows As point_light_tile_rect().
 */
inline void bin_point_light_tiles(uint32_t* masks, uint32_t index, const glm::mat4& view_proj,
                                  const glm::vec3& pos, float range, uint32_t cols, uint32_t rows) {
    if (index >= 64u) return;
    uint32_t c0, r0, c1, r1;
    if (!point_light_tile_rect(view_proj, pos, range, cols, rows, c0, r0, c1, r1)) return;
    const uint32_t word = index >> 5u, bit = 1u << (index & 31u);
    for (uint32_t r = r0; r <= r1; ++r) {
        for (uint32_t c = c0; c <= c1; ++c) masks[(r * cols + c) * 2u + word] |= bit;
    }
}

}  // namespace toy::render

#endif  // TOYENGINE_RENDER_LIGHT_TILES_H
