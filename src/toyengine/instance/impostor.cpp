/**
 * @file impostor.cpp
 * @brief The impostor baker; see impostor.h.
 */

#include <toyengine/instance/impostor.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace toy {
namespace instance {

namespace {

constexpr float k_two_pi = 6.28318530717958647692f;
/// Dilation passes: how many texels of the silhouette's edge colour are grown outward before
/// what is left of a picture takes the picture's mean colour.
constexpr int k_dilate_passes = 4;

/** @brief A part's triangles in the object's space, ready to draw. */
struct Soup {
    std::vector<glm::vec3> positions;
    std::vector<glm::vec3> normals;   ///< Per position, or empty for face normals.
    std::vector<std::uint32_t> indices;
    glm::vec3 albedo{0.8f};
    glm::vec3 emissive{0.0f};
};

/** @brief One sample of a view: what is nearest the viewer there. */
struct Sample {
    float depth = -std::numeric_limits<float>::max();
    glm::vec3 colour{0.0f};
    glm::vec3 normal{0.0f};
    glm::vec3 emissive{0.0f};
    bool covered = false;
};

std::uint8_t to_byte(float v) {
    return static_cast<std::uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
}

std::uint8_t srgb_byte(float linear) {
    const float c = std::clamp(linear, 0.0f, 1.0f);
    return to_byte(c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
}

/**
 * @brief Grows colour outward from covered texels into uncovered ones, inside one picture.
 *
 * @param image  The RGBA8 atlas.
 * @param width  The atlas width, pixels.
 * @param x0     The picture's left column.
 * @param tile   The picture's edge, pixels.
 * @param filled Per texel of the picture, whether it carries a colour; updated.
 * @return True when a texel was filled.
 */
bool dilate_once(std::vector<std::uint8_t>& image, int width, int x0, int tile, std::vector<std::uint8_t>& filled) {
    std::vector<std::uint8_t> next = filled;
    bool any = false;
    for (int y = 0; y < tile; ++y) {
        for (int x = 0; x < tile; ++x) {
            if (filled[static_cast<std::size_t>(y * tile + x)]) continue;
            int sum[3] = {0, 0, 0};
            int count = 0;
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const int nx = x + dx, ny = y + dy;
                    if (nx < 0 || ny < 0 || nx >= tile || ny >= tile) continue;
                    if (!filled[static_cast<std::size_t>(ny * tile + nx)]) continue;
                    const std::size_t at = (static_cast<std::size_t>(ny) * width + x0 + nx) * 4;
                    sum[0] += image[at];
                    sum[1] += image[at + 1];
                    sum[2] += image[at + 2];
                    ++count;
                }
            }
            if (count == 0) continue;
            const std::size_t at = (static_cast<std::size_t>(y) * width + x0 + x) * 4;
            for (int c = 0; c < 3; ++c) image[at + c] = static_cast<std::uint8_t>((sum[c] + count / 2) / count);
            next[static_cast<std::size_t>(y * tile + x)] = 1;
            any = true;
        }
    }
    filled.swap(next);
    return any;
}

/**
 * @brief Gives every uncovered texel of one picture a colour: the silhouette's edge grown
 *        outward a few texels, then the picture's mean for whatever is left.
 */
void bleed(std::vector<std::uint8_t>& image, int width, int x0, int tile) {
    std::vector<std::uint8_t> filled(static_cast<std::size_t>(tile) * tile, 0);
    long sum[3] = {0, 0, 0};
    long count = 0;
    for (int y = 0; y < tile; ++y) {
        for (int x = 0; x < tile; ++x) {
            const std::size_t at = (static_cast<std::size_t>(y) * width + x0 + x) * 4;
            if (image[at + 3] == 0) continue;
            filled[static_cast<std::size_t>(y * tile + x)] = 1;
            for (int c = 0; c < 3; ++c) sum[c] += image[at + c];
            ++count;
        }
    }
    if (count == 0) return;
    for (int pass = 0; pass < k_dilate_passes; ++pass) {
        if (!dilate_once(image, width, x0, tile, filled)) break;
    }
    for (int y = 0; y < tile; ++y) {
        for (int x = 0; x < tile; ++x) {
            if (filled[static_cast<std::size_t>(y * tile + x)]) continue;
            const std::size_t at = (static_cast<std::size_t>(y) * width + x0 + x) * 4;
            for (int c = 0; c < 3; ++c) image[at + c] = static_cast<std::uint8_t>((sum[c] + count / 2) / count);
        }
    }
}

} // namespace

int impostor_view_for(float angle, int views) {
    if (views <= 0) return 0;
    const float turn = angle / k_two_pi * static_cast<float>(views);
    int index = static_cast<int>(std::floor(turn + 0.5f)) % views;
    if (index < 0) index += views;
    return index;
}

bool impostor_wanted(float distance, float impostor_start, bool shown) {
    if (!(impostor_start > 0.0f)) return false;
    return distance > (shown ? impostor_start * k_impostor_hysteresis : impostor_start);
}

ImpostorAtlas bake_impostor(const std::vector<ImpostorPart>& parts, const ImpostorParams& params) {
    ImpostorAtlas atlas;
    const int views = params.views;
    const int tile = params.tile;
    const int ss = std::max(1, params.supersample);
    const int margin = std::clamp(params.margin, 0, std::max(0, tile / 2 - 1));
    if (views <= 0 || tile <= 0) return atlas;

    // Every part into the object's space, and the object's extent about its up axis.
    std::vector<Soup> soups;
    float radius = 0.0f;
    float z_min = std::numeric_limits<float>::max(), z_max = std::numeric_limits<float>::lowest();
    for (const ImpostorPart& part : parts) {
        if (part.positions.empty() || part.indices.size() < 3) continue;
        Soup soup;
        soup.albedo = part.albedo;
        soup.emissive = part.emissive;
        const glm::mat3 normal_matrix = glm::transpose(glm::inverse(glm::mat3(part.local)));
        const bool has_normals = part.normals.size() == part.positions.size();
        soup.positions.reserve(part.positions.size());
        for (const glm::vec3& p : part.positions) soup.positions.push_back(glm::vec3(part.local * glm::vec4(p, 1.0f)));
        if (has_normals) {
            soup.normals.reserve(part.normals.size());
            for (const glm::vec3& n : part.normals) {
                const glm::vec3 w = normal_matrix * n;
                const float len = glm::length(w);
                soup.normals.push_back(len > 1e-12f ? w / len : glm::vec3(0.0f, 0.0f, 1.0f));
            }
        }
        // Only triangles whose indices are all in range are drawn, and only what is drawn sizes
        // the quad.
        for (std::size_t i = 0; i + 2 < part.indices.size(); i += 3) {
            const std::uint32_t a = part.indices[i], b = part.indices[i + 1], c = part.indices[i + 2];
            if (a >= soup.positions.size() || b >= soup.positions.size() || c >= soup.positions.size()) continue;
            for (const std::uint32_t v : {a, b, c}) {
                const glm::vec3& p = soup.positions[v];
                radius = std::max(radius, std::sqrt(p.x * p.x + p.y * p.y));
                z_min = std::min(z_min, p.z);
                z_max = std::max(z_max, p.z);
                soup.indices.push_back(v);
            }
        }
        if (!soup.indices.empty()) soups.push_back(std::move(soup));
    }
    if (soups.empty()) return atlas;

    // The quad: the silhouette's box grown by the margin, so the margin's texels are clear.
    const float grow = static_cast<float>(tile) / static_cast<float>(std::max(1, tile - 2 * margin));
    const float shape_height = std::max(z_max - z_min, 1e-5f);
    atlas.half_width = std::max(radius, 1e-5f) * grow;
    atlas.quad_height = shape_height * grow;
    atlas.pivot = z_min - 0.5f * (atlas.quad_height - shape_height);
    atlas.views = views;
    atlas.tile = tile;
    atlas.width = views * tile;
    atlas.height = tile;
    atlas.albedo.assign(static_cast<std::size_t>(atlas.width) * atlas.height * 4, 0);
    atlas.normals.assign(static_cast<std::size_t>(atlas.width) * atlas.height * 4, 0);
    for (std::size_t i = 0; i < atlas.normals.size(); i += 4) {
        atlas.normals[i] = 128;
        atlas.normals[i + 1] = 128;
        atlas.normals[i + 2] = 255;
    }

    const int grid = tile * ss;
    const float top = atlas.pivot + atlas.quad_height;
    const float to_x = static_cast<float>(grid) / (2.0f * atlas.half_width);
    const float to_y = static_cast<float>(grid) / atlas.quad_height;
    const float shade = std::clamp(params.shade, 0.0f, 1.0f);
    std::vector<Sample> samples(static_cast<std::size_t>(grid) * grid);
    glm::dvec3 emissive_sum(0.0);
    double emissive_count = 0.0;

    for (int view = 0; view < views; ++view) {
        const float angle = k_two_pi * static_cast<float>(view) / static_cast<float>(views);
        // The viewer stands along `toward` and looks back at the up axis; `right` is its right.
        const glm::vec3 toward(std::cos(angle), std::sin(angle), 0.0f);
        const glm::vec3 right(-std::sin(angle), std::cos(angle), 0.0f);
        std::fill(samples.begin(), samples.end(), Sample{});

        for (const Soup& soup : soups) {
            for (std::size_t i = 0; i + 2 < soup.indices.size(); i += 3) {
                const std::uint32_t ia = soup.indices[i], ib = soup.indices[i + 1], ic = soup.indices[i + 2];
                const glm::vec3 pa = soup.positions[ia], pb = soup.positions[ib], pc = soup.positions[ic];
                glm::vec3 face = glm::cross(pb - pa, pc - pa);
                const float face_len = glm::length(face);
                if (face_len < 1e-20f) continue;
                face /= face_len;
                // Screen space: x across, y down from the top, depth toward the viewer.
                const glm::vec3 sa((glm::dot(pa, right) + atlas.half_width) * to_x, (top - pa.z) * to_y, glm::dot(pa, toward));
                const glm::vec3 sb((glm::dot(pb, right) + atlas.half_width) * to_x, (top - pb.z) * to_y, glm::dot(pb, toward));
                const glm::vec3 sc((glm::dot(pc, right) + atlas.half_width) * to_x, (top - pc.z) * to_y, glm::dot(pc, toward));
                const float area = (sb.x - sa.x) * (sc.y - sa.y) - (sb.y - sa.y) * (sc.x - sa.x);
                if (std::abs(area) < 1e-12f) continue;
                const int x_lo = std::max(0, static_cast<int>(std::floor(std::min({sa.x, sb.x, sc.x}) - 0.5f)));
                const int x_hi = std::min(grid - 1, static_cast<int>(std::ceil(std::max({sa.x, sb.x, sc.x}) - 0.5f)));
                const int y_lo = std::max(0, static_cast<int>(std::floor(std::min({sa.y, sb.y, sc.y}) - 0.5f)));
                const int y_hi = std::min(grid - 1, static_cast<int>(std::ceil(std::max({sa.y, sb.y, sc.y}) - 0.5f)));
                const bool smooth = !soup.normals.empty();
                for (int y = y_lo; y <= y_hi; ++y) {
                    for (int x = x_lo; x <= x_hi; ++x) {
                        const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
                        const float wa = ((sb.x - px) * (sc.y - py) - (sb.y - py) * (sc.x - px)) / area;
                        const float wb = ((sc.x - px) * (sa.y - py) - (sc.y - py) * (sa.x - px)) / area;
                        const float wc = 1.0f - wa - wb;
                        if (wa < 0.0f || wb < 0.0f || wc < 0.0f) continue;
                        const float depth = wa * sa.z + wb * sb.z + wc * sc.z;
                        Sample& s = samples[static_cast<std::size_t>(y) * grid + x];
                        if (s.covered && depth <= s.depth) continue;
                        glm::vec3 n = face;
                        if (smooth) {
                            n = wa * soup.normals[ia] + wb * soup.normals[ib] + wc * soup.normals[ic];
                            const float len = glm::length(n);
                            n = len > 1e-12f ? n / len : face;
                        }
                        // What is seen faces the viewer: the far side of a two-sided sheet is lit
                        // as its near side.
                        if (glm::dot(n, toward) < 0.0f) n = -n;
                        s.depth = depth;
                        s.covered = true;
                        s.normal = n;
                        s.colour = soup.albedo * (1.0f - shade + shade * (0.5f + 0.5f * n.z));
                        s.emissive = soup.emissive;
                    }
                }
            }
        }

        // Each pixel is the mean of its samples: coverage in alpha, colour and normal over the
        // covered ones only.
        const int x0 = view * tile;
        for (int y = 0; y < tile; ++y) {
            for (int x = 0; x < tile; ++x) {
                glm::vec3 colour(0.0f), normal(0.0f);
                int covered = 0;
                for (int sy = 0; sy < ss; ++sy) {
                    for (int sx = 0; sx < ss; ++sx) {
                        const Sample& s = samples[static_cast<std::size_t>(y * ss + sy) * grid + (x * ss + sx)];
                        if (!s.covered) continue;
                        colour += s.colour;
                        normal += s.normal;
                        emissive_sum += glm::dvec3(s.emissive);
                        emissive_count += 1.0;
                        ++covered;
                    }
                }
                if (covered == 0) continue;
                colour /= static_cast<float>(covered);
                const float len = glm::length(normal);
                normal = len > 1e-6f ? normal / len : toward;
                const std::size_t at = (static_cast<std::size_t>(y) * atlas.width + x0 + x) * 4;
                const std::uint8_t alpha = std::max<std::uint8_t>(1, to_byte(static_cast<float>(covered) / static_cast<float>(ss * ss)));
                atlas.albedo[at] = srgb_byte(colour.r);
                atlas.albedo[at + 1] = srgb_byte(colour.g);
                atlas.albedo[at + 2] = srgb_byte(colour.b);
                atlas.albedo[at + 3] = alpha;
                // The view's own frame: right, up, toward the viewer.
                atlas.normals[at] = to_byte(glm::dot(normal, right) * 0.5f + 0.5f);
                atlas.normals[at + 1] = to_byte(normal.z * 0.5f + 0.5f);
                atlas.normals[at + 2] = to_byte(glm::dot(normal, toward) * 0.5f + 0.5f);
                atlas.normals[at + 3] = alpha;
            }
        }
        bleed(atlas.albedo, atlas.width, x0, tile);
        bleed(atlas.normals, atlas.width, x0, tile);
    }
    if (emissive_count > 0.0) atlas.emissive = glm::vec3(emissive_sum / emissive_count);
    return atlas;
}

} // namespace instance
} // namespace toy
