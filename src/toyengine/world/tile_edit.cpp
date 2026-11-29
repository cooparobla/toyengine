#include <toyengine/world/tile_edit.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

#include <toyengine/world/terrain_water.h>

namespace toy {
namespace world {

namespace {

/// Applies `fn` to every cell of `rect`, marking and returning the rect when anything changed
/// (fn returns true for a change).
IRect for_tiles(TerraData& d, const IRect& rect, const std::function<bool(TileCell&, int, int)>& fn) {
    const IRect r = rect.clipped(d.geometry().tiles_x, d.geometry().tiles_y);
    if (r.empty()) return IRect{};
    bool changed = false;
    for (int y = r.y0; y < r.y1; ++y)
        for (int x = r.x0; x < r.x1; ++x) changed = fn(d.at(x, y), x, y) || changed;
    if (!changed) return IRect{};
    d.mark_tiles_dirty(r);
    return r;
}

std::int16_t clamp_steps(int v) { return static_cast<std::int16_t>(std::clamp(v, 0, 32000)); }

/// Moves a tile's ground to `steps`. The water's surface level never moves with it (it is stored
/// absolute, not as a depth), but a bed that rose through it drains the tile. Returns whether
/// anything changed.
bool move_ground(TileCell& c, std::int16_t steps, float height_step) {
    if (steps == c.steps && c.ground_sub == 0) return false;
    c.steps = steps;
    // An edit is authored in whole steps, so it lands on one: a leftover fraction under a tile
    // the brush just levelled would put it back off the terrace the author asked for.
    c.ground_sub = 0;
    if (c.wet() && c.water_level <= static_cast<float>(steps) * height_step) {
        c.water_kind = static_cast<std::uint8_t>(WaterKind::None);
        c.water_level = 0.0f;
        c.flow = 0;
        c.flow_authored = 0;
    }
    return true;
}

} // namespace

IRect tile_raise(TerrainField& field, const IRect& rect, int delta, bool settle, const TileGrid* topology) {
    TerraData* d = field.data();
    if (!d) return IRect{};
    const float hstep = d->geometry().height_step;
    // The ground moves -- under water, the bed -- and the water re-settles to it: a bed raised
    // through its surface leaves land, ground lowered beside water floods.
    IRect changed = for_tiles(*d, rect, [delta, hstep](TileCell& c, int, int) {
        return move_ground(c, clamp_steps(c.steps + delta), hstep);
    });
    if (settle && !changed.empty()) changed.include(settle_water(field, changed, IRect{}, k_water_flood_cap, topology));
    return changed;
}

IRect tile_set_height(TerrainField& field, const IRect& rect, int steps, bool settle, const TileGrid* topology) {
    TerraData* d = field.data();
    if (!d) return IRect{};
    const float hstep = d->geometry().height_step;
    IRect changed = for_tiles(*d, rect, [steps, hstep](TileCell& c, int, int) {
        return move_ground(c, clamp_steps(steps), hstep);
    });
    if (settle && !changed.empty()) changed.include(settle_water(field, changed, IRect{}, k_water_flood_cap, topology));
    return changed;
}

IRect tile_paint(TerrainField& field, const IRect& rect, TileKind kind, bool side) {
    TerraData* d = field.data();
    if (!d) return IRect{};
    const TileKind side_kind = side_kind_for(kind);
    // Under water too: a bed is ground like any other.
    return for_tiles(*d, rect, [kind, side, side_kind](TileCell& c, int, int) {
        const TileCell before = c;
        c.set_top_kind(kind);
        if (side) c.set_side_kind(side_kind);
        return c != before;
    });
}

IRect tile_smooth(TerrainField& field, const IRect& rect, bool settle, const TileGrid* topology) {
    TerraData* d = field.data();
    if (!d) return IRect{};
    const IRect r = rect.clipped(d->geometry().tiles_x, d->geometry().tiles_y);
    if (r.empty()) return IRect{};
    const float hstep = d->geometry().height_step;
    // Read every neighbourhood before writing any, so the result does not depend on walk order.
    std::vector<std::int16_t> target;
    target.reserve(static_cast<std::size_t>(r.width() * r.height()));
    for (int y = r.y0; y < r.y1; ++y) {
        for (int x = r.x0; x < r.x1; ++x) {
            std::array<int, 9> n{};
            int k = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) n[static_cast<std::size_t>(k++)] = d->get(x + dx, y + dy).steps;
            std::nth_element(n.begin(), n.begin() + 4, n.end());
            const int cur = d->at(x, y).steps, med = n[4];
            target.push_back(static_cast<std::int16_t>(cur + (med > cur ? 1 : med < cur ? -1 : 0)));
        }
    }
    std::size_t i = 0;
    IRect changed = for_tiles(*d, r, [&](TileCell& t, int, int) { return move_ground(t, target[i++], hstep); });
    if (settle && !changed.empty()) changed.include(settle_water(field, changed, IRect{}, k_water_flood_cap, topology));
    return changed;
}

IRect tile_water(TerrainField& field, const IRect& rect, int level, bool fill, const TileGrid* topology) {
    TerraData* d = field.data();
    if (!d) return IRect{};
    const IRect r = rect.clipped(d->geometry().tiles_x, d->geometry().tiles_y);
    std::vector<glm::ivec2> seeds;
    for (int y = r.y0; y < r.y1; ++y)
        for (int x = r.x0; x < r.x1; ++x) seeds.push_back({x, y});
    // Fill floods the basin the brush is in, to `level`, as far as the ground holds it; drain
    // takes away the whole body the brush touches.
    const float hstep = d->geometry().height_step;
    return fill ? flood_water(field, seeds, static_cast<float>(level) * hstep, WaterKind::Lake, k_water_flood_cap, topology)
                : drain_water(field, seeds, k_water_flood_cap, topology);
}

// =====================================================================================
// The span-aware surface edit
// =====================================================================================

namespace {

/**
 * A column loaded out of the store, edited, normalised, and written back whole.
 *
 * The store's own span API is too raw to edit against: `set_spans()` appends rather than
 * reusing, so a pointer from `spans_at()` can dangle the moment another column is written, and
 * it validates nothing. So a column is COPIED out, and every invariant is established on the
 * copy before anything is published.
 *
 * The band model this maintains, which is the one both water builds read: band 0 stands on the
 * ground and is roofed by `roofs[0]`; band i stands on `roofs[i-1].top`; the open band stands
 * on the outermost span's top and has the sky over it. A band's water lives on the span that
 * roofs it -- and the OPEN band's lives on the cell.
 */
struct Column {
    std::int32_t ground_fine = 0;        ///< Solid from 0 to here, in 1/256 of a step.
    std::uint8_t kinds = 0;              ///< The ground's own top/side kinds.
    std::uint8_t sky_kind = 0;           ///< Water in the open band (the cell's).
    float        sky_level = 0.0f;       ///< That water's surface, absolute metres.
    std::uint8_t flow = 0;
    std::uint8_t flow_authored = 0;
    std::array<TileSpanRecord, k_max_column_roofs> roofs{};
    std::size_t  n = 0;                  ///< Spans in use, ordered bottom-up.

    bool operator==(const Column& o) const {
        if (n != o.n || ground_fine != o.ground_fine || kinds != o.kinds || sky_kind != o.sky_kind ||
            sky_level != o.sky_level || flow != o.flow || flow_authored != o.flow_authored) {
            return false;
        }
        for (std::size_t i = 0; i < n; ++i) {
            if (!(roofs[i] == o.roofs[i])) return false;
        }
        return true;
    }
};

/// The whole step the ground reaches up to. Rounded UP, so a ground standing part-way into a
/// step still counts as occupying it -- a ceiling level with that step has no air under it.
std::int32_t ground_whole(const Column& c) {
    return (c.ground_fine + k_sub_steps - 1) / k_sub_steps;
}

Column load_column(const TerraData& d, int tx, int ty) {
    const TileCell& cell = d.get(tx, ty);
    Column c;
    c.ground_fine = std::max(0, cell.ground_fine());
    c.kinds = cell.kinds;
    c.sky_kind = cell.water_kind;
    c.sky_level = cell.water_level;
    c.flow = cell.flow;
    c.flow_authored = cell.flow_authored;
    if (!cell.roofed()) return c;
    const auto [spans, count] = d.spans_at(tx, ty);
    if (count > 0) {
        // Copied, not referenced: set_spans() may reallocate the spill list under us.
        c.n = std::min(count, k_max_column_roofs);
        for (std::size_t i = 0; i < c.n; ++i) c.roofs[i] = spans[i];
        return c;
    }
    c.roofs[0] = TileSpanRecord{cell.roof_steps, cell.roof_top, cell.roof_kinds, 0, 0};
    c.n = 1;
    return c;
}

void store_column(TerraData& d, int tx, int ty, const Column& c) {
    TileCell& cell = d.at(tx, ty);
    const std::int32_t fine = std::clamp(c.ground_fine, 0, 32000 * k_sub_steps);
    cell.steps = static_cast<std::int16_t>(fine / k_sub_steps);
    cell.ground_sub = static_cast<std::uint8_t>(fine - static_cast<std::int32_t>(cell.steps) * k_sub_steps);
    cell.kinds = c.kinds;
    cell.water_kind = c.sky_kind;
    cell.water_level = c.sky_level;
    cell.flow = c.flow;
    cell.flow_authored = c.flow_authored;
    // set_spans() clears Roofed and Spilled for an empty list but leaves the pair itself behind,
    // so a column that lost its last roof would compare unequal to one that never had one.
    if (c.n == 0) {
        cell.roof_steps = 0;
        cell.roof_top = 0;
        cell.roof_kinds = 0;
    }
    // Republishes the cell's pair from the outermost entry and picks the spilled/unspilled form.
    d.set_spans(tx, ty, c.roofs.data(), c.n);
}

/// Drops span `i`. `lift_water` carries the water of the band it roofed up into the band above --
/// what happens when the lid itself is removed and the two spaces become one. Without it the
/// band is gone, filled or buried, and its water with it.
void drop_span(Column& c, std::size_t i, bool lift_water, float height_step) {
    const TileSpanRecord lost = c.roofs[i];
    if (lift_water && lost.water_kind != 0) {
        if (i + 1 >= c.n) {
            // The band is open to the sky now: its table becomes the column's own.
            c.sky_kind = lost.water_kind;
            c.sky_level = static_cast<float>(lost.water_steps) * height_step;
            c.flow = 0;            // a pool under rock has no downstream octant to inherit
            c.flow_authored = 0;
        } else {
            // It joins the band above, and the lower table is the one that holds.
            c.roofs[i + 1].water_kind = lost.water_kind;
            c.roofs[i + 1].water_steps = lost.water_steps;
        }
    }
    for (std::size_t k = i + 1; k < c.n; ++k) c.roofs[k - 1] = c.roofs[k];
    --c.n;
    c.roofs[c.n] = TileSpanRecord{};
}

/// Establishes every invariant: ordering, no degenerate or buried span, a ground below every
/// ceiling, no two spans touching, and every water table inside the band that holds it.
void normalise_column(Column& c, float height_step) {
    c.ground_fine = std::clamp(c.ground_fine, 0, 32000 * k_sub_steps);
    for (std::size_t i = 0; i < c.n; ++i) {
        c.roofs[i].under = static_cast<std::int16_t>(std::clamp<int>(c.roofs[i].under, 0, 32000));
        c.roofs[i].top = static_cast<std::int16_t>(std::clamp<int>(c.roofs[i].top, 0, 32000));
    }
    std::stable_sort(c.roofs.begin(), c.roofs.begin() + static_cast<std::ptrdiff_t>(c.n),
                     [](const TileSpanRecord& a, const TileSpanRecord& b) { return a.under < b.under; });

    // A lid milled away to nothing: the space under it joins the one above, water and all.
    for (std::size_t i = 0; i < c.n;) {
        if (c.roofs[i].top <= c.roofs[i].under) {
            drop_span(c, i, /*lift_water=*/true, height_step);
            continue;
        }
        ++i;
    }
    // Ground that has risen into a space: the space is gone, and where the lid went with it the
    // lid's own surface is the ground's now. This is the invariant the mesher needs -- a span
    // whose underside sits inside the ground would have its ceiling drawn inside rock.
    for (std::size_t i = 0; i < c.n;) {
        const std::int32_t g = ground_whole(c);
        if (c.roofs[i].top <= g) {                 // buried whole
            drop_span(c, i, /*lift_water=*/false, height_step);
            continue;
        }
        if (c.roofs[i].under <= g) {               // the air is gone; the lid joins the rock
            c.ground_fine = static_cast<std::int32_t>(c.roofs[i].top) * k_sub_steps;
            c.kinds = c.roofs[i].kinds;
            drop_span(c, i, /*lift_water=*/false, height_step);
            continue;
        }
        ++i;
    }
    // Two lids that met are one lid, and the band between them is gone.
    for (std::size_t i = 0; i + 1 < c.n;) {
        if (c.roofs[i].top >= c.roofs[i + 1].under) {
            c.roofs[i].top = std::max(c.roofs[i].top, c.roofs[i + 1].top);
            c.roofs[i].kinds = c.roofs[i + 1].kinds;   // the outer face is the one still seen
            drop_span(c, i + 1, /*lift_water=*/false, height_step);
            continue;
        }
        ++i;
    }
    // Each band's table, against the band it actually stands in. No settle: a table under rock
    // has nowhere to run to, so it is clamped where it still fits and dried where it does not.
    for (std::size_t i = 0; i < c.n; ++i) {
        if (c.roofs[i].water_kind == 0) continue;
        const std::int32_t floor = i == 0 ? ground_whole(c) : c.roofs[i - 1].top;
        if (c.roofs[i].water_steps >= c.roofs[i].under) {
            c.roofs[i].water_steps = static_cast<std::int16_t>(c.roofs[i].under - 1);
        }
        if (c.roofs[i].water_steps <= floor) {
            c.roofs[i].water_kind = 0;
            c.roofs[i].water_steps = 0;
        }
    }
    // And the open band's, which is the cell's own -- the rule move_ground() already applies.
    const std::int32_t outer = c.n > 0 ? c.roofs[c.n - 1].top : ground_whole(c);
    if (c.sky_kind != 0 && c.sky_level <= static_cast<float>(outer) * height_step) {
        c.sky_kind = static_cast<std::uint8_t>(WaterKind::None);
        c.sky_level = 0.0f;
        c.flow = 0;
        c.flow_authored = 0;
    }
}

/// One face a column offers an edit: which span it belongs to, which side of it, and where it is.
struct ColumnFace {
    int span = 0;
    bool ceiling = false;
    float height = 0.0f;
};

/// How far from the picked height a face may be and still be taken as the one that was picked.
/// A pick lands on the face it hit, so this only has to absorb the step the hit sits inside and
/// a terrace or two of slope across a brush.
constexpr float k_surface_snap_steps = 4.0f;

/// Resolves which face of a column an edit means. Nearest first, so a floor one terrace up in
/// the next column is still that floor rather than a storey below it; then the highest face at
/// or below the pick, which is what a column with no face near it offers.
TileSurfaceEdit resolve_face(const Column& c, float height_steps, TileSurface surface) {
    std::array<ColumnFace, k_max_column_roofs + 1> faces{};
    std::size_t count = 0;
    if (surface == TileSurface::Ceiling) {
        for (std::size_t i = 0; i < c.n; ++i) {
            faces[count++] = ColumnFace{static_cast<int>(i) + 1, true, static_cast<float>(c.roofs[i].under)};
        }
    } else {
        // The ground's TRUE height, fraction and all -- not `ground_whole()`. That one rounds up
        // so a part-filled step still blocks a ceiling, which is what the span invariants want;
        // but this number is what a caller draws its cue at and compares its pick against, and
        // on a world with a sub-step height plane the rounded one is up to a whole step clear of
        // the ground the mesher built.
        faces[count++] = ColumnFace{0, false,
                                    static_cast<float>(c.ground_fine) / static_cast<float>(k_sub_steps)};
        for (std::size_t i = 0; i < c.n; ++i) {
            faces[count++] = ColumnFace{static_cast<int>(i) + 1, false, static_cast<float>(c.roofs[i].top)};
        }
    }
    TileSurfaceEdit out;
    if (count == 0) return out;      // a ceiling asked for in a column that has none

    std::size_t best = count;
    float best_d = k_surface_snap_steps + 1.0f;
    for (std::size_t i = 0; i < count; ++i) {
        const float d = std::abs(faces[i].height - height_steps);
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    if (best >= count || best_d > k_surface_snap_steps) {
        best = count;
        if (surface == TileSurface::Ceiling) {
            for (std::size_t i = 0; i < count; ++i) {   // the lowest ceiling above the pick
                if (faces[i].height >= height_steps) { best = i; break; }
            }
            if (best >= count) best = count - 1;
        } else {
            for (std::size_t i = 0; i < count; ++i) {   // the highest face at or below it
                if (faces[i].height <= height_steps) best = i;
            }
            if (best >= count) best = 0;
        }
    }
    out.span = faces[best].span;
    out.ceiling = faces[best].ceiling;
    out.height_steps = faces[best].height;
    out.valid = true;
    return out;
}

/// Moves the resolved face. Every consequence of the move is normalise_column()'s.
void apply_face(Column& c, const TileSurfaceEdit& at, int delta) {
    if (at.span == 0) {
        // A notch is a whole step, and it KEEPS the column's fraction. Quantising to the whole
        // step instead is invisible on a terraced world -- every `ground_fine` there is already
        // a multiple of `k_sub_steps` -- and on a world with a sub-step height plane it flattens
        // the column the first time it is touched, so a smooth hillside grows a flat scar
        // wherever the brush has been.
        c.ground_fine = std::clamp<int>(c.ground_fine + delta * k_sub_steps, 0, 32000 * k_sub_steps);
        return;
    }
    const std::size_t i = static_cast<std::size_t>(at.span - 1);
    if (i >= c.n) return;
    if (at.ceiling) {
        c.roofs[i].under = static_cast<std::int16_t>(std::clamp<int>(c.roofs[i].under + delta, 0, 32000));
    } else {
        c.roofs[i].top = static_cast<std::int16_t>(std::clamp<int>(c.roofs[i].top + delta, 0, 32000));
    }
}

} // namespace

float tile_hit_height(const TerraData& data, const TileHit& hit) {
    const TileCell& cell = data.get(hit.tile.x, hit.tile.y);
    if (hit.span <= 0) return cell.ground_steps();
    const auto [spans, count] = data.spans_at(hit.tile.x, hit.tile.y);
    const TileSpanRecord one{cell.roof_steps, cell.roof_top, cell.roof_kinds, 0, 0};
    const TileSpanRecord* list = count > 0 ? spans : &one;
    const std::size_t n = count > 0 ? count : (cell.roofed() ? 1u : 0u);
    const std::size_t i = static_cast<std::size_t>(hit.span - 1);
    if (i >= n) return cell.ground_steps();
    return static_cast<float>(hit.ceiling ? list[i].under : list[i].top);
}

TileSurfaceEdit tile_surface_at(const TerraData& data, int tx, int ty, float height_steps,
                                TileSurface surface, int delta) {
    if (tx < 0 || ty < 0 || tx >= data.geometry().tiles_x || ty >= data.geometry().tiles_y) {
        return TileSurfaceEdit{};
    }
    const Column before = load_column(data, tx, ty);
    TileSurfaceEdit out = resolve_face(before, height_steps, surface);
    if (!out.valid || delta == 0) return out;
    Column after = before;
    apply_face(after, out, delta);
    normalise_column(after, data.geometry().height_step);
    out.breaks_through = after.n != before.n;
    return out;
}

bool tile_raise_column_surface(TerraData& data, int tx, int ty, float height_steps,
                               TileSurface surface, int delta) {
    if (tx < 0 || ty < 0 || tx >= data.geometry().tiles_x || ty >= data.geometry().tiles_y) return false;
    const Column before = load_column(data, tx, ty);
    const TileSurfaceEdit at = resolve_face(before, height_steps, surface);
    if (!at.valid) return false;
    Column after = before;
    apply_face(after, at, delta);
    normalise_column(after, data.geometry().height_step);
    if (after == before) return false;
    store_column(data, tx, ty, after);
    return true;
}

IRect tile_raise_surface(TerrainField& field, const IRect& rect, float height_steps,
                         TileSurface surface, int delta, bool settle, const TileGrid* topology) {
    TerraData* d = field.data();
    if (!d) return IRect{};
    const IRect r = rect.clipped(d->geometry().tiles_x, d->geometry().tiles_y);
    if (r.empty() || delta == 0) return IRect{};
    bool changed = false;
    for (int y = r.y0; y < r.y1; ++y) {
        for (int x = r.x0; x < r.x1; ++x) {
            changed = tile_raise_column_surface(*d, x, y, height_steps, surface, delta) || changed;
        }
    }
    if (!changed) return IRect{};
    // set_spans() journals nothing, and an edit that moved only a ceiling changed no field of
    // the cell -- so without this the chunk would never be told to re-mesh.
    d->mark_tiles_dirty(r);
    IRect out = r;
    if (settle) out.include(settle_water(field, r, IRect{}, k_water_flood_cap, topology));
    return out;
}

} // namespace world
} // namespace toy
