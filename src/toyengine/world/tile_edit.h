/**
 * @file tile_edit.h
 * @brief Editing a terraced terrain's ground: raise / lower, set height, paint a surface, smooth
 *        -- as pure functions over a TerrainField, for the editor's brushes AND for gameplay.
 *
 * Writes `TileCell::steps` directly, so these are for a field with NO height plane -- the tile's
 * own `steps` IS the ground there. (A field with a height plane keeps `steps` as a maintained
 * cache of it; sculpting that one goes through the height plane itself, not these.)
 *
 * These are the ground half of editing; terrain_water.h is the water half, and every operation
 * here that moves ground ends by settling the water over it, because the two cannot be allowed
 * to disagree: a bed raised through its surface leaves land, and ground lowered beside water
 * floods. That is why each returns a rect that may reach well past the one it was given.
 *
 * A column may carry a solid span over its head, and the surface a tool means is then one of
 * several: `tile_raise_surface()` is the operation that takes which one as a parameter, and the
 * only one here that reads or writes a span. The five below write the ground alone, so a column
 * with a roof over it has its FLOOR moved by them -- and the space over that floor can be filled
 * or buried without their noticing.
 *
 * `settle` is what lets a caller take the water part a frame at a time instead: with it off,
 * the ground moves and the water is left to a WaterSettle the caller drives (see
 * TerrainComponent::raise_tiles(), which is how gameplay edits). The editor leaves it on.
 *
 * No GPU, no Scene, no mapcoopa -- a walk over the tile grid, which is also what makes these
 * testable with nothing but a TerrainField.
 */

#ifndef TOYENGINE_WORLD_TILE_EDIT_H
#define TOYENGINE_WORLD_TILE_EDIT_H

#include <cstdint>

#include <glm/glm.hpp>

#include <toyengine/world/tile_grid.h>
#include <toyengine/world/terrain_field.h>

namespace toy {
namespace world {

/**
 * @brief Raises (delta > 0) or lowers every tile's ground in `rect` by `delta` steps; never
 *        below 0. Under water the bed moves.
 *
 * @param settle Settle the water over the moved ground before returning (see the file doc).
 * @param topology The tile layout, so the settle's spread wraps as the layout does.
 * @return The tiles changed -- past `rect` when water ran in or off.
 */
IRect tile_raise(TerrainField& field, const IRect& rect, int delta, bool settle = true,
                 const TileGrid* topology = nullptr);

/** @brief Sets every tile's ground in `rect` to `steps` (under water, the bed), then settles. */
IRect tile_set_height(TerrainField& field, const IRect& rect, int steps, bool settle = true,
                      const TileGrid* topology = nullptr);

/** @brief Paints the top kind (and, with `side`, the matching side kind) -- beds under water included. */
IRect tile_paint(TerrainField& field, const IRect& rect, TileKind kind, bool side);

/**
 * @brief Moves each tile one step toward the median of its 3 x 3 neighbourhood (terraces stay
 *        whole steps), then settles the water.
 */
IRect tile_smooth(TerrainField& field, const IRect& rect, bool settle = true,
                  const TileGrid* topology = nullptr);

/**
 * @brief Water: `fill` floods the basin `rect` is in up to terrace `level` -- every tile
 *        connected to it whose ground is lower, as far as the ground holds the water;
 *        otherwise drains the whole body it touches. The returned rect is the flood's.
 */
IRect tile_water(TerrainField& field, const IRect& rect, int level, bool fill,
                 const TileGrid* topology = nullptr);

/**
 * @enum TileSurface
 * @brief Which face of a column an edit moves.
 */
enum class TileSurface : std::uint8_t {
    Floor,    ///< What a body at that height stands on: the ground, or a roof's TOP.
    Ceiling,  ///< The underside over it -- the roof of an enclosed space, seen from inside.
};

/**
 * @struct TileSurfaceEdit
 * @brief What an edit would do to one column, without doing it.
 *
 * What a highlight is drawn at and what a readout reads: a column with a roof over it holds the
 * floor of the open space in `steps`, so "the surface" there is a question with two answers and
 * the one meant has to be resolved before anything can be drawn at it.
 */
struct TileSurfaceEdit {
    int   span = 0;               ///< 0 the ground, 1.. the roofs bottom-up (`GroundLevel::span`).
    bool  ceiling = false;        ///< Whether the resolved face is that span's underside.
    float height_steps = 0.0f;    ///< Where that face is now, in whole steps.
    bool  breaks_through = false; ///< This delta would remove a lid or close a space entirely.
    bool  valid = false;          ///< False where the column carries no such face.
};

/**
 * @brief The height in steps of the face a pick landed on, read off its span rather than its
 *        point.
 *
 * The bridge from a ray cast to an edit, and what keeps both free of the grid's shape: a hit
 * carries the tile and the span, and the span carries the height. On a grid that is not a plane
 * there is no z to take off the point.
 */
float tile_hit_height(const TerraData& data, const TileHit& hit);

/**
 * @brief Resolves the face tile_raise_surface() would move in one column, and whether moving it
 *        by `delta` breaks through.
 */
TileSurfaceEdit tile_surface_at(const TerraData& data, int tx, int ty, float height_steps,
                                TileSurface surface, int delta = 0);

/**
 * @brief Moves the ONE surface of each column of `rect` that lies at `height_steps`, spans and
 *        all -- what a tool that has to work inside an enclosed space edits with.
 *
 * tile_raise() writes one height per column, so lowering a column with a roof over it silently
 * eats the space under it. This resolves a target per column by HEIGHT rather than by span
 * index -- an index is not comparable between columns -- so a rect straddling the mouth of a
 * space moves its floor where there is one at that height and the open ground beside it. Then
 * it maintains every invariant the mesher and the water builds rest on: a ground below every
 * ceiling, no span inside another, a step of air in every open band, each band's table inside
 * its own band, and both ends of every span in range.
 *
 * Breaking through is allowed, and is the point. A lid milled thinner than nothing is REMOVED
 * and the space under it joins the one above -- open sky at the top, which lifts the water
 * standing in it onto the column. A floor raised into its own ceiling CLOSES the space and the
 * span goes with it, the lid's own surface becoming the ground's. Nothing is clamped to preserve
 * a space the edit asked to close; terrain_shore.cpp's one-step lid floor is a GRADING rule --
 * a pass that may not change topology -- and deliberately does not apply here.
 *
 * Water inside a band is clamped or dried, never settled: the settle (terrain_water.h) knows
 * only the open sheet, so `settle` reaches exactly the columns that ended open to the sky.
 *
 * @param field        The terrain. No height plane, as with every function here.
 * @param rect         The tiles, already clipped to one region by TileGrid::clip_brush().
 * @param height_steps Which surface of each column to move: the picked face's height in whole
 *                     steps, from tile_hit_height().
 * @param surface      Floor or ceiling.
 * @param delta        Whole steps to move it by, signed.
 * @param settle       Settle the open sheet over the columns that ended open to it.
 * @param topology     The tile layout, so that settle's spread wraps as the layout does.
 * @return The tiles changed, marked dirty. Empty when nothing moved.
 */
IRect tile_raise_surface(TerrainField& field, const IRect& rect, float height_steps,
                         TileSurface surface, int delta, bool settle = true,
                         const TileGrid* topology = nullptr);

/**
 * @brief The same edit on one column, as a pure rewrite of its cell and its span list.
 *
 * Where the invariants live, so a test can pin them one column at a time with no grid, no
 * topology and no water settle. Marks nothing dirty -- the rect walk above does that once.
 *
 * @return Whether the cell OR the span list changed. Both are asked, because an edit that moves
 *         only a ceiling changes no field of the cell -- the cell duplicates the OUTERMOST span
 *         and nothing else -- so a caller comparing cells alone would never mark the tile dirty
 *         and the chunk would never re-mesh.
 */
bool tile_raise_column_surface(TerraData& data, int tx, int ty, float height_steps,
                               TileSurface surface, int delta);

} // namespace world
} // namespace toy

#endif // TOYENGINE_WORLD_TILE_EDIT_H
