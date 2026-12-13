/**
 * @file impostor_test.cpp
 * @brief The impostor baker (toyengine/instance/impostor.h) and the two decisions made around it:
 *        which atlas view a viewer sees, and when a chunk swaps to its impostor.
 *
 * The baker is a software rasteriser, so what is pinned is what a picture of a known shape must
 * hold: the atlas is a row of square views; every view of a solid has coverage and clear
 * corners; the quad is the shape's own size plus the margin; a cone is narrow at the top and
 * wide at the bottom; the sides of a two-coloured shape are told apart and land on the side of
 * the picture the viewer would see them on; colour stays inside the baked shading's range and
 * reaches past the silhouette into the transparent texels; the normal seen head-on points at
 * the viewer; and the same input bakes the same bytes.
 *
 * Also that `impostor_start` reaches a prototype from scene YAML and is 0 when it is not written.
 */

#include <coopa/testing/test.h>

#include <cmath>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <coopa/asset/asset_manager.h>
#include <coopa/scene/scene.h>
#include <coopa/scene/scene_loader.h>

#include <toyengine/instance/impostor.h>
#include <toyengine/instance/instance_painter.h>
#include <toyengine/instance/instance_set.h>

#include "engine/support/checks.h"

COOPA_TEST_SUITE("impostor");

using toy::instance::ImpostorAtlas;
using toy::instance::ImpostorParams;
using toy::instance::ImpostorPart;
using toy::instance::bake_impostor;

namespace {

constexpr float k_pi = 3.14159265358979f;

/** @brief A cone standing on z = 0: base radius 1, apex at z = 2, with its base closed. */
ImpostorPart cone() {
    ImpostorPart part;
    const int sides = 24;
    part.positions.push_back({0.0f, 0.0f, 2.0f});
    part.positions.push_back({0.0f, 0.0f, 0.0f});
    for (int i = 0; i < sides; ++i) {
        const float a = 2.0f * k_pi * static_cast<float>(i) / static_cast<float>(sides);
        part.positions.push_back({std::cos(a), std::sin(a), 0.0f});
    }
    for (int i = 0; i < sides; ++i) {
        const std::uint32_t a = 2u + static_cast<std::uint32_t>(i), b = 2u + static_cast<std::uint32_t>((i + 1) % sides);
        part.indices.insert(part.indices.end(), {0u, a, b});
        part.indices.insert(part.indices.end(), {1u, b, a});
    }
    part.albedo = glm::vec3(0.2f, 0.6f, 0.1f);
    return part;
}

/** @brief An axis-aligned box as twelve triangles, with no normals of its own. */
ImpostorPart box(const glm::vec3& lo, const glm::vec3& hi, const glm::vec3& albedo) {
    ImpostorPart part;
    for (int c = 0; c < 8; ++c) part.positions.push_back({(c & 1) ? hi.x : lo.x, (c & 2) ? hi.y : lo.y, (c & 4) ? hi.z : lo.z});
    part.indices = {0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4, 2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5};
    part.albedo = albedo;
    return part;
}

/** @brief One texel of an atlas image: view, then column and row inside that view. */
const std::uint8_t* texel(const ImpostorAtlas& atlas, const std::vector<std::uint8_t>& image, int view, int x, int y) {
    return &image[(static_cast<std::size_t>(y) * atlas.width + static_cast<std::size_t>(view * atlas.tile + x)) * 4];
}

/** @brief How many texels of one view's row are inside the silhouette. */
int row_coverage(const ImpostorAtlas& atlas, int view, int y) {
    int n = 0;
    for (int x = 0; x < atlas.tile; ++x) n += texel(atlas, atlas.albedo, view, x, y)[3] >= 128 ? 1 : 0;
    return n;
}

float srgb_to_linear(std::uint8_t byte) {
    const float c = static_cast<float>(byte) / 255.0f;
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

} // namespace

COOPA_TEST(a_cone_bakes_into_a_row_of_views_the_size_of_the_cone) {
    const ImpostorParams params;
    const ImpostorAtlas atlas = bake_impostor({cone()}, params);
    require(!atlas.empty(), "impostor: a cone bakes");
    expect(atlas.views == 8 && atlas.tile == 64, "impostor: eight 64-pixel views by default");
    expect(atlas.width == 8 * 64 && atlas.height == 64, "impostor: the views lie in one row");
    expect(atlas.albedo.size() == static_cast<std::size_t>(atlas.width) * atlas.height * 4, "impostor: the colour image is RGBA8");
    expect(atlas.normals.size() == atlas.albedo.size(), "impostor: and the normal image is the same size");

    // The quad is the cone's box grown by the margin kept clear on every side.
    const float grow = 64.0f / 60.0f;
    expect_near(atlas.half_width, 1.0f * grow, 1e-4f, "impostor: half as wide as the cone's base, plus the margin");
    expect_near(atlas.quad_height, 2.0f * grow, 1e-4f, "impostor: as tall as the cone, plus the margin");
    expect_near(atlas.pivot, -0.5f * (2.0f * grow - 2.0f), 1e-4f, "impostor: its bottom edge is the margin under the cone's base");

    for (int view = 0; view < atlas.views; ++view) {
        int covered = 0;
        for (int y = 0; y < atlas.tile; ++y) covered += row_coverage(atlas, view, y);
        // A triangle two units wide and two tall, in a 60 by 60 pixel box: about 1800 texels.
        expect(covered > 1500 && covered < 2100,
               "impostor: view " + std::to_string(view) + " holds the cone's silhouette (" + std::to_string(covered) + " texels)");
        for (const auto& [x, y] : {std::pair{0, 0}, std::pair{63, 0}, std::pair{0, 63}, std::pair{63, 63}}) {
            expect(texel(atlas, atlas.albedo, view, x, y)[3] == 0, "impostor: a view's corners are outside the silhouette");
        }
        // Row 0 is the top of the object: the apex is narrow and the base wide.
        expect(row_coverage(atlas, view, 6) < 8, "impostor: narrow at the apex");
        expect(row_coverage(atlas, view, 58) > 48, "impostor: wide at the base");
        expect(row_coverage(atlas, view, 0) == 0 && row_coverage(atlas, view, 63) == 0, "impostor: the margin rows are clear");
    }
}

COOPA_TEST(colour_is_the_albedo_shaded_a_little_and_reaches_past_the_silhouette) {
    const ImpostorParams params;
    const ImpostorPart shape = cone();
    const ImpostorAtlas atlas = bake_impostor({shape}, params);
    require(!atlas.empty(), "impostor: a cone bakes");
    int checked = 0, outside = 0, dark_outside = 0;
    for (int view = 0; view < atlas.views; ++view) {
        for (int y = 0; y < atlas.tile; ++y) {
            for (int x = 0; x < atlas.tile; ++x) {
                const std::uint8_t* t = texel(atlas, atlas.albedo, view, x, y);
                if (t[3] == 255) {
                    ++checked;
                    for (int c = 0; c < 3; ++c) {
                        const float v = srgb_to_linear(t[c]);
                        expect(v <= shape.albedo[c] + 0.01f && v >= shape.albedo[c] * (1.0f - params.shade) - 0.01f,
                               "impostor: a texel inside the silhouette is the albedo, darkened by no more than the shade");
                    }
                } else if (t[3] == 0) {
                    ++outside;
                    // The cone is green: a texel left black would show as a dark fringe.
                    dark_outside += t[1] < 40 ? 1 : 0;
                }
            }
        }
    }
    expect(checked > 8000, "impostor: there was a silhouette to check (" + std::to_string(checked) + " texels)");
    expect(outside > 8000 && dark_outside == 0,
           "impostor: every texel outside the silhouette carries its colour (" + std::to_string(dark_outside) + " of " +
               std::to_string(outside) + " are dark)");
}

COOPA_TEST(the_sides_of_a_shape_are_told_apart) {
    // Red on the object's +X side, blue on its -X side.
    const glm::vec3 red(0.8f, 0.05f, 0.05f), blue(0.05f, 0.05f, 0.8f);
    const std::vector<ImpostorPart> parts = {box({0.2f, -0.5f, 0.0f}, {1.0f, 0.5f, 1.0f}, red),
                                             box({-1.0f, -0.5f, 0.0f}, {-0.2f, 0.5f, 1.0f}, blue)};
    const ImpostorAtlas atlas = bake_impostor(parts);
    require(!atlas.empty(), "impostor: two boxes bake");
    const auto count = [&](int view, int x_lo, int x_hi, bool want_red) {
        int n = 0;
        for (int y = 0; y < atlas.tile; ++y) {
            for (int x = x_lo; x < x_hi; ++x) {
                const std::uint8_t* t = texel(atlas, atlas.albedo, view, x, y);
                if (t[3] < 128) continue;
                n += (want_red ? t[0] > t[2] : t[2] > t[0]) ? 1 : 0;
            }
        }
        return n;
    };
    // View 0 looks from +X: the red box hides the blue one behind it. View 4 is the other side.
    expect(count(0, 0, 64, true) > 400 && count(0, 0, 64, false) == 0, "impostor: from +X only the red box is seen");
    expect(count(4, 0, 64, false) > 400 && count(4, 0, 64, true) == 0, "impostor: from -X only the blue one");
    // View 2 looks from +Y, where the object's +X is on the viewer's left.
    expect(count(2, 0, 32, true) > 200 && count(2, 0, 32, false) == 0, "impostor: from +Y the red box is on the left");
    expect(count(2, 32, 64, false) > 200 && count(2, 32, 64, true) == 0, "impostor: and the blue one on the right");
    // And from -Y they are the other way round.
    expect(count(6, 0, 32, false) > 200 && count(6, 32, 64, true) > 200, "impostor: from -Y they change sides");

    // A face seen head-on has its normal on the viewer: (0, 0, 1) in the view's frame.
    const std::uint8_t* n = texel(atlas, atlas.normals, 0, 32, 40);
    expect(texel(atlas, atlas.albedo, 0, 32, 40)[3] == 255, "impostor: the middle of the red face is covered");
    expect(std::abs(n[0] - 128) <= 2 && std::abs(n[1] - 128) <= 2 && n[2] >= 253, "impostor: and its normal points at the viewer");
    // The cone's flank leans back: seen from the side its normal has an upward part.
    const ImpostorAtlas leaning = bake_impostor({cone()});
    expect(texel(leaning, leaning.normals, 0, 32, 40)[1] > 150, "impostor: a surface leaning back has a normal leaning up");
}

COOPA_TEST(a_bake_is_deterministic_and_bounded_by_what_it_is_given) {
    const std::vector<ImpostorPart> parts = {cone(), box({1.5f, -0.2f, 0.5f}, {2.0f, 0.2f, 3.0f}, glm::vec3(0.4f))};
    const ImpostorAtlas a = bake_impostor(parts), b = bake_impostor(parts);
    expect(a.albedo == b.albedo && a.normals == b.normals, "impostor: the same parts bake the same bytes");
    expect(a.half_width == b.half_width && a.quad_height == b.quad_height && a.pivot == b.pivot, "impostor: and the same quad");
    // The quad takes in every part: the box reaches further out and higher than the cone.
    const float grow = 64.0f / 60.0f;
    expect_near(a.half_width, std::sqrt(2.0f * 2.0f + 0.2f * 0.2f) * grow, 1e-3f, "impostor: as wide as the furthest part's turn about the axis");
    expect_near(a.quad_height, 3.0f * grow, 1e-3f, "impostor: as tall as the tallest part");

    // A part's place in the object moves it in the picture.
    ImpostorPart raised = cone();
    raised.local = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 5.0f));
    const ImpostorAtlas up = bake_impostor({raised});
    expect_near(up.pivot, 5.0f - 0.5f * (2.0f * grow - 2.0f), 1e-3f, "impostor: a raised part raises the quad");

    ImpostorParams small;
    small.views = 4;
    small.tile = 16;
    const ImpostorAtlas four = bake_impostor({cone()}, small);
    expect(four.width == 64 && four.height == 16 && four.views == 4, "impostor: the views and the tile are the caller's");

    expect(bake_impostor({}).empty(), "impostor: nothing bakes to nothing");
    ImpostorPart broken = cone();
    broken.indices = {0, 1, 9999};
    expect(bake_impostor({broken}).empty(), "impostor: a triangle naming a vertex that is not there is not drawn");

    ImpostorPart glowing = cone();
    glowing.emissive = glm::vec3(0.5f, 0.25f, 0.0f);
    const ImpostorAtlas glow = bake_impostor({glowing});
    expect_near(glow.emissive.r, 0.5f, 1e-4f, "impostor: one glowing part's emission is the impostor's");
    expect_near(glow.emissive.g, 0.25f, 1e-4f, "impostor: in every channel");
    expect(a.emissive == glm::vec3(0.0f), "impostor: and parts that do not glow leave it dark");
}

COOPA_TEST(a_viewer_sees_the_view_baked_from_nearest_its_side) {
    using toy::instance::impostor_view_for;
    expect(impostor_view_for(0.0f, 8) == 0, "impostor: from +X, view 0");
    expect(impostor_view_for(0.5f * k_pi, 8) == 2, "impostor: from +Y, view 2");
    expect(impostor_view_for(k_pi, 8) == 4 && impostor_view_for(-k_pi, 8) == 4, "impostor: from -X, view 4, whichever way round");
    expect(impostor_view_for(-0.5f * k_pi, 8) == 6, "impostor: from -Y, view 6");
    expect(impostor_view_for(0.38f, 8) == 0 && impostor_view_for(0.40f, 8) == 1, "impostor: the choice changes half way between two views");
    expect(impostor_view_for(-0.2f, 8) == 0 && impostor_view_for(2.0f * k_pi - 0.2f, 8) == 0, "impostor: and wraps round to view 0");
}

COOPA_TEST(a_chunk_swaps_to_its_impostor_past_the_start_and_back_a_little_inside_it) {
    using toy::instance::impostor_wanted;
    expect(!impostor_wanted(1000.0f, 0.0f, false) && !impostor_wanted(1000.0f, 0.0f, true), "impostor: a start of 0 never swaps");
    expect(!impostor_wanted(99.0f, 100.0f, false), "impostor: nearer than the start it is meshes");
    expect(impostor_wanted(101.0f, 100.0f, false), "impostor: past it, the impostor");
    expect(impostor_wanted(95.0f, 100.0f, true), "impostor: once swapped it stays swapped a little inside the start");
    expect(!impostor_wanted(89.0f, 100.0f, true), "impostor: and returns to meshes further in");
}

COOPA_TEST(impostor_start_is_a_prototype_key_and_defaults_to_never) {
    // The parser keeps a reference to the manager it was registered with.
    static coopa::asset::AssetManager assets;
    toy::instance::register_instance_components(assets);
    coopa::scene::Scene scene = coopa::scene::SceneLoader::load_from_node(fkyaml::node::deserialize(std::string(
        "scene:\n"
        "  scene_name: impostor_yaml\n"
        "  root_objects:\n"
        "    - name: forest\n"
        "      components:\n"
        "        - { type: Transform }\n"
        "        - type: InstancePainter\n"
        "          data: instances/impostor_test_forest.instances\n"
        "          prototypes:\n"
        "            - object: objects/nature/pine\n"
        "              draw_distance: 600\n"
        "              impostor_start: 120\n"
        "            - object: objects/nature/fern\n")), "impostor_test.yaml");
    auto* painter = scene.find_first_component<toy::instance::InstancePainter>();
    require(painter != nullptr && painter->prototypes.size() == 2, "impostor: the painter parsed with both prototypes");
    expect(painter->prototypes[0].impostor_start == 120.0f, "impostor: impostor_start is read");
    expect(painter->prototypes[0].draw_distance == 600.0f, "impostor: beside the draw distance, which stays the far limit");
    expect(painter->prototypes[1].impostor_start == 0.0f, "impostor: and is 0 -- never -- when it is not written");
    expect(!painter->prototypes[0].has_impostor(), "impostor: asking for one is not having one: nothing is baked until it resolves");
    toy::instance::InstanceSetStore::instance().clear();
}
