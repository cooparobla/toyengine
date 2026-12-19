/**
 * @file editor_app.h
 * @brief The toyengine editor: menus, tabs, panels, viewport tools -- everything above the
 *        embedded Engine.
 *
 * Tabs:
 *   Scene             hierarchy | viewport | inspector, asset browser below
 *   Asset             mesh & material editing against a private preview scene
 *   Render Settings   config.yaml's render block, applied live (or on renderer restart)
 *   Project Settings  window/physics/jobs/output, default scene, packaging
 *
 * Frame flow (see Engine::tick()):
 *   pre_scene_update  viewport camera/gizmo input is read inside the UI callback instead
 *   late_update       the overlay scene's ImmediateCanvas runs draw_() -- all UI, all
 *                     document edits; anything that restructures the engine's scenes is
 *                     queued in deferred_
 *   post_late_update  deferred_ runs: scene rebuilds, play/stop, tab scene switches
 *   pre_render        editor camera made main, display region set, grid lines pushed
 */

#ifndef TOYEDITOR_APP_EDITOR_APP_H
#define TOYEDITOR_APP_EDITOR_APP_H

#include "editor_types.h"
#include "editor/app/ui/metrics.h"
#include "editor/app/ui/viewport_chrome.h"
#include "editor/app/ui/topbar.h"
#include "editor/app/ui/timeline.h"
#include "editor/app/ui/mesh_tools.h"
#include "editor/app/ui/instances.h"
#include "asset_documents.h"
#include "editor_theme.h"
#include "sculpt_preview.h"
#include "paint_preview.h"
#include "trackpad.h"
#include "../anim/clip_model.h"
#include "../anim/clip_pose.h"
#include "project.h"
#include "scene_sync.h"

#include "../build/build_pipeline.h"
#include "../build/packager.h"
#include "../core/naming.h"
#include "../core/process.h"
#include "../core/scene_document.h"
#include "../mesh/auto_weights.h"
#include "../mesh/mesh_bvh.h"
#include "../mesh/mesh_loops.h"
#include "../mesh/mesh_mirror.h"
#include "../mesh/mesh_ops.h"
#include "../mesh/proportional.h"
#include "../mesh/mesh_subdivide.h"
#include "../mesh/mesh_topology.h"
#include "../mesh/sculpt.h"
#include "../mesh/shader_ball.h"
#include "../mesh/primitives.h"
#include "../schema/component_schema.h"
#include "../instance/instance_brush.h"
#include "../terrain/terrain_brush.h"
#include "../terrain/tile_brush.h"
#include "../schema/inspector.h"
#include "../schema/ui_theme_schema.h"
#include "../schema/settings_schema.h"
#include "../viewport/editor_camera.h"
#include "../viewport/gizmo.h"
#include "../viewport/modal_transform.h"
#include "../rig/bone_pick.h"
#include "../rig/rig_edit_ops.h"
#include "../rig/rig_selection.h"
#include "../rig/bone_pose_edit.h"
#include "../ui/log_view.h"
#include "../ui/logo.h"

#include <toyengine/rig/rig_component.h>
#include <toyengine/rig/skeletal_animator.h>

#include <toyengine/core/config.h>
#include <toyengine/core/branding.h>
#include <toyengine/core/engine.h>
// engine.h declares AudioSystem only; the Audio asset tab holds sfxcoopa values by value
// and calls into the system, so this header needs both definitions.
#include <toyengine/audio/audio_system.h>
#include <sfxcoopa/data/import_settings.h>
#include <sfxcoopa/mixer/voice.h>
#include <toyengine/render/passes/debug_line_pass.h>
#include <physxcoopa/components/collider.h>
#include <physxcoopa/debug/shape_draw.h>
#include <physxcoopa/util/transform_bridge.h>
#include <toyengine/particles/particle_system.h>
#include <toyengine/world/heightmap_terrain.h>
#include <toyengine/world/terrain_component.h>

#include <gfxcoopa/engine/components/mesh_renderer.h>
#include <gfxcoopa/engine/components/register.h>
#include <gfxcoopa/engine/data/mesh.h>

#include <uicoopa/immediate/imm_canvas.h>
#include <uicoopa/immediate/imm_file_dialog.h>

#include <coopa/scene/scene_loader.h>

#include <root_directory.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <tuple>
#include <unordered_map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace toy::editor {

/// Extracted panels, held behind forward declarations so their headers never reach this
/// one -- editing a panel recompiles that panel and editor_app.cpp, not all of them.
class EditorContext;
class ConsolePanel;
class WeatherPanel;
class ViewportChromePanel;
class UiCanvasPanel;
class NodeGraphPanel;
class CurvePenPanel;
class TopbarPanel;
class TimelinePanel;
class TileModePanel;
class TerrainPanel;
class InstancePaintPanel;
class SculptPanel;
class ThumbnailCache;
class PropertiesPanel;
class PaintPanel;
class MeshToolsPanel;
class InstancesPanel;
class AssetsPanel;
class WeightsPanel;
class WorldGeneratorPanel;
class PreferencesPanel;
class BuildPanel;
class TileTerrainPanel;
class ParticlePanel;
class ThemeEditorPanel;
class ProjectSettingsPanel;
class StatusBarPanel;
class OutlinerPanel;

namespace fs = std::filesystem;

/**
 * @brief Render settings the editor always uses on top of the project's: the viewport fills
 *        its panel (resolution_mode "fill", keeping the project's vertical resolution so pixel
 *        density matches the game) and is fitted, never integer-letterboxed.
 */
void apply_editor_render_overrides(core::AppConfig& cfg);
using coopa::input::Key;
using coopa::input::Mods;
/// uicoopa's Finder-style picker (Open / Save / folders), shared with the hub.
using FileDialog = coopa::ui::imm::FileDialog;

/** @brief State carried across a renderer restart (the Engine is rebuilt underneath). */
struct EditorState {
    std::optional<SceneDocument> scene;   ///< The open scene or object asset
    Shading shading = Shading::Solid;
    glm::vec3 cam_focus{0.0f};
    float cam_yaw = 35.0f, cam_pitch = 25.0f, cam_distance = 12.0f;
    std::optional<ConfigDocument> config;
};

class EditorApp {
    friend class WeatherPanel;
    friend class ViewportChromePanel;
    friend class UiCanvasPanel;
    friend class NodeGraphPanel;
    friend class TopbarPanel;
    friend class TimelinePanel;
    friend class TileModePanel;
    friend class TerrainPanel;
    friend class InstancePaintPanel;
    friend class SculptPanel;
    friend class PropertiesPanel;
    friend class PaintPanel;
    friend class MeshToolsPanel;
    friend class InstancesPanel;
    friend class AssetsPanel;
    friend class WeightsPanel;
    friend class WorldGeneratorPanel;
    friend class PreferencesPanel;
    friend class BuildPanel;
    friend class TileTerrainPanel;
    friend class ParticlePanel;
    friend class ThemeEditorPanel;
    friend class ProjectSettingsPanel;
    friend class StatusBarPanel;
    friend class OutlinerPanel;
    friend class CurvePenPanel;
public:
    /** @brief Asset panel orderings (ui/assets.h). */
    /** @brief An asset file's sort keys: last-modified (seconds) and size (bytes). */

    // =================================================================================
    // Construction
    // =================================================================================

    /**
     * @param engine  An Engine built with EngineOptions{.load_default_scene = false,
     *                .edit_mode = true, .escape_quits = false} and screen_ui_enabled.
     * @param scene   Scene to open; empty opens the config's default scene (or a new one).
     */
    EditorApp(core::Engine& engine, Project project, const fs::path& scene = {}, EditorState state = {});

    ~EditorApp();

    EditorApp(const EditorApp&) = delete;
    EditorApp& operator=(const EditorApp&) = delete;

    /** @brief Hands the editor's documents over for a renderer restart. */
    EditorState take_state();

    // =================================================================================
    // Queries (main loop, tests)
    // =================================================================================

    SceneDocument& document() { return doc_; }
    SceneSync& sync() { return sync_; }
    MeshDocument& mesh_document() { return mesh_; }
    MaterialDocument& material_document() { return material_; }
    ConfigDocument& config_document() { return config_; }
    Project& project() { return project_; }
    EditorCamera& camera() { return camera_; }
    Gizmo& gizmo() { return gizmo_; }
    /** @brief Everything under `px`, nearest first (tests; see pick_candidates_). */
    std::vector<ObjectId> pick_candidates_for_test(glm::vec2 px) { return pick_candidates_(px); }
    /** @brief World-space tail of each bone Pose mode draws for an OLD-style (SceneObject) joint `id`. */
    std::vector<glm::vec3> bone_tails_for(ObjectId id, float fallback_length = 0.5f) {
        return bone_tails_(id, fallback_length);
    }
    /**
     * @brief How `id`'s origin is drawn, and how big in metres.
     *
     * The object's own Transform keys when it sets them, else the nearest ancestor that does
     * -- so a rig takes its look from its root -- else the viewer-wide default below.
     */
    OriginStyle origin_style_for(ObjectId id) const { return origin_style_for_(id); }
    float origin_size_for(ObjectId id) const { return origin_size_for_(id); }
    /** @brief Writes `origin_style` / `origin_size` on every selected object; one undo step. */
    void set_selection_origin_style(std::optional<OriginStyle> style);
    void set_selection_origin_size(float metres);
    /**
     * @brief The viewer-wide default every object falls back to (Preferences > Viewport).
     *
     * Axes or Orb -- see editor_types.h's OriginStyle.
     */
    OriginStyle default_origin_style() const { return static_cast<OriginStyle>(std::clamp(origin_style_, 0, 1)); }
    float default_origin_size() const { return origin_size_; }
    /** @brief The Overlays popover's two glyph toggles (origins; camera and light symbols). */
    void set_show_origins(bool on) { show_origins_ = on; }
    bool show_origins() const { return show_origins_; }
    void set_show_glyphs(bool on) { show_glyphs_ = on; }
    /** @brief The Bones overlay: rigs' skeletons drawn outside Pose and Rig Edit mode. */
    void set_show_bones(bool on) { show_bones_ = on; }
    bool show_bones() const { return show_bones_; }
    bool show_glyphs() const { return show_glyphs_; }
    float grid_step() const { return grid_step_(); }
    /** @brief Tests: treat scrolls as trackpad gestures (or a wheel); queue a pinch. */
    void set_trackpad_for_test(std::optional<bool> trackpad) { trackpad_override_ = trackpad; }
    void pinch_for_test(double magnify) { pinch_override_ += magnify; }
    int grid_normal_axis() const { return grid_normal_axis_(); }
    /**
     * @brief Shows the scene / object document that is loaded (without reloading it) -- e.g.
     *        after a material was created and opened from it. Tests and internal flows.
     */
    void show_document_view();

    /** @brief What's open: its type decides the viewer and the Properties tabs. */
    AssetType active_asset_type() const { return active_type_; }
    const fs::path& active_asset_path() const { return active_path_; }
    Shading shading() const { return shading_; }
    bool playing() const { return play_scene_ != nullptr; }
    /** @brief The play scene is covered by the loading screen and not yet revealed/playable. */
    bool loading() const { return play_scene_ != nullptr && engine_.is_loading(); }
    /** @brief Selection outlines the viewport overlay drew last frame (tests / diagnostics). */
    int selection_outlines_drawn() const { return selection_outlines_drawn_; }
    /// @brief Scene Curves the overlay drew last frame. A curve is an overlay, so the Overlays
    ///        and Gizmos toggles take it down with the rest of them.
    int scene_curves_drawn() const { return scene_curves_drawn_; }
    /// @brief Boxes drawn last frame around a selected ProceduralGraph's baked output. 0 when
    ///        nothing baked is selected -- the signal that the highlight reached the geometry.
    int baked_outlines_drawn() const { return baked_outlines_drawn_; }
    /// @brief The viewport's Overlays button and Properties' Gizmos switch, for tests.
    void set_show_overlays(bool on) { show_overlays_ = on; }
    void set_show_gizmo(bool on) { show_gizmo_ = on; }
    /// @brief The Pen tool, for the viewport mode and its tests.
    CurvePenPanel& curve_pen() { return *curve_pen_panel_; }
    /// @brief Applies a component edit the way the inspector does (through apply_(), so the
    ///        object rebuilds). For tests, which cannot reach the private path.
    void apply_scene_change_for_test(ObjectId id, int index, Node comp) {
        apply_(doc_.set_component(id, index, std::move(comp), "Test Edit"));
    }
    /** @brief Collider wireframe lines drawn last frame (0 with the Colliders toggle off). */
    size_t collider_lines_drawn() const { return collider_lines_drawn_; }
    bool show_colliders() const { return show_colliders_; }
    void set_show_colliders(bool on) { show_colliders_ = on; }
    /** @brief The Colliders popover's choice: every collider (false) or the selection's (true). */
    void set_colliders_selected_only(bool selected_only) {
        collider_view_ = selected_only ? ColliderView::Selected : ColliderView::All;
    }
    /** @brief World > Weather > Preview's "Show Effects" (edit mode only; not saved). */
    void set_weather_preview_effects(bool show) { weather_preview_effects_ = show; }
    PropTab prop_tab() const { return prop_tab_; }
    void set_prop_tab(PropTab t) { prop_tab_ = t; }
    /** @brief The navigation gizmo's on-screen rect (canvas pixels), for tests. */
    imm::Box nav_gizmo_rect() const { return viewport_chrome_panel_->nav_gizmo_rect_(); }

    // --- themes (Edit > Theme) ---
    /** @brief Switches to the theme `editor/themes/<id>.yaml` and remembers it; false if it failed to load. */
    bool set_theme(const std::string& id);
    const std::string& theme_id() const { return theme_id_; }
    const imm::Theme& theme() const { return theme_; }
    const EditorTheme& editor_theme() const { return et_; }
    /** @brief Unity's Pause toggle / single Step for the running game. */
    void pause() { topbar_panel_->toggle_pause_(); }
    void step() { topbar_panel_->step_simulation_(); }
    /** @brief Where a named widget was last drawn ("asset_row:<rel>", "asset_delete", "asset_add",
     *         "asset_new:<item>"), for tests driving the UI with real input. */
    /** @brief Tests: forget every recorded rect, so the next frame's are the only ones. */
    void clear_test_rects() { test_rects_.clear(); }
    /** @brief Records where a named widget was drawn, so a test can click it. */
    void set_test_rect(const std::string& name, const imm::Box& b) { test_rects_[name] = b; }
    std::optional<imm::Box> test_rect(const std::string& name) const;
    void set_asset_tab(AssetType t) { asset_tab_ = t; }
    /** @brief Window-space rect of an object's Outliner eye toggle (if its row is visible). */
    std::optional<imm::Box> outliner_eye_rect(ObjectId id) const;
    bool paused() const { return play_scene_ && !play_scene_->is_simulating() && step_countdown_ == 0; }
    /** @brief True while a scene object's mesh is in edit mode (Tab). */
    bool edit_mode_active() const { return in_edit_mode_(); }
    bool modal_active() const { return modal_.active(); }
    /** @brief Proportional editing (Edit Mode, O): its settings. */
    ProportionalSettings& proportional() { return proportional_; }
    /** @brief O: proportional editing on / off. */
    void toggle_proportional();
    /** @brief Shift O: the next falloff curve. */
    void cycle_proportional_falloff();
    /** @brief Mesh > Mirror on the current Edit Mode selection (axis 0-2; world or mesh axes). */
    void mirror_mesh_selection(int axis, bool global) { mesh_tools_panel_->mirror_mesh_selection_(axis, global); }
    /** @brief H on these objects (editor-only hide). */
    void hide_objects(const std::vector<ObjectId>& ids) { hide_(ids); }
    // Prefab instances (ui/instances.h).
    /** @brief What a viewport click on `hit` selects: the whole instance first, then its part. */
    ObjectId click_target(ObjectId hit) const { return instances_panel_->click_target_(hit); }
    /** @brief `id`'s `type` component as the Components tab shows it (resolved in an instance). */
    Node shown_component(ObjectId id, const std::string& type) const;
    /** @brief A Components tab edit: saved in place, or in an instance as its smallest override. */
    void edit_component(ObjectId id, const Node& edited) { instances_panel_->edit_component_(id, edited, "Edit " + component_type(edited)); }
    void revert_override_field(ObjectId id, const std::string& type, const std::string& key);
    void apply_component_to_asset(ObjectId id, const std::string& type);
    void apply_all_to_asset(ObjectId id) { instances_panel_->apply_all_to_asset_(id); }
    void revert_all_overrides(ObjectId id) { instances_panel_->revert_all_overrides_(id); }
    bool has_overrides(ObjectId id) const { return instances_panel_->has_overrides_(id); }
    bool object_transform(ObjectId id, glm::vec3& p, glm::vec3& r, glm::vec3& s) const { return timeline_panel_->get_object_transform_(id, p, r, s); }
    /** @brief Object Mode's Shade Smooth / Shade Flat on the selected objects' meshes. */
    void shade_selected(bool smooth) { shade_selected_(smooth); }
    /** @brief Sculpt / Edit Mode: Catmull-Clark the whole edited mesh `levels` times (one undo step). */
    void subdivide_smooth(int levels) { if (edit_object_ || mesh_edit_view_()) mesh_tools_panel_->run_catmull_clark_(levels); }
    bool quit_requested() const { return quit_; }
    bool restart_requested() const { return restart_; }
    /** @brief Render > Rebuild Renderer: settings fixed at pipeline construction apply in place
     *         (ui/project_settings.h). Out-of-line: the panel is only forward-declared here. */
    void rebuild_renderer();
    /** @brief Edit > Project Settings, on `category` (ui/project_settings.h). */
    void open_project_settings(const std::string& category);

    // --- Build (ui/build.h) ---
    // Thin forwarders, defined out-of-line because the panel is only forward-declared here.
    // They are what lets a caller or a test reach a panel's behaviour through EditorApp without
    // ui/build.h on its include path.
    static std::string default_build_command();
    void build_refresh(const std::string& command = {});
    const Task& build_task() const;
    const std::vector<Diagnostic>& build_diagnostics() const;
    bool relaunch_requested() const;
    bool build_relaunch_offered() const;

    // --- Preferences (ui/preferences.h) ---
    /** @brief Sets one preference by key, as the Preferences window does. */
    bool set_preference(const std::string& key, const Node& value);

    bool animation_record() const;
    /** @brief One undoable edit to the open theme document (ui/theme_editor.h). */
    void edit_theme(const std::string& label, const std::function<void(Node&)>& fn,
                    const std::string& merge_key = {});

    coopa::maps::MapConfig& world_generator_config();
    void world_generator_generate();
    bool world_generator_open() const;
    int& world_generator_world_tiles();

    bool new_ui_asset(const std::string& name, const std::string& template_id = "blank");
    ObjectId place_ui_asset(const std::string& ui_rel, ObjectId parent = 0);
    /** @brief The UI workspace: the panel and placement editors (see `app/ui/ui_canvas.h`). */
    UiCanvasPanel& ui_workspace();
    /** @brief The node-graph workspace (ui/node_graph.h). */
    NodeGraphPanel& graph_workspace();
    bool save_theme();
    void set_ui_interact(bool on);
    ThemeDocument& theme_document();
    imm::Box ui_frame() const;
    bool ui_interacting() const;
    bool ui_mode() const;
    static std::vector<std::string> ui_templates();

    static bool convert_flat_tile_terrain(Node& comp);
    void set_terrain_mode(bool on);
    TerrainBrushSettings& terrain_brush();
    const UndoStack<TerrainPatch>& terrain_history() const;
    bool terrain_mode() const;
    void set_instance_paint_mode(bool on);
    InstanceBrushSettings& instance_brush();
    const UndoStack<InstancePatch>& instance_history() const;
    bool instance_paint_mode() const;
    /** @brief Writes every painter's records to its own `.instances` file. */
    void save_instances();
    /**
     * @brief Edits the painted painter's component node the way its inspector does.
     *
     * The same one-undo-step, override-aware, DEFERRED path the palette's widgets take -- which
     * matters because the rebuild it queues lands mid-frame, between the scene update and the
     * renderer's hand-off.
     */
    void edit_instance_component(const std::string& label, const std::function<void(Node&)>& fn,
                                 const std::string& merge = {});
    /** @brief How many painted instances the Select tool currently has. */
    std::size_t instance_selection_size() const;
    /** @brief Turns the selection about its own centre, as the Selection panel's Turn does. */
    void turn_instance_selection(float radians);
    /** @brief Deletes the selected instances (one undo step). */
    void delete_instance_selection();
    void tile_edit_selection(const std::string& label, const std::function<void(toy::world::TileCell&)>& edit);
    TileSelection& tile_selection();
    const std::vector<std::string>& tile_set_assets();

    SculptSettings& sculpt_settings();
    PaintSettings& vertex_paint_settings();
    PaintSettings& weight_paint_settings();
    PaintSettings& cloth_paint_settings();
    /** @brief Cloth Paint's active channel (a ClothChannel index) and its brush value. */
    int active_cloth_channel() const { return active_cloth_channel_; }
    void set_active_cloth_channel(int ch) { active_cloth_channel_ = ch & 3; }
    float& cloth_paint_value(int ch) { return cloth_paint_value_[ch & 3]; }

    void set_tile_mode(bool on);
    TileBrushSettings& tile_brush();
    const UndoStack<TilePatch>& tile_history() const;
    bool tile_mode() const;

    bool create_object_asset_from_selection();
    std::string duplicate_tile_set(const std::string& rel);
    MirrorSettings& edit_symmetry();
    std::string edited_mesh_shader();
    bool loop_cut_active() const;
    int loop_cut_cuts() const;

    void add_animation_event(float time, const std::string& name);
    void add_animator(ObjectId id);
    const ClipModel* animation_clip() const;
    std::vector<std::string> animation_clip_sharers();
    std::string animation_clip_state() const;
    std::string animation_instance_asset(ObjectId id) const;
    ObjectId animation_rig() const;
    bool animation_state_inherited(const std::string& name) const;
    std::vector<std::string> animation_state_names() const;
    std::vector<std::string> assets_listed();
    bool copy_engine_asset_to_project(AssetType t, const std::string& rel);
    void delete_animation_clip(bool keep_file);
    void delete_selected_animation_event();
    std::vector<std::string> engine_assets_listed(AssetType t);
    void insert_keyframes();
    void key_channel(ObjectId id, const std::string& property);
    bool keyed_now(ObjectId id, const std::string& property) const;
    std::vector<std::string> list_assets(AssetType t);
    void move_selected_animation_event(float to_time);
    void new_animation_clip(const std::string& name = "clip");
    void open_animation_clip(const std::string& state);
    void open_asset(AssetType t, const std::string& item);
    bool open_object_asset(const fs::path& path);
    ObjectId place_object_asset(const std::string& object_rel, std::optional<glm::vec3> at = std::nullopt);
    void rename_animation_clip(const std::string& to);
    void rename_selected_animation_event(const std::string& name);
    void select_all_keys();
    void select_all_bone_keys();
    void delete_selected_bone_keys();
    void set_selected_bone_key_interpolation(const std::string& ease);
    std::vector<float> bone_clip_key_times() const;
    void select_animation_event(int index);
    int selected_animation_event() const;
    void set_animation_record(bool on);
    void set_animation_time(float t);
    void set_asset_sort(AssetSort s, bool reverse = false);
    void set_asset_tag_filter(const std::vector<std::string>& tags, bool match_all = false);
    void set_asset_tags(AssetType t, const std::string& rel, const std::vector<std::string>& tags);
    void set_object_transform(ObjectId id, const glm::vec3& p, const glm::vec3& r, const glm::vec3& s);
    void set_selected_key_interpolation(const std::string& ease);
    void set_show_engine_assets(bool on);
    void set_timeline_rest_pose(bool on);
    bool show_engine_assets() const;
    void show_timeline();

    void open_preferences(const std::string& category = "Interface");

    bool bind_selection_to_rig(BindWeights kind);
    bool bind_targets(ObjectId& skin, ObjectId& rig);
    void close_world_generator();
    void open_world_generator(ObjectId id = 0);
    std::uint64_t world_generator_preview_serial() const;

    /** @brief Closes the Project Settings modal on its next draw (as its Close button does). */
    void close_project_settings() { close_project_settings_ = true; }
    /** @brief A project switch was requested: the main loop rebuilds everything for it. */
    const std::optional<fs::path>& switch_project_requested() const { return switch_project_; }
    const std::deque<std::pair<int, std::string>>& log() const { return log_; }
    /// @brief The embedded engine. Panels reach it through EditorContext, not directly.
    core::Engine& engine() { return engine_; }
    /// @brief Empties the console (the Console panel's Clear button).
    void clear_log() { log_.clear(); }
    imm::Box viewport_box() const { return viewport_box_; }
    coopa::ui::imm::Context& ui() { return canvas_->context(); }
    /** @brief The editor UI's own canvas (its DrawList, scale), for tests. */
    coopa::ui::CanvasComponent* editor_canvas() { return canvas_canvas_(); }

    /** @brief True if anything is unsaved (scene, mesh, material, config). */
    bool has_unsaved() const;

    /**
     * @brief The window asked to close: returns true if it may (nothing unsaved), else opens
     *        the unsaved-changes prompt and returns false.
     */
    bool request_close();

    // =================================================================================
    // Logging
    // =================================================================================

    void log_info(const std::string& s) { push_log_(0, s); }
    void log_warn(const std::string& s) { push_log_(1, s); }
    void log_error(const std::string& s) { push_log_(2, s); }

    // =================================================================================
    // Scene actions
    // =================================================================================

    void new_scene();

    bool open_scene(const fs::path& path);

    bool save_scene();

    bool save_scene_as(const fs::path& path);

    /** @brief Creates an object with a primitive mesh (saving the mesh asset if new). */
    ObjectId create_primitive(const std::string& primitive, ObjectId parent = 0);

    ObjectId create_empty(ObjectId parent = 0);

    /** @brief Creates an object carrying one component of `type` (lights, cameras, ...), named
     *         `name` in snake_case ("Point Light" -> point_light). */
    ObjectId create_with_component(const std::string& type, const std::string& name, ObjectId parent = 0);
    /**
     * @brief Add > Armature: a new object with a Rig, one root bone, and its own
     *        `assets/rigs/<name>.yaml` -- then drops straight into Rig Edit on it.
     *
     * This is the ONLY way a rig comes into being, which is what lets Edit mode require one
     * (rig_edit_target_of_): Blender's model, where you add an armature object and Tab into it
     * rather than conjuring a skeleton out of an arbitrary object.
     */
    ObjectId create_armature();

    /**
     * @brief Add > Character: a starter humanoid (mesh/character_base.h) as a rig object with a
     *        skinned body under it, each in a file of its own.
     *
     * The root carries the `Rig` and a `SkeletalAnimator`; its `body` child carries the
     * material on a `MeshRenderer` and the mesh on a `SkinnedMeshRenderer`. The body's size and
     * build stay adjustable in the Adjust Last Operation panel until the next edit.
     *
     * @param name What the character and its mesh, rig and clip files are named after; made
     *             unique against the scene and the project's files.
     * @return The root object, or 0 when the files could not be written.
     */
    ObjectId create_character(const std::string& name = "character");

    /** @brief The selection minus inherited children (they come from an object asset: not deleted, moved or copied here). */
    std::vector<ObjectId> own_selection_();

    void delete_selected();

    void duplicate_selected();

    /** @brief Which document Ctrl+Z acts on: what the user is looking at / pointing at. */
    enum class UndoTarget { Scene, Mesh, Material, Theme, Config, Clip, NodeGraph, RigEdit, Pose };
    UndoTarget undo_target_() const;

    void undo();
    void redo();

    /**
     * @brief Object Mode's Ctrl+Z: ONE timeline across the scene document and every mesh edited
     *        from its objects (the open one and the parked ones), newest step first -- so leaving
     *        Edit Mode does not strand its edits beyond undo. A mesh step undone here is applied
     *        to the live scene and saved, keeping the file in step (it was saved on leaving Edit
     *        Mode). Inside Edit/Sculpt Mode, Ctrl+Z stays on that mesh's own steps.
     */
    void scene_undo_();

    /** @brief scene_undo_()'s counterpart: re-applies the most recently undone step of that timeline. */
    void scene_redo_();

    /** @brief Makes `path`'s mesh history the open one (resuming it from the parked set). */
    bool activate_scene_mesh_(const fs::path& path);

    /**
     * @brief Object Mode's Shade Smooth / Shade Flat (Blender's): every face of each selected
     *        object's mesh. A mesh several selected objects share is changed once. Each mesh's
     *        change is a step in its own history, so Object Mode's Ctrl+Z undoes it.
     */
    void shade_selected_(bool smooth);

    /** @brief After an Object Mode undo/redo of a mesh step: save it and show it on every user. */
    void commit_scene_mesh_();

    // --- mesh histories ------------------------------------------------------------------

    /**
     * @brief Moves the open mesh document -- with its whole undo history -- aside, so switching
     *        to another mesh and back keeps it (load() would start a fresh history). A dirty
     *        document is saved first, as switching always did, so parked ones match their files.
     *        The most recent kMaxParkedMeshes are kept.
     */
    void park_mesh_doc_();

    /** @brief Opens `path` as the mesh document: its parked history if the file is unchanged, else a fresh load. */
    void switch_mesh_doc_(const fs::path& path);

    /** @brief Frames the selection (or everything) in the viewport. */
    void frame_selected();

    void frame_all();

    // --- play mode ---

    void play();

    void stop();

    /** @brief True while the running game owns the keyboard and mouse (see set_game_focus_). */
    bool game_focused() const { return game_focused_; }

    // --- shading / tabs ---

    void set_shading(Shading s);

    /**
     * @brief Switches what the viewer shows to asset type `t`: leaves mesh modes, swaps the
     *        camera between the scene view and the asset preview, and restores the shading
     *        this asset type last used.
     */
    void set_view_(AssetType t);

    // =================================================================================
    // Asset actions
    // =================================================================================

    bool open_mesh(const fs::path& path);

    void new_mesh(const std::string& primitive);

    bool save_mesh();

    bool open_material(const fs::path& path);

    /** @brief Creates materials/<name>.yaml (from `from` if given) and opens it. */
    bool create_material(const std::string& name, const Node& from = Node());

    bool save_material();

    // =================================================================================
    // Config actions
    // =================================================================================

    /** @brief Pushes the edited config's live-safe render values into the running renderer. */
    /**
     * @brief Overrides config.yaml's `section.key` for the open scene (null `value`: reverts to
     *        the project's setting) and applies it -- what editing a tinted settings row does.
     */
    void set_scene_setting(const std::string& section, const std::string& key, const Node* value);

    /**
     * @brief Applies the edited config.yaml (and the open scene's overrides on top) to the
     *        live renderer. The Engine does the layering -- see Engine::set_config_source().
     */
    void apply_config_live();

    /** @brief Re-reads the effective debug_view (config + overrides) the shading modes restore. */
    void refresh_config_debug_view_();

    bool save_config();

    /** @brief The edited config, for a renderer restart. */
    core::AppConfig config_for_restart() const { return core::AppConfig::from_node(config_.node); }

    PackageReport package(const fs::path& out_dir, bool keep_yaml = false);

    /** @brief Picks the document object under a canvas-pixel position (0 = nothing). */
    ObjectId pick_object(glm::vec2 px);

    /**
     * @brief Outlines a ProceduralGraph's baked subtree, so selecting the component highlights
     *        everything the graph made.
     *
     * Boxes, not mesh edges: the bake's output is a synthesized asset rather than a file, so
     * there is no CPU mesh to walk. `budget` caps the lines a graph with thousands of instances
     * can cost in one frame.
     */
    void draw_baked_outline_(imm::Context& ctx, const ViewProj& vp,
                             const coopa::scene::SceneObject& obj, const glm::vec4& col,
                             std::size_t& budget) const;

    /**
     * @brief Ray vs a ProceduralGraph's baked subtree, narrowing `nearest`.
     *
     * Boxes rather than triangles: the output is typically hundreds of instances, and the click
     * only has to decide which OBJECT was meant.
     */
    void baked_subtree_hit_(const coopa::scene::SceneObject& obj, const glm::vec3& o,
                            const glm::vec3& d, float& nearest) const;

private:
    // =================================================================================
    // Small helpers
    // =================================================================================

    void push_log_(int level, const std::string& s);

    /**
     * @brief A free asset name for a new file in assets/<dir>: `base` in snake_case, then
     *        base_01, base_02... Free means no asset of the same TYPE has the name, in any tag
     *        folder -- references find assets by type and name (coopa::asset::AssetIndex).
     */
    std::string unique_asset_name_(const std::string& dir, const std::string& raw_base);

    static void set_object_position_(Node& obj, const glm::vec3& p);

    /** @brief Where new objects appear: the camera focus, snapped to the grid, on the ground. */
    glm::vec3 spawn_point_() const { return cursor3d_; }

    InspectorEnv inspector_env_();

    // =================================================================================
    // Document -> live scene
    // =================================================================================

    void rebuild_scene_();

    void queue_rebuild_();

    /** @brief Applies a document change to the live scene (deferred to a safe point). */
    void apply_(Change c);

    void after_structure_change_(ObjectId select);

    /** @brief Makes the scene the current tab wants the engine's active scene. */
    void ensure_active_scene_();

    // =================================================================================
    // Asset preview scene
    // =================================================================================

    coopa::gfx::engine::components::MeshRenderer* preview_renderer_();

    /** @brief Uploads `m` as the preview object's mesh (a runtime asset, no file). */
    void upload_preview_mesh_(const EditMesh& m, const std::string& id);

    void refresh_material_preview_();

    // =================================================================================
    // Frame hooks
    // =================================================================================

    void post_late_update_(float dt);

    /** @brief Scales the UI to the display's points (2x framebuffer pixels on Retina). */
    void sync_ui_scale_();

    /** @brief Places the scene image in viewport_box_ (framebuffer pixels). */
    void sync_display_region_();

    void pre_render_(float dt);

    /// What the viewport header's Colliders toggle draws (see push_collider_lines_()).
    enum class ColliderView { All, Selected };

    /**
     * @brief Physics collider wireframes, Unity-style: every Box/Sphere/Capsule/Mesh collider
     *        component of the viewed scene (the play scene while playing), or only those of the
     *        selection and its children (ColliderView::Selected). Drawn from the components and
     *        their transforms -- the shape PhysicsSystem builds from them (make_shape() at the
     *        object's world pose and scale) -- so it works with or without a simulation running.
     *        X-ray lines (always on top): green solid colliders, yellow triggers.
     */
    void push_collider_lines_();

    /**
     * @brief The live object a document object shows as in the viewed scene: its synced object
     *        while editing; while playing, the object at the same place in the play scene (found
     *        by its index path from the root, each step checked by name -- the play scene is
     *        loaded from the document, so the authored hierarchy matches; null if it doesn't).
     */
    coopa::scene::SceneObject* viewed_live_object_(ObjectId id) const;

    /**
     * @brief The emission shape of every selected ParticleSystem, as X-ray lines -- Unity's cone
     *        gizmo: a cone's base and spread, a sphere's three great circles, a box, a circle, an
     *        edge. A mesh emitter needs none (its mesh is the shape); every system also shows the
     *        bounds of its live particles, dimmer.
     */
    void push_particle_gizmos_();

    /**
     * @brief Keeps the open scene's screen-space UI (a HUD) inside the viewer rather than
     *        across the whole editor window: in the scene view it covers the rendered image
     *        (and reacts only while the running game has focus); the UI designer places it in
     *        its preview frame (see ui_canvas.h).
     */
    void update_scene_ui_placement_();

    coopa::ui::CanvasComponent* canvas_canvas_();

    /** @brief The picker's toyengine bits: the project (and its assets/) as Favorites, toyengine's
     *         YAML / caml documents named as such, and this session's folders under Recent. */
    void setup_file_dialog_();

    /**
     * @brief Loads a theme by id and applies it to the UI (Style, font, editor colours). On
     *        failure the current look stays and the error goes to the console.
     */
    bool load_theme_(const std::string& id);

    /** @brief Newest modification time across the themes folder (a base theme may change too). */
    static fs::file_time_type themes_stamp_();

    /** @brief Hot reload: re-applies the active theme when any theme file changes on disk. */
    void poll_theme_(float dt);

    /**
     * @brief Scroll and pinch over the viewport, as Blender reads them.
     *   Wheel:     zoom; Shift pans vertically, Ctrl horizontally; sideways (tilt) orbits.
     *              Deltas are used as-is, so macOS smooth scrolling zooms smoothly.
     *   Trackpad:  two-finger swipe orbits (both ways, so the view can tilt up / down),
     *              Shift+swipe pans, Ctrl+swipe zooms, pinch zooms; the momentum coast
     *              after the fingers lift is ignored, so the view stops with them.
     */
    void scroll_navigate_(const imm::FrameInput& in, double pinch, bool shift, bool ctrl);

    /** @brief X-Ray is on and the shading has surfaces to see through (Blender: not in Rendered). */
    bool xray_surfaces_() const;

    /**
     * @brief The grid's current spacing: the smallest 1 / 5 x 10^k (down to 1 mm) keeping lines
     *        ~25+ px apart at the camera's zoom. Ctrl / Snap moves in these units, so -- as in
     *        Blender -- zooming in gives a finer grid and finer snapping.
     */
    float grid_step_() const;

    /** @brief The world axis (0 X, 1 Y, 2 Z) the grid is drawn perpendicular to: the view axis in
     *         an axis-aligned view (numpad 1 / 3: the XZ / YZ planes, as Blender), else Z (floor). */
    int grid_normal_axis_() const;

    /**
     * @brief The grid, as 3D lines in the scene's line pass -- occluded by geometry, as Blender's
     *        is. The floor (Z = 0) normally; looking straight down X or Y, the plane facing the
     *        view instead (through the origin in perspective; in ortho, behind the scene, as
     *        Blender's backdrop grid). Faint, adaptive spacing (grid_step_()), fading out with
     *        distance from the focus point; the axes through the origin tinted.
     */
    void push_grid_lines_();

    void apply_shading_();

public:
    /** @brief The Viewport Shading popover's "Ambient Occlusion" option (saved in prefs). */
    void set_viewport_ao(bool on);
    bool viewport_ao() const { return viewport_ao_; }

    /** @brief View > Stats Overlay: the engine's debug HUD in the viewport, off <-> full (F3
     *         in the viewport steps through fps as well). */
    void toggle_stats_overlay();

    /** @brief Local-space bounds of the geometry an object's outline is drawn from (see
     *        mesh_for_object_()); false for an object with no mesh. */
    bool outline_bounds(ObjectId id, glm::vec3& lo, glm::vec3& hi);

private:

    // =================================================================================
    // Viewport math
    // =================================================================================

    std::optional<ViewProj> view_proj_();

    struct CachedMesh {
        EditMesh mesh;
        std::vector<Edge> edges;
        glm::vec3 lo{0.0f}, hi{0.0f};
    };

    /**
     * @brief CPU geometry for an object's mesh (cached by resolved path) -- what selection
     *        outlines, wireframe/X-ray overlays and bounds draw. When that file is the one open in
     *        the mesh editor, this is the OPEN (possibly unsaved) mesh, not the file on disk: the
     *        scene already shows the edit (push_mesh_to_scene_()), so outlines read from disk would
     *        snap back to the saved shape the moment Edit Mode is left. push_mesh_to_scene_()
     *        clears the cache on every edit, so the copy here stays current.
     */
    const CachedMesh* mesh_for_object_(const Node& obj);

    bool object_bounds_(ObjectId id, glm::vec3& lo, glm::vec3& hi, bool meshes_only = false);

    // =================================================================================
    // The window layout and the chrome helpers panels share (ui/layout.inl). The panels
    // themselves are classes -- see editor/app/README.md and ui/*.h.
    // =================================================================================

#include "ui/layout.inl"

    // --- helpers shared by the panels ---

    void extract_material_(ObjectId id, const Node& comp);

    void add_mesh_to_scene_(const std::string& item, std::optional<glm::vec3> at = std::nullopt);

    void assign_material_(const std::string& item, ObjectId only = 0);

    void draw_mesh_tools_(imm::Context& ctx);

    void extrude_();

    void draw_material_editor_(imm::Context& ctx);

    /**
     * @brief True while the settings UI edits the open scene's overrides (the Properties
     *        Render / World / Scene tabs with a scene open) rather than config.yaml (the
     *        Project Settings modal, ui/project_settings.h, sets project_settings_mode_).
     */
    bool scene_settings_layer_() const {
        return !project_settings_mode_ && active_type_ == AssetType::Scene && !doc_.is_object_asset();
    }

    /**
     * @brief True if `f` (a key of config.yaml's `section`) is edited as a scene override: render
     *        and physics keys in the scene layer. Keys fixed at pipeline construction count --
     *        the engine rebuilds the renderer for them (Engine::apply_scene_settings_()); only
     *        project_only keys (baked in at engine start-up) and other sections stay project-wide.
     */
    bool scene_overridable_(const std::string& section, const FieldDesc& f) const {
        return (section == "render" || section == "physics") && !f.project_only && scene_settings_layer_();
    }

    /** @brief A setting's value as short text ("On", "0.5", "high"; `fallback` when unset). */
    static std::string setting_text_(const Node* n, const std::string& fallback = "default");

    /** @brief A scalar / vector setting value as numbers (bool 0/1; [a, b, c] or {x, y, z} / {r, g, b}); empty if not numeric. */
    static std::vector<double> setting_numbers_(const Node& n);

    /**
     * @brief True if `value` is what the project already uses for `f`: config.yaml's explicit
     *        value, else the schema default. A tier-driven key without an explicit value has no
     *        fixed project value, so it never matches (its override is kept).
     */
    static bool equals_project_value_(const FieldDesc& f, const Node& section, const Node& value);

    /** @brief How many of a settings group's keys (its switch and rows) the open scene overrides. */
    int group_override_count_(const SettingsGroup& g, const std::string& section) const;

    /**
     * @brief One settings row, over two layers: config.yaml (the project's value) and, where
     *        scene_overridable_(), the open scene's `scene.settings` override.
     *
     * A row showing the project's value looks as it always has. Editing it in a scene writes an
     * override instead, and an overridden row gets the theme's setting_override hue and edge
     * marker. Right-click: Revert to Project Setting (drop the override), Apply to Project
     * Settings (move it into config.yaml), or Reset to Default (drop config.yaml's key so the
     * preset / engine default applies). Rows that can't be overridden edit config.yaml directly.
     */
    void draw_setting_row_(imm::Context& ctx, const FieldDesc& f, Node& section, const InspectorEnv& env, const std::string& section_name);

    /**
     * @brief A settings row's right-click menu over `row`: Revert to Project Setting, Apply to
     *        Project Settings (scene layer), Reset to Default (config.yaml). Shared by rows and
     *        group header switches.
     */
    void setting_context_menu_(imm::Context& ctx, const imm::Box& row, const FieldDesc& f, Node& section, const std::string& section_name);

    /** @brief Records a config.yaml edit of `section_name.f.key` and applies it live. */
    void commit_setting_(const Node& before, const std::string& section_name, const FieldDesc& f, bool merging);

    // =================================================================================
    // UI: viewport (shared by the Scene and Asset tabs)
    // =================================================================================

    // =================================================================================
    // Viewport: Blender-style interaction
    //
    //   Navigation  MMB orbit, Shift+MMB pan, Ctrl+MMB / wheel zoom; Alt+LMB emulates MMB;
    //               Shift+wheel / Ctrl+wheel pan, horizontal scroll orbits; trackpad: swipe
    //               orbits, Shift+swipe pans, Ctrl+swipe / pinch zoom (scroll_navigate_)
    //   Views       numpad 1/3/7 (+Ctrl opposite), 5 ortho, 0 camera, 2/4/6/8 orbit,
    //               +/- zoom, numpad . / . / F frame selected (F: Object Mode), Home frame all,
    //               ` view menu
    //   Select      LMB click, Shift+LMB toggle, drag box (Shift add, Ctrl subtract),
    //               A all, Alt+A none, Ctrl+I invert
    //   Operators   G/R/S modal transform (X/Y/Z, Shift+axis, typed values, Ctrl snap),
    //               Shift+D duplicate, X/Del delete, Shift+A add, H/Alt+H/Shift+H hide,
    //               Ctrl+P / Alt+P parent, Alt+G/R/S clear, Tab edit mode, Z shading,
    //               Shift+S snap, Shift+RMB 3D cursor, RMB context menu, N/T panels,
    //               Ctrl+Space maximize
    //   Edit mode   1/2/3 vertex/edge/face, E extrude, I inset, Ctrl+B bevel, F fill,
    //               M merge, X delete, L/Ctrl+L linked, Shift+D duplicate, U UVs,
    //               Alt+N normals
    // =================================================================================

    enum class Tool { Select = 0, Move, Rotate, Scale, Cursor };
    /** @brief Blender's transform orientations (header dropdown); Normal applies in edit mode. */
    enum class Orientation { Global = 0, Local, Normal };

    /** @brief Editing a mesh: a scene/object's MeshRenderer (edit_object_) or a mesh asset. */
    bool mesh_mode_target_() const { return (!asset_view_() && edit_object_ != 0) || active_type_ == AssetType::Mesh; }
    bool in_edit_mode_() const { return mesh_mode_target_() && mode_ == InteractionMode::Edit; }
    bool in_sculpt_mode_() const { return mesh_mode_target_() && mode_ == InteractionMode::Sculpt; }
    /** @brief Posing a rig by hand: with an OLD-style (Animator) rig, its joints draw as bones
     *         and transforms edit the pose; with a toy::rig::Rig, its bones draw and pick
     *         directly by index -- see rig_pose_mode_(). */
    bool in_pose_mode_() const { return pose_rig_ != 0; }
    /** @brief The toy::rig::Rig component on the current pose_rig_, or null (Pose mode is off,
     *         or pose_rig_'s object is the OLD Animator-joint style instead). */
    toy::rig::Rig* pose_rig_component_() const;
    /** @brief Pose mode is active on a toy::rig::Rig character: bones are addressed by
     *         index (pose_bones_selected_), not by ObjectId. */
    bool rig_pose_mode_() const { return pose_rig_component_() != nullptr; }
    /** @brief The id Pose Mode should target for `id`: the nearest Animator ancestor
     *         (timeline_panel_'s rig_of_(), unchanged), or -- when there is none -- the nearest
     *         ancestor carrying a toy::rig::Rig. Kept separate from rig_of_() itself so that
     *         function's many Animator-specific Timeline callers are untouched. */
    ObjectId pose_target_of_(ObjectId id) const;
    /**
     * @brief The id Rig Edit should target for `id`: the nearest ancestor (or `id` itself)
     *        carrying a toy::rig::Rig, else 0.
     *
     * Rig-ONLY, with no Animator fallback, unlike pose_target_of_(): Rig Edit edits a RigAsset's
     * rest skeleton, and an Animator-style rig has no such asset to edit -- its "bones" are
     * ordinary SceneObjects. 0 is what makes entering the mode refuse, which is why a rigless
     * object gets Add > Armature instead (see create_armature()).
     */
    ObjectId rig_edit_target_of_(ObjectId id) const;

    /** @brief The edited mesh's object-to-world matrix (identity in the Asset tab). */
    glm::mat4 mesh_world_();

    void draw_viewport_(imm::Context& ctx, const imm::Box& area, bool mesh_edit);

    /** @brief Where a ray through `px` meets the ground plane (z = 0), or the 3D cursor. */
    glm::vec3 ground_point_(glm::vec2 px);

    /** @brief The first surface under `px` (objects' meshes), else the ground plane. */
    glm::vec3 surface_point_(glm::vec2 px);

    void handle_viewport_input_(imm::Context& ctx, bool mesh_edit);

    /** @brief Keys that act while the mouse is over the viewport (Blender's 3D View keymap). */
    void viewport_keymap_(imm::Context& ctx, const ViewProj& vp, bool mesh_edit, bool can_edit);

    /** @brief Blender's context-sensitive popups, declared every frame (opened by the keymap). */
    void draw_viewport_popups_(imm::Context& ctx, bool mesh_edit);

    glm::vec2 ctx_popup_origin_(glm::vec2 fallback) const { return fallback; }

    // --- modal operators ---

    void start_modal_(ModalKind kind, const ViewProj& vp, glm::vec2 mouse, bool mesh, std::optional<glm::vec3> axis = std::nullopt);

    /** @brief Is proportional editing driving the running mesh move / rotate / scale? */
    bool proportional_live_() const;

    /** @brief The proportional circle: the radius on screen, around the selection's current centre. */
    void draw_proportional_circle_(imm::Context& ctx, const ViewProj& vp, const glm::vec3& centre);

    void run_modal_(imm::Context& ctx, const ViewProj& vp, bool ctrl, bool shift);

    void apply_modal_(ModalKind kind, const ModalTransform::Result& r);

    void extrude_interactive_(const ViewProj& vp, glm::vec2 m);

    void invert_mesh_selection_();

    // --- rig pose mode (toy::rig::Rig bones) ---
    //
    // Additive alongside the modal operators above: a toy::rig::Rig's bones are not
    // SceneObjects, so they need their own selection set, picking and modal-transform
    // plumbing instead of doc_'s / modal_'s.

    /** @brief The closest bone of the current pose_rig_component_() to `px`, or -1. */
    int pick_bone_(glm::vec2 px);
    /** @brief The bone of `rig` under window pixel `px` at its current pose, or -1. */
    int pick_bone_of_(toy::rig::Rig& rig, glm::vec2 px);
    /** @brief A click in Pose mode on a toy::rig::Rig: picks a bone into pose_bones_selected_. */
    void rig_pose_click_select_(glm::vec2 px, bool shift);
    /** @brief A box-drag in Pose mode: every bone whose head projects inside the box. */
    void rig_pose_box_select_(glm::vec2 a, glm::vec2 b, bool additive, bool subtract);
    /** @brief G/R/S/Alt+G/R/S/A/Alt+A/Ctrl+C/Ctrl+V/Ctrl+M for the selected bones -- the
     *         bone-mode sibling of the Object Mode keys in viewport_keymap_(). */
    void rig_pose_keymap_(imm::Context& ctx, const ViewProj& vp, glm::vec2 m);
    void start_bone_modal_(ModalKind kind, const ViewProj& vp, glm::vec2 mouse);
    void run_bone_modal_(imm::Context& ctx, const ViewProj& vp, bool ctrl, bool shift);
    void apply_bone_modal_(ModalKind kind, const ModalTransform::Result& r);
    void begin_bone_transform_();
    /** @brief Clear Location/Rotation/Scale (Alt+G/R/S): the selected bones back to rest. */
    void clear_bone_transform_(int what);
    /** @brief Ctrl+C: snapshots the selected bones' pose channels into bone_pose_clipboard_. */
    void copy_bone_pose_();
    /** @brief Ctrl+V: pastes bone_pose_clipboard_ onto the rig, by bone name. */
    void paste_bone_pose_();
    /** @brief Ctrl+M: mirrors each selected `_l`/`_r`-named bone's pose onto its counterpart. */
    void mirror_selected_bones_pose_();
    /** @brief The sibling SkeletalAnimator's `states:` node, merged through an inherited
     *         component like rig_pose_open_clip_ reads it, or null if pose_rig_ has none. */
    const Node* rig_pose_states_node_() const;
    /** @brief The sibling SkeletalAnimator's state names, as the Timeline's bone clip dropdown lists them. */
    std::vector<std::string> rig_pose_states_() const;
    /** @brief Opens `state`'s clip file (from the sibling SkeletalAnimator's `states:`) as
     *         rig_pose_clip_, the target "I" keys into. Empty/missing on any failure. */
    void rig_pose_open_clip_(const std::string& state);
    /** @brief I: keys every selected bone's CURRENT location/rotation/scale into
     *         rig_pose_clip_ at anim_time_, opening the sibling SkeletalAnimator's current (or
     *         first) state's clip first if none is open yet, and saves the file immediately --
     *         there is no Timeline save button for this model yet (see bone_clip_model.h). */
    void rig_pose_insert_keys_();
    /**
     * @brief Makes a new, empty skeletal clip for the posed rig and opens it for keying.
     *
     * Adds a `SkeletalAnimator` to the rig object when it has none, appends a state named after
     * the first free "clip", "clip_1"..., and writes its file under
     * `animations/<rig object>/`.
     *
     * @return The new state's name, or empty when the rig lives in a prefab instance (its
     *         SkeletalAnimator is the asset's to edit) or the file could not be written.
     */
    std::string rig_pose_new_clip_();

    // --- Pose Mode undo ---
    //
    // One timeline for everything Pose Mode edits on a toy::rig::Rig: the bones' pose and the
    // bone clip being keyed. A step holds both, so undoing an inserted key also puts the pose
    // back to what it was when the key went in.

    /** @brief The posed rig's pose channels and the open bone clip, as one undoable state. */
    struct PoseSnapshot {
        std::vector<toy::rig::Rig::PoseChannel> pose;
        BoneClipModel clip;
        bool has_clip = false;   ///< A bone clip was open; `clip` is its model.
    };
    struct PoseUndoStep {
        std::string label;
        std::string merge_key;
        PoseSnapshot before;
        PoseSnapshot after;
    };
    /** @brief Pushes one Pose Mode undo step when it goes out of scope: declare it at the top
     *         of an operation, and whatever the operation changed becomes the step. */
    struct PoseUndoScope {
        EditorApp& app;
        std::string label;
        PoseSnapshot before;
        std::string merge_key;
        ~PoseUndoScope() { app.pose_push_undo_(label, std::move(before), merge_key); }
    };
    PoseSnapshot pose_snapshot_() const;
    void pose_restore_(const PoseSnapshot& s);
    /**
     * @brief Records `before` -> the current state as one step, unless nothing changed.
     * @param merge_key Not empty: folds into the previous step when it carries the same label
     *                  and key and no merge has been ended since (a drag is one step).
     */
    void pose_push_undo_(const std::string& label, PoseSnapshot before, const std::string& merge_key = {});
    /** @brief Ends the running merge, so the next step starts a new one (mouse released). */
    void pose_undo_end_merge_() { pose_undo_merging_ = false; }
    void pose_undo_(bool redo);

    // --- rig edit mode (authoring a RigModel's rest skeleton) ---
    //
    // This is what EDIT MODE means on a rigged object, the way Edit means vertices on a mesh:
    // it edits REST head/tail/roll/parent/connected on a RigDocument, where Pose mode edits
    // POSE deltas on a live toy::rig::Rig. Selection follows Blender's edit-armature model --
    // head, tail and body independently selectable, with an active bone (rig_selection.h).

    /** @brief Enters RigEdit mode on the rig at or above `id`, loading its Rig component's asset.
     * @return False when there is no Rig to edit -- Add > Armature is what creates one. */
    bool enter_rig_edit_mode_(ObjectId id);
    /** @brief Leaves RigEdit mode, saving first if dirty. */
    void exit_rig_edit_mode_();
    bool rig_edit_mode_() const { return rig_edit_object_ != 0; }

    /** @brief rig_edit_object_'s world matrix -- RigModel's head/tail are in ITS rig space,
     *         exactly as a toy::rig::Rig's bones are in its owner's. Identity if the object
     *         no longer resolves live (e.g. undo removed it out from under RigEdit mode). */
    glm::mat4 rig_edit_owner_world_() const;
    /** @brief The ACTIVE bone if it is still in range, else -1 -- what every single-bone operator
     *         (rename, reparent, roll, extrude-from) targets, as in Blender. */
    int rig_edit_active_bone_() const {
        const int a = rig_edit_sel_.active;
        return (a >= 0 && static_cast<std::size_t>(a) < rig_edit_.model.bones.size()) ? a : -1;
    }
    /** @brief Every bone as a world-space segment, for picking, box select and drawing alike. */
    std::vector<toy::editor::rig_pick::BoneSegment> rig_edit_segments_() const;
    /** @brief The closest bone body OR endpoint to `px` (endpoints win within a tighter radius). */
    toy::editor::rig_pick::BonePickResult rig_edit_pick_(const ViewProj& vp, glm::vec2 px) const;
    void rig_edit_click_select_(const ViewProj& vp, glm::vec2 px, bool shift);
    void rig_edit_box_select_(const ViewProj& vp, glm::vec2 a, glm::vec2 b, bool additive, bool subtract);
    /** @brief G (move the selected endpoint, or the whole bone if none is specifically picked) /
     *         E (extrude a new child from the selected bone's tail) / X, Delete (delete the
     *         selected bone) / Ctrl+C... no: see the .cpp for the exact key list. */
    void rig_edit_keymap_(imm::Context& ctx, const ViewProj& vp, glm::vec2 m);
    void start_rig_edit_modal_(ModalKind kind, const ViewProj& vp, glm::vec2 mouse);
    void run_rig_edit_modal_(imm::Context& ctx, const ViewProj& vp, bool ctrl, bool shift);
    void apply_rig_edit_modal_(ModalKind kind, const ModalTransform::Result& r);
    /** @brief Adds a disconnected root bone near the 3D cursor (no bone selected) or extrudes a
     *         connected child from the selected bone's tail (A/E keys). */
    void rig_edit_add_or_extrude_(bool extrude);
    /** @brief X / Delete: removes every FULLY selected bone (children reparent, Blender's rule). */
    void rig_edit_delete_selected_();
    void rig_edit_duplicate_selected_();                 ///< Shift+D
    void rig_edit_parent_to_active_();                   ///< Ctrl+P
    void rig_edit_clear_parent_();                       ///< Alt+P
    void rig_edit_fill_();                               ///< F: a bone spanning two selected endpoints
    void rig_edit_merge_();                              ///< Alt+M: collapse a connected selected run
    void rig_edit_subdivide_(int cuts);
    /** @brief Ctrl+N: 0 = +Z up, 1 = -Z, 2 = +X, 3 = to the 3D cursor, 4 = to the active bone. */
    void rig_edit_recalc_roll_(int mode);
    void rig_edit_align_to_active_();                    ///< Ctrl+Alt+A (roll only -- see rig_edit_ops.h)
    /** @brief Symmetrize from the +X side (`from_positive`) or the -X side, naming unsided
     *         off-centre bones by the side they stand on first so they take part. */
    void rig_edit_symmetrize_(bool from_positive = true);
    /** @brief Shift+E: extrudes each selected tail and its mirror image, and turns X-Axis
     *         Mirror on so the grab that follows moves both sides. */
    void rig_edit_extrude_mirrored_();
    /** @brief Auto-Name Left/Right on the selected bones, repointing what addresses them. */
    void rig_edit_auto_name_sides_();
    /** @brief Flip Names on the selected bones, repointing what addresses them. */
    void rig_edit_flip_names_();
    /** @brief Repoints everything that addresses bone `from` of the open rig to `to`: clips,
     *         IK, attachments, ragdolls, and the vertex groups of the meshes skinned to it.
     *  @return How many files changed. */
    int rig_edit_repoint_bone_(const std::string& from, const std::string& to);
    /** @brief The 3D cursor in RIG space, for the operators that aim at a point. */
    glm::vec3 rig_edit_cursor_rig_() const;
    /** @brief Mirrors the just-transformed bones onto their `_l`/`_r` partners, inside the SAME
     *         undo entry, when X-Axis Mirror is on. A no-op otherwise. */
    void rig_edit_apply_x_mirror_(RigModel& m);
    void rig_edit_set_roll_(float degrees);
    /** @brief Renames the selected bone and repoints every referrer this project can find --
     *         see rig_referrers.h. No-op (logs why) if the name is empty or already taken. */
    void rig_edit_rename_selected_(const std::string& to);
    /** @brief Reparents the selected bone under `new_parent` (-1 for root); -2 means "no change"
     *         (RigModel::reparent_bone's own -1-for-root is a real value, so a UI combo box needs
     *         a distinct "nothing picked yet" sentinel). */
    void rig_edit_reparent_selected_(int new_parent);
    void rig_edit_set_connected_(bool on);
    /**
     * @brief One undoable edit of rig_edit_.model -- the RigModel sibling of anim_clip_edit_.
     *
     * Edits sharing `merge_key` while the mouse stays down (every frame of one modal drag) are
     * ONE undo step, closed by rig_edit_frame_()'s end_merge() on mouse-up. Without a key each
     * frame of a drag would be its own entry, so Ctrl+Z would rewind a drag pixel by pixel.
     */
    void rig_edit_model_edit_(const std::string& label, const std::function<void(RigModel&)>& fn,
                              const std::string& merge_key = {});
    /** @brief Clamps the bone selection back inside the model -- after an undo/redo (or any op)
     *         changed the bone COUNT, indices held here can point past the end. */
    void rig_edit_validate_selection_();
    /** @brief Per frame: flushes a dirty rig_edit_ to disk (creating its file and, the FIRST
     *         time, a Rig component on rig_edit_object_, if it has none) and ends any open merge. */
    void rig_edit_frame_(float dt);
    void rig_edit_save_();

    // --- object operations ---

    std::vector<ObjectId> visible_ids_() const;

    void hide_(const std::vector<ObjectId>& ids);
    void unhide_all_();
    void apply_hidden_();

    /** @brief World matrix of an object (live), or identity. */
    glm::mat4 world_of_(ObjectId id);

    /** @brief Splits a matrix into the Transform's (position, Euler degrees, scale). */
    static void decompose_(const glm::mat4& m, glm::vec3& pos, glm::vec3& rot, glm::vec3& scl);

    /** @brief Writes `id`'s transform so that it ends up at world matrix `world` under `parent`. */
    void set_world_transform_(ObjectId id, const glm::mat4& world, const glm::mat4& parent_world, const std::string& label);

    void parent_selection_to_active_();

    void clear_parent_keep_transform_();

    void clear_transform_(int what);

    void selection_to_cursor_();

    /** @brief Numpad 0: matches the editor view to the scene's main camera. */
    void view_through_scene_camera_();

    /** @brief Ctrl+Alt+Numpad 0: moves the scene camera to the current view. */
    void align_scene_camera_to_view_();

    // --- edit mode in the scene ---

    /** @brief Tab: Object <-> Edit Mode on the active mesh (from Sculpt Mode: back to Object). */
    void toggle_edit_mode_();

    /**
     * @brief The mesh key an object's geometry comes from: its MeshRenderer's `mesh_path`, or --
     *        when that is empty -- its WaterBody's. A water body's MeshRenderer names no mesh on
     *        purpose: toy::water::WaterSystem bakes the WaterBody's mesh and publishes it there at
     *        runtime, so for editing (and outlines, bounds) the WaterBody's key is the real one.
     */
    static std::string object_mesh_key_(const Node& obj);

    /** @brief A mesh key's file, resolved like the engine does (scene folder, then asset roots). */
    fs::path resolve_mesh_key_(const std::string& key);

    /**
     * @brief A WaterBody with no `mesh_path` draws a procedural grid (`size` x `resolution`). To edit
     *        it, write that exact grid out as a mesh file -- next to the scene, in its meshes/
     *        folder -- and point the WaterBody at it (one undo step). Returns the new key, or empty.
     */
    std::string water_grid_to_mesh_(ObjectId id, int water_ci);

    /** @brief The active object's mesh file, or empty (logging why). */
    fs::path active_mesh_path_(ObjectId id);

    /**
     * @brief Enters Edit or Sculpt Mode on the active mesh object -- the one way in. Switching
     *        between the two on the same object keeps the isolation and view.
     */
    bool enter_mesh_mode_(InteractionMode mode);

    /** @brief Back to Object Mode -- the one way out (restores isolation and view). */
    void exit_mesh_mode_();

    // --- Pose mode (animating a rig) ---------------------------------------------------

    /**
     * @brief Poses `rig`'s joints by hand instead of letting the open clip drive them.
     *
     * The rig starts from the clip's pose at the playhead (or its rest pose with no clip
     * open), its joints draw as bones, and a transform edits the live pose rather than the
     * document. Keys are written by I, or by every edit with Auto-Key on.
     *
     * @return False if `rig` is 0 -- Pose mode needs a rig to pose.
     */
    bool enter_pose_mode_(ObjectId rig);
    /** @brief Leaves Pose mode, putting the document's rest pose back on the rig. */
    void exit_pose_mode_();

    // --- Local-View-style isolation while editing a mesh ---

    /** @brief Does this object draw geometry (and is not a light / probe that lights the mesh)? */
    static bool isolate_candidate_(const Node& obj);

    /** @brief Hides every other renderable object (lights stay) and frames the mesh. */
    void isolate_(ObjectId keep);

    /** @brief Undoes isolate_(): objects come back (unless the user hid them) and the view returns. */
    void unisolate_();

public:
    /** @brief The viewport header's "Isolate in Edit Mode" toggle (saved in prefs). */
    void set_isolate_in_edit(bool on);
    bool isolate_in_edit() const { return isolate_in_edit_; }
    bool is_isolated(ObjectId id) const { return isolated_.count(id) > 0; }
    // --- RigEdit mode (tests, menus) ---
    const RigModel& rig_edit_model() const { return rig_edit_.model; }
    /** @brief The ACTIVE bone -- the one single-bone operators target. */
    int rig_edit_selected_bone() const { return rig_edit_active_bone_(); }
    /** @brief Selects bone `i` whole (both endpoints) and makes it active, replacing whatever was
     *         selected -- what a plain click on its body does, for tests and the bone sidebar. */
    void select_rig_bone(int i) {
        toy::editor::rig_sel::validate(rig_edit_sel_, rig_edit_.model);
        toy::editor::rig_sel::select_none(rig_edit_sel_);
        if (i >= 0 && static_cast<std::size_t>(i) < rig_edit_sel_.bones.size()) {
            rig_edit_sel_.bones[static_cast<std::size_t>(i)].head = true;
            rig_edit_sel_.bones[static_cast<std::size_t>(i)].tail = true;
        }
        rig_edit_sel_.active = i;
    }
    /** @brief The full selection, for tests and the sidebar. */
    const toy::editor::rig_sel::RigSelection& rig_edit_selection() const { return rig_edit_sel_; }
    void extrude_selected_rig_bone() { rig_edit_add_or_extrude_(true); }
    void add_rig_bone() { rig_edit_add_or_extrude_(false); }
    void delete_selected_rig_bone() { rig_edit_delete_selected_(); }
    void set_selected_rig_bone_roll(float degrees) { rig_edit_set_roll_(degrees); }
    void rename_selected_rig_bone(const std::string& to) { rig_edit_rename_selected_(to); }

    /**
     * @brief The object Pose Mode would open on: the rig being posed, else the Animator or Rig
     *        at or above the primary selection.
     * @return 0 when the selection has no rig to pose.
     */
    /**
     * @brief Object > Parent > Bone: makes `object` ride bone `bone` of the Rig on `rig_object`,
     *        staying where it is on screen.
     *
     * The object goes under the rig object when it is not already, gains (or repoints) a
     * `BoneAttachment`, and its own Transform becomes its offset from the bone's head.
     *
     * @return False when `rig_object` has no loaded Rig or the rig has no such bone.
     */
    bool parent_to_bone(ObjectId object, ObjectId rig_object, const std::string& bone);

    /**
     * @brief The rig Object > Parent > Bone would attach the active object to: the rig being
     *        posed, else another selected object carrying a Rig, else the nearest Rig above it.
     * @return 0 when there is none, or when the active object is that rig itself.
     */
    ObjectId bone_parent_rig() const;

    /** @brief Replaces Pose Mode's bone selection (indices into the posed rig), for tests and panels. */
    void select_pose_bones(std::vector<int> bones) { pose_bones_selected_ = std::move(bones); }
    /** @brief Weight Paint: locks or unlocks the vertex group named `group` against strokes. */
    void set_group_locked(const std::string& group, bool locked) {
        if (locked) locked_groups_.insert(group); else locked_groups_.erase(group);
    }
    bool group_locked(const std::string& group) const { return locked_groups_.count(group) != 0; }
    /** @brief Weight Paint: the vertex group strokes paint into (an index into the open mesh's groups). */
    uint32_t active_vertex_group() const { return active_group_; }
    /**
     * @brief Weight Paint: makes the group of the bone under window pixel `px` the active one,
     *        creating the group when the mesh has none of that name (Ctrl+Shift+click).
     * @return Whether a bone of the open mesh's rig was under the cursor.
     */
    bool pick_weight_group_at(glm::vec2 px);

    /** @brief Pose Mode: a new empty skeletal clip on the posed rig, opened for keying. */
    std::string new_pose_clip() { return rig_pose_new_clip_(); }
    /** @brief Pose Mode: keys the selected bones' pose at the playhead (I). */
    void insert_pose_keys() { rig_pose_insert_keys_(); }
    /** @brief The skeletal clip Pose Mode is keying into. */
    const BoneClipModel& pose_clip_model() const { return rig_pose_clip_.model; }
    /**
     * @brief Object > Add Hair: gives the active mesh object a `Hair` component, so a groom
     *        grows from its faces. On a skinned mesh the groom follows the skin.
     * @return False when the active object has no mesh, or already grows hair.
     */
    bool add_hair_to_selection();
    /** @brief Object > Parent > Make Garment on the selection (a mesh and a character). */
    bool make_garment_from_selection();
    /**
     * @brief Turns the in-editor cloth simulation preview on or off.
     *
     * On: leaves any mesh or paint mode (which saves the paint), rebuilds the scene so garments
     * pick the saved channels up, and lets them simulate outside Play. The preview only runs in
     * Object Mode -- entering a mesh mode pauses it, since those modes show the unsimulated mesh.
     */
    void preview_cloth_simulation(bool on);
    bool cloth_preview() const { return cloth_preview_; }
    /**
     * @brief Pose Mode's Add IK: makes bone `bone` of the posed rig reach for a target.
     *
     * A bone with two bones above it gets a `TwoBoneIK` over the three, with a target empty at
     * the bone's head and a pole empty out past the middle joint, on the side the limb already
     * bends toward. A bone with one above it gets a `ChainIK` over the two. The empties are
     * children of the rig object, and the component sits on it.
     *
     * @return The target object, or 0 when the bone has no parent or the rig comes from an
     *         object asset (which is where its IK is edited).
     */
    ObjectId add_ik_to_pose_bone(int bone);
    /**
     * @brief Pose Mode's Mirror IK: for every TwoBoneIK / ChainIK on the posed rig whose bones
     *        carry a side, adds the opposite side's solver with mirrored target and pole
     *        empties, unless that side already has one.
     * @return How many solvers were added.
     */
    int mirror_pose_ik();
    /**
     * @brief Pose Mode's Bake IK to Clip: keys, at every frame of the open clip, each bone IK
     *        moves, at the pose IK gives it there -- so the clip plays the same with IK off.
     * @return How many bones were keyed; 0 when no clip is open or no solver moves anything.
     */
    int bake_pose_ik_to_clip();

    /** @brief How many Pose Mode steps Ctrl+Z can take back. */
    size_t pose_undo_depth() const { return pose_undo_steps_.size(); }
    ObjectId pose_mode_target() const { return pose_rig_ ? pose_rig_ : pose_target_of_(doc_.primary()); }
    void reparent_selected_rig_bone(int new_parent) { rig_edit_reparent_selected_(new_parent); }
    void set_selected_rig_bone_connected(bool on) { rig_edit_set_connected_(on); }
    /** @brief The sidebar's numeric head/tail fields. Merge-keyed so a drag is one undo step,
     *         closed by end_rig_edit_merge() when the field is released. */
    void set_selected_rig_bone_head(const glm::vec3& v) {
        const int i = rig_edit_active_bone_();
        if (i < 0) return;
        rig_edit_model_edit_("Move Bone Head", [&](RigModel& m) { m.set_head(i, v); }, "rig_sidebar");
    }
    void set_selected_rig_bone_tail(const glm::vec3& v) {
        const int i = rig_edit_active_bone_();
        if (i < 0) return;
        rig_edit_model_edit_("Move Bone Tail", [&](RigModel& m) { m.set_tail(i, v); }, "rig_sidebar");
    }
    void end_rig_edit_merge() { rig_edit_.undo.end_merge(); }
    /** @brief Rig Edit's armature operators, for tests and menus. */
    void subdivide_selected_rig_bones(int cuts) { rig_edit_subdivide_(cuts); }
    void fill_rig_bones() { rig_edit_fill_(); }
    void merge_rig_bones() { rig_edit_merge_(); }
    void symmetrize_rig() { rig_edit_symmetrize_(); }
    /** @brief Symmetrize copying from the chosen side of X. */
    void symmetrize_rig_from(bool positive) { rig_edit_symmetrize_(positive); }
    void extrude_selected_rig_bone_mirrored() { rig_edit_extrude_mirrored_(); }
    void auto_name_selected_rig_bones() { rig_edit_auto_name_sides_(); }
    void flip_selected_rig_bone_names() { rig_edit_flip_names_(); }
    void recalculate_rig_roll(int mode) { rig_edit_recalc_roll_(mode); }
    void align_rig_bones_to_active() { rig_edit_align_to_active_(); }
    void duplicate_selected_rig_bones() { rig_edit_duplicate_selected_(); }
    void set_rig_edit_x_mirror(bool on) { rig_edit_x_mirror_ = on; }
    bool rig_edit_x_mirror() const { return rig_edit_x_mirror_; }
    fs::path rig_edit_path() const { return rig_edit_.path; }

    InteractionMode interaction_mode() const {
        if (pose_rig_) return InteractionMode::Pose;
        if (rig_edit_object_) return InteractionMode::RigEdit;
        // Pen is reported whatever the object is: unlike the mesh modes it needs no mesh, so
        // gating it behind `edit_object_` would leave it permanently reading as Object Mode.
        if (mode_ == InteractionMode::Pen) return InteractionMode::Pen;
        return (edit_object_ || active_type_ == AssetType::Mesh) ? mode_ : InteractionMode::Object;
    }
    bool set_interaction_mode(InteractionMode m);

private:
    void tool_settings_restore_() {}

    /** @brief Shows the edited (unsaved) mesh on every live object that uses its file. */
    void push_mesh_to_scene_();

    /**
     * @brief World-space axes (columns) for a transform orientation: identity for Global,
     *        the object's (or edited mesh's) axes for Local, the selection's Normal basis in
     *        edit mode (Local outside it).
     */
    glm::mat3 orientation_basis_(bool mesh_edit, Orientation o);

    /**
     * @brief Everything under `px`, nearest first: meshes and terrain by their hit depth,
     *        origin glyphs by theirs, and a glyph only grazed after every surface.
     */
    std::vector<ObjectId> pick_candidates_(glm::vec2 px);
    /**
     * @brief What a click at `px` should select, as an instance where one applies.
     *
     * Clicking the same spot again steps past what is already selected to the next thing
     * under the cursor, so overlapping objects can be reached in turn (Blender).
     */
    ObjectId click_pick_(glm::vec2 px);
    glm::vec2 last_pick_px_{-1e9f, -1e9f};   ///< Where the last click picked, for that cycling.

    bool gizmo_target_(bool mesh_edit, glm::vec3& pivot, glm::mat3& basis);

    /**
     * @brief True when `id` is a decoration-free object that draws an origin glyph of its own:
     *        no mesh, and not a camera or a light (those get their own special glyphs).
     */
    bool is_joint_object_(ObjectId id);
    /** @brief The Transform key `key` on `id`, or on the nearest ancestor that sets it. */
    const Node* inherited_transform_key_(ObjectId id, const char* key) const;
    OriginStyle origin_style_for_(ObjectId id) const;
    float origin_size_for_(ObjectId id) const;
    /** @brief Sets a Transform key on every selected object (null clears it); one undo step. */
    void set_selection_transform_key_(const char* key, const Node* value, const std::string& label);
    /**
     * @brief Where an OLD-style (SceneObject) rig joint's bone(s) point, in world space -- one
     *        tail per child joint, so a branching rig (a hip with two legs) gets one bone per
     *        branch, and a leaf carries on the way its parent points for half that span.
     *
     * For Pose mode's bone display only -- a toy::rig::Rig-based character's bones are not
     * SceneObjects, so is_joint_object_() never finds any under it and this is never reached.
     */
    std::vector<glm::vec3> bone_tails_(ObjectId id, float fallback_length);

    struct DragStart {
        glm::vec3 pos, rot, scl;
        glm::mat4 parent_world{1.0f};
        glm::vec3 world_pos;
    };

    /** @brief The proportional radius in screen pixels at world point `at` (the circle's size). */
    float proportional_radius_px_(const ViewProj& vp, const glm::vec3& at) const;

    /**
     * @brief For the transform about to run (or after the radius changes mid-way): which
     *        unselected vertices proportional editing drags and how much, then the symmetry
     *        partners of everything that moves -- all from the positions before the move.
     */
    void update_proportional_();

    /** @brief Captures the values a gizmo drag / modal operator applies its deltas to. */
    void begin_transform_(bool mesh_edit);

    /**
     * @brief Applies a cumulative world-space delta to what begin_transform_() captured.
     * @param kind 0 translate, 1 rotate, 2 scale.
     */
    void apply_transform_(bool mesh_edit, int kind, const glm::vec3& translate, const glm::vec3& rot_axis, float rot_deg,
                          const glm::vec3& scale, const glm::mat3& scale_basis = glm::mat3(1.0f));

    void box_select_(bool mesh_edit, glm::vec2 a, glm::vec2 b, bool additive, bool subtract);

    void draw_viewport_overlay_(imm::Context& ctx, bool mesh_edit);

    void draw_viewport_overlay_body_(imm::Context& ctx, bool mesh_edit, const ViewProj& vp_ref);

    // =================================================================================
    // Modals and dialogs
    // =================================================================================

    void draw_modals_(imm::Context& ctx);

    void confirm_unsaved_(std::function<void()> then);

    /** @brief Runs `fn` now if nothing is unsaved, else after the user saves or discards. */
    void guarded_(std::function<void()> fn);

    void discard_all_changes_();

    void save_active_() { save_all_(); }

    void save_all_();

    /** @brief Picks a sound file and imports it into assets/audio/<tags>/. */
    void import_audio_dialog_(std::vector<std::string> tags = {});

    void open_scene_dialog_();

    void save_scene_as_dialog_();

    void open_project_dialog_();

    void new_project_dialog_();

    void open_package_dialog_();

    std::string current_undo_label_(bool undo);

    // =================================================================================
    // Shortcuts
    // =================================================================================

    /** @brief Window-wide keys; the viewport and outliner keymaps live with those areas. */
    void handle_shortcuts_(imm::Context& ctx);

    // =================================================================================
    // State
    // =================================================================================

    core::Engine& engine_;
    std::unique_ptr<EditorContext> ed_ctx_;     ///< A panel's view of this app.
    std::unique_ptr<ConsolePanel>  console_;    ///< The Console (ui/console_panel.h).
    std::unique_ptr<WeatherPanel> weather_panel_;
    std::unique_ptr<ViewportChromePanel> viewport_chrome_panel_;
    std::unique_ptr<UiCanvasPanel> ui_canvas_panel_;
    std::unique_ptr<NodeGraphPanel> node_graph_panel_;
    std::unique_ptr<TopbarPanel> topbar_panel_;
    std::unique_ptr<TimelinePanel> timeline_panel_;
    std::unique_ptr<TileModePanel> tile_mode_panel_;
    std::unique_ptr<TerrainPanel> terrain_panel_;
    std::unique_ptr<InstancePaintPanel> instance_paint_panel_;
    std::unique_ptr<SculptPanel> sculpt_panel_;
    std::unique_ptr<PropertiesPanel> properties_panel_;
    std::unique_ptr<PaintPanel> paint_panel_;
    std::unique_ptr<MeshToolsPanel> mesh_tools_panel_;
    std::unique_ptr<InstancesPanel> instances_panel_;
    std::unique_ptr<AssetsPanel> assets_panel_;
    std::unique_ptr<WeightsPanel> weights_panel_;
    std::unique_ptr<WorldGeneratorPanel> world_generator_panel_;
    std::unique_ptr<PreferencesPanel> preferences_panel_;
    std::unique_ptr<BuildPanel> build_panel_;
    std::unique_ptr<TileTerrainPanel> tile_terrain_panel_;
    std::unique_ptr<ParticlePanel> particle_panel_;
    std::unique_ptr<ThemeEditorPanel> theme_editor_panel_;
    std::unique_ptr<ProjectSettingsPanel> project_settings_panel_;
    std::unique_ptr<StatusBarPanel> statusbar_panel_;
    std::unique_ptr<OutlinerPanel> outliner_panel_;
    std::unique_ptr<CurvePenPanel> curve_pen_panel_;
    /// Small GPU copies of image assets, for the inspector's texture slots and the asset
    /// browser. Built once the device is up; null in a headless run with no renderer.
    std::unique_ptr<ThumbnailCache> thumbnails_;
    Project project_;
    std::unique_ptr<coopa::scene::Scene> ui_scene_;
    coopa::ui::ImmediateCanvas* canvas_ = nullptr;
    EditorCamera camera_;
    float ui_scale_ = 1.0f;

    SceneDocument doc_;
    SceneSync sync_;
    MeshDocument mesh_;
    MaterialDocument material_;
    ThemeDocument game_theme_;   ///< The game UI theme open in the Theme tab (ui/theme_editor.h).
    NodeGraphDocument graph_doc_;   ///< The node graph open in the Graph workspace (ui/node_graph.h).
    ConfigDocument config_;

    AssetType active_type_ = AssetType::Scene;   // what's open (see AssetType)
    fs::path active_path_;                       // its file (empty while unsaved)
    PropTab prop_tab_ = PropTab::Object;
    Shading shading_ = Shading::Solid;
    /// Shading per asset type (index = AssetType): materials open in the game's renderer.
    coopa::sfx::data::ClipImportSettings audio_import_;   ///< The open sound's .import sidecar.
    bool audio_import_dirty_ = false;
    coopa::sfx::mixer::VoiceHandle audio_preview_;
    Shading shading_by_type_[10] = {Shading::Solid, Shading::Solid, Shading::Solid, Shading::Solid, Shading::Full, Shading::MaterialPreview,
                                   Shading::Full, Shading::Full, Shading::MaterialPreview, Shading::Solid};
    std::string full_debug_view_;
    std::string config_base_debug_view_;

    coopa::scene::Scene* play_scene_ = nullptr;
    coopa::scene::Scene* preview_scene_ = nullptr;
    coopa::scene::SceneObject* preview_object_ = nullptr;
    uint64_t uploaded_revision_ = 0;

    std::vector<std::function<void()>> deferred_;
    bool rebuild_queued_ = false;

    // Layout.
    float left_w_ = 260, right_w_ = 330, bottom_h_ = 130, asset_left_w_ = 220, settings_w_ = 460;
    // Asset panel (ui/assets.h).
    AssetType asset_tab_ = AssetType::Scene;
    std::string asset_context_, asset_rename_, asset_rename_to_, asset_delete_;
    // Asset panel ordering and tags (ui/assets.h). Tags are the folders between an asset's
    // type folder and the asset (project.h asset_tags()).
    AssetSort asset_sort_ = AssetSort::Name;
    bool asset_sort_reverse_ = false;
    std::map<AssetType, std::vector<std::string>> asset_tag_filter_;   ///< per tab; empty = all
    bool asset_tag_match_all_ = false;                                 ///< filter: every selected tag vs any
    std::string asset_tags_target_;                    ///< Edit Tags: the asset (assets-relative)
    AssetType asset_tags_type_ = AssetType::None;
    std::vector<std::string> asset_tags_edit_;         ///< Edit Tags: the tags being edited
    std::string asset_tag_input_;                      ///< Edit Tags / New: a tag being typed
    std::vector<std::string> new_asset_tags_;          ///< + popup: the tags a new asset gets
    std::vector<std::string> creating_tags_;           ///< set while a create runs (with_tags_())
    std::unordered_map<std::string, AssetStat> asset_stats_;   ///< sort keys, dropped every few seconds
    std::chrono::steady_clock::time_point asset_stats_time_{};
    Lookdev lookdev_;
    coopa::scene::SceneObject* preview_ground_ = nullptr;
    std::vector<std::string> slot_preview_materials_;   // mesh viewer: material asset per slot (preview only)
    imm::Box viewport_box_;
    bool show_grid_ = true;
    bool show_colliders_ = false;                         ///< Viewport header: draw physics colliders.
    ColliderView collider_view_ = ColliderView::All;      ///< ...all of them, or the selection's.
    size_t collider_lines_drawn_ = 0;                     ///< Last frame's collider line count (tests).
    bool grid_wanted_ = false;
    coopa::input::CursorShape applied_cursor_ = coopa::input::CursorShape::Arrow;
    bool viewport_ao_ = true;    // Viewport Shading > Ambient Occlusion
    bool show_engine_assets_ = true;   // Asset panel: list toyengine's (read-only) assets too
    // Theme (see load_theme_): the file, the editor's typed colours, hot-reload state.
    imm::Theme theme_;
    EditorTheme et_;
    bool settings_edit_was_scene_ = false;   ///< The last settings-row edit was a scene override (undo_target_()).
    std::string theme_id_, default_font_, current_font_;
    fs::file_time_type theme_stamp_{};
    float theme_poll_ = 0.0f;   // set by the overlay pass, drawn in pre_render_ (line pass)
    bool show_gizmo_ = true;
    // The viewer-wide default for the origin glyph, which any object may override on its
    // Transform. prefs "origin_size" / "origin_style" (an OriginStyle index).
    float origin_size_ = kDefaultOriginSize;
    int origin_style_ = 0;

    // Viewport interaction (Blender-style; see the viewport section).
    Tool tool_ = Tool::Select;
    ModalTransform modal_;
    bool modal_mesh_ = false;
    Orientation orient_ = Orientation::Global;   // header Transform Orientation
    std::vector<SlideRail> slide_rails_;          // Edge Slide in progress
    std::string slide_merge_key_ = "modal";      // "loopcut" folds a slide into its Loop Cut undo step
    TriangleBVH bvh_;                              // edited mesh, mesh-local (mesh_bvh_())
    uint64_t bvh_revision_ = 0;
    EditVisibility edit_vis_;
    LoopCutTool loopcut_;
    Edge preview_seed_{0, 0};
    LastOp last_op_;
    bool last_op_open_ = true;
    imm::Box last_op_rect_{};
    bool alt_click_ = false, alt_shift_ = false, alt_ctrl_ = false;   // Alt+click loop select, pending
    glm::vec2 alt_press_{0.0f};
    // Sculpt Mode (ui/sculpt.h).
    SculptSettings sculpt_;
    SculptCache sculpt_cache_;
    VertexGrid sculpt_grid_;
    SculptPreview sculpt_preview_;
    bool sculpt_active_ = false;
    uint64_t sculpt_cache_geom_ = 0, sculpt_preview_pos_ = 0;
    Stroke stroke_;
    SculptResize sculpt_resize_;
    // Vertex / Weight Paint (ui/paint.h); the cache and grid above are shared (exclusive modes).
    PaintSettings vpaint_;
    PaintSettings wpaint_;
    PaintPreview paint_preview_;
    bool paint_active_ = false;
    uint64_t paint_geom_ = 0, paint_pos_ = 0;
    PaintPreview::Show paint_shown_;
    PaintStroke paint_stroke_;
    SculptResize paint_resize_;
    uint32_t active_group_ = 0;
    std::set<std::string> locked_groups_;   ///< Weight Paint: vertex groups no stroke may change, by name.
    float edit_assign_weight_ = 1.0f;
    // Cloth Paint (shares the machinery above; mesh/cloth_paint.h holds the ops).
    PaintSettings cpaint_;
    int active_cloth_channel_ = 0;                              ///< ClothChannel, as an index.
    float cloth_paint_value_[4] = {0.1f, 0.02f, 0.1f, 1.0f};    ///< Brush value per channel.
    float cloth_display_max_[4] = {0.5f, 0.1f, 0.2f, 1.0f};     ///< Heatmap red point per channel.
    float cloth_smooth_strength_ = 0.5f;                        ///< Cloth > Smooth: blend toward the neighbours per pass.
    int cloth_smooth_iterations_ = 1;                           ///< Cloth > Smooth: passes.
    float cloth_gradient_low_ = 0.0f;                           ///< Cloth > Gradient: the value at the gradient's start.
    float cloth_mirror_tolerance_ = 0.01f;                      ///< Cloth > Mirror: how far (m) a mirror partner may be.
    bool cloth_preview_ = false;                                ///< Garments simulate in the editor outside Play.
    AutoWeightSettings auto_weights_;   ///< Bind to Rig / Auto Weights settings (ui/weights.h).
    std::map<ObjectId, std::string> paint_saved_shader_;   ///< Surface shaders swapped for editor_paint
    // Animation Timeline (ui/timeline.h).
    ObjectId anim_rig_ = 0;
    bool close_project_settings_ = false;   ///< close_project_settings(): the modal closes on its next draw
    ClipDocument anim_clip_;
    float anim_time_ = 0.0f;
    bool anim_playing_ = false, anim_record_ = false, anim_show_rest_ = false, anim_posed_ = false, anim_scrubbing_ = false;
    std::shared_ptr<toy::anim::AnimationClip> anim_runtime_;
    uint64_t anim_runtime_rev_ = 0, anim_pose_rev_ = 0;
    float anim_pose_time_ = -1.0f;
    std::set<ClipModel::KeyRef> anim_sel_keys_;
    KeyDrag anim_drag_;
    int anim_sel_event_ = -1;   ///< Timeline Events lane: the selected clip event (index), -1 none
    KeyDrag anim_event_drag_;
    int bottom_view_ = 0;   ///< Bottom area: 0 Console, 1 Timeline
    bool anim_clip_dirty_ = false;
    std::set<std::string> anim_expanded_;   ///< Timeline rows opened into channels (track paths)
    TimelineView anim_view_;
    float anim_menu_time_ = 0.0f;
    std::string anim_rename_buf_;
    bool anim_show_all_ = false;   ///< Timeline lists every rig object (else animated + selected)
    int anim_row_scroll_ = 0;
    fs::path anim_doc_path_;   ///< The document the Timeline's state belongs to
    bool timeline_hovered_ = false;
    MeshSelection modal_base_sel_;
    ModalKind pending_modal_kind_ = ModalKind::None;
    std::optional<glm::vec3> pending_modal_axis_;
    int nav_mode_ = 0;   // 0 orbit, 1 pan, 2 zoom
    ObjectId edit_object_ = 0;
    uint64_t scene_uploaded_revision_ = 0;
    bool force_scene_push_ = false;   ///< Push the mesh to the scene even though it is saved (Object Mode undo).
    /// Mesh documents switched away from, with their undo histories (see park_mesh_doc_()).
    static constexpr size_t kMaxParkedMeshes = 8;
    std::map<fs::path, MeshDocument> parked_meshes_;
    std::vector<fs::path> parked_order_;
    glm::vec3 cursor3d_{0.0f};
    std::set<ObjectId> hidden_;
    bool show_toolbar_ = true, show_sidebar_ = false, show_bottom_ = true, maximized_ = false;
    bool show_overlays_ = true, xray_ = false, snap_on_ = false;
    float xray_alpha_ = 0.5f;
    std::optional<bool> trackpad_override_;   ///< Tests: force trackpad (true) / wheel (false) scrolls.
    double pinch_override_ = 0.0;             ///< Tests: a pinch to apply next frame.   ///< X-Ray surface opacity (Blender's default 0.5).
    bool snap_adaptive_ = true;   ///< Move snapping follows the grid's zoom-dependent spacing (Blender); off: Move Increment.
    // Overlays popover (each also needs show_overlays_).
    bool show_glyphs_ = true, show_origins_ = true, show_cursor3d_ = true, show_stats_overlay_ = false;
    bool show_bones_ = true;   ///< Overlay: rigs' skeletons outside Pose and Rig Edit mode.
    bool outliner_hovered_ = false, properties_hovered_ = false, nav_ball_dragged_ = false, pending_extrude_ = false;
    int sidebar_tab_ = 0, bottom_tab_ = 0, step_countdown_ = 0;
    bool pause_after_start_ = false;
    MirrorSettings edit_symmetry_;   ///< Edit Mode's X / Y / Z mirror toggles (off by default, as in Blender).
    MirrorMap mirror_map_;           ///< The current transform's mirror partners (begin_transform_).
    // Proportional editing (O): settings, and the current transform's weighted vertices.
    ProportionalSettings proportional_;
    std::vector<std::pair<uint32_t, float>> prop_weights_;   ///< unselected vertices it drags, with weights
    glm::vec3 prop_pivot_{0.0f};                            ///< world-space selection centre at the start
    float prop_radius_px_ = 0.0f;                           ///< the radius on screen at the pivot
    bool game_focused_ = false;   ///< Play mode: the game has the input (viewer clicked; Esc releases).

    void set_game_focus_(bool focused);
    std::unordered_map<ObjectId, imm::Box> eye_rects_;   // Outliner eye toggles (tests)
    std::map<std::string, imm::Box> test_rects_;           // Where named widgets were last drawn (tests)
    bool open_add_menu_ = false;
    float outliner_h_ = 260;
    int selection_outlines_drawn_ = 0;
    int scene_curves_drawn_ = 0;
    mutable int baked_outlines_drawn_ = 0;
    std::string outliner_filter_, add_component_filter_, browser_dir_;
    std::vector<std::string> asset_dirs_cache_;
    bool viewport_hovered_ = false, hierarchy_hovered_ = false;
    struct CameraPose { glm::vec3 focus{0.0f}; float yaw = 35, pitch = 25, distance = 12; bool ortho = false; bool valid = false; };
    CameraPose scene_pose_, asset_pose_, pre_isolate_pose_;
    InteractionMode mode_ = InteractionMode::Object;
    ObjectId pose_rig_ = 0;   ///< Pose mode's rig root; 0 outside the mode (see in_pose_mode_()).
    std::set<ObjectId> isolated_;        // hidden by Edit / Sculpt Mode isolation (not saved, not hidden_)
    bool isolate_in_edit_ = true;        // header toggle, prefs "isolate_edit_mode"
    Gizmo gizmo_;
    bool nav_active_ = false;
    int nav_button_ = 2;
    bool nav_moved_ = false;
    bool fly_used_ = false;
    bool select_pending_ = false;
    bool box_selecting_ = false;
    glm::vec2 select_press_{0.0f};
    std::map<ObjectId, DragStart> drag_starts_;
    std::vector<int> pose_bones_selected_;   ///< Bone indices in the current pose_rig_component_().
    ModalTransform bone_modal_;              ///< Separate from modal_: bones are not objects or mesh elements.
    /** @brief One bone's pose channel as captured at a bone modal operator's start -- the base
     *         start_bone_modal_()/apply_bone_modal_() recompute the live delta from, exactly as
     *         DragStart does for an object's Transform (see apply_transform_()'s doc). */
    struct BonePoseDragStart {
        glm::vec3 location{0.0f};
        glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec3 scale{1.0f};
    };
    std::unordered_map<int, BonePoseDragStart> bone_drag_starts_;
    std::vector<PoseUndoStep> pose_undo_steps_;   ///< Pose Mode's undo timeline, oldest first.
    std::vector<PoseUndoStep> pose_redo_steps_;   ///< Steps undone and not yet overwritten.
    PoseSnapshot pose_modal_before_;              ///< The state a running bone modal started from.
    bool pose_modal_pending_ = false;             ///< A bone modal is running and owes an undo step.
    bool pose_undo_merging_ = false;              ///< The newest step may still absorb a merge.
    toy::editor::rig_pose_edit::PoseSnapshot bone_pose_clipboard_;   ///< Ctrl+C/Ctrl+V in Pose mode.
    BoneClipDocument rig_pose_clip_;   ///< "I"'s target on a toy::rig::Rig -- see rig_pose_insert_keys_()'s doc.
    // Timeline's bone dope sheet over rig_pose_clip_ -- the bone-addressed sibling of the
    // anim_sel_keys_/anim_drag_/anim_view_ group below, kept separate (not reused) because the
    // two dope sheets are mutually exclusive (Pose Mode vs an Animator rig) but independently
    // stateful (switching back to the other must not lose where this one was scrubbed to).
    std::set<BoneClipModel::BoneKeyRef> rig_pose_sel_keys_;
    KeyDrag rig_pose_key_drag_;
    int rig_pose_sel_event_ = -1;
    KeyDrag rig_pose_event_drag_;
    std::set<std::string> rig_pose_expanded_;   ///< Bone names opened into channel rows.
    TimelineView rig_pose_view_;
    float rig_pose_menu_time_ = 0.0f;
    bool rig_pose_show_all_ = false;   ///< off: only bones with tracks or selected (anim_show_all_'s sibling)
    bool rig_pose_clip_dirty_ = false;
    int rig_pose_row_scroll_ = 0;
    std::shared_ptr<toy::rig::SkeletalClip> rig_pose_runtime_;   ///< Parsed from rig_pose_clip_.model for preview.
    uint64_t rig_pose_runtime_rev_ = 0;
    float rig_pose_sample_time_ = -1.0f;
    // --- rig edit mode ---
    ObjectId rig_edit_object_ = 0;        ///< The object whose world Transform anchors rig space; 0 = inactive.
    RigDocument rig_edit_;
    /** @brief The rig document the mode last held, kept so Tab-out-Tab-in resumes its undo
     *         history instead of starting a fresh one (parked_meshes_'s one-slot sibling: only
     *         ever one rig is being edited, so there is nothing to key a map on). */
    RigDocument parked_rig_;
    toy::editor::rig_sel::RigSelection rig_edit_sel_;   ///< Per-bone head/tail flags + the active bone.
    ModalTransform rig_edit_modal_;       ///< Separate from modal_/bone_modal_: RigModel is rest data, not a live object or pose.
    /** @brief The whole model as the modal started -- mesh_drag_base_'s sibling. A RigModel is
     *         tens of bones, so snapshotting it per drag is free, and it is what lets every
     *         frame recompute from scratch instead of accumulating (see transform_endpoints). */
    RigModel rig_edit_drag_base_;
    glm::vec3 rig_edit_pivot_world_{0.0f};   ///< The modal's pivot: the selected endpoints' median.
    /** @brief True while the running Rotate modal is Blender's Ctrl+R ROLL rather than a plain
     *         rotation -- the two share ModalKind::Rotate but mean different things. */
    bool rig_edit_roll_modal_ = false;
    /** @brief X-Axis Mirror: every edit also lands, mirrored, on the `_l`/`_r` partner. Session
     *         state beside edit_symmetry_, which is likewise not persisted. */
    bool rig_edit_x_mirror_ = false;
    /** @brief Captured ONCE at a modal's start, never rebuilt mid-drag: rebuilding from
     *         already-moved positions would let a partner drift away from its source. */
    toy::editor::rig_ops::RigMirrorMap rig_edit_mirror_map_;
    std::string rig_edit_rename_buf_;
    EditMesh mesh_drag_base_;
    std::map<std::string, CachedMesh> mesh_cache_;
    /**
     * @brief Bumped every time `mesh_cache_` is emptied -- a mesh edit, a scene rebuild.
     *
     * What a panel holding anything DERIVED from a cached mesh compares against to know its
     * copy went stale. The instance painter's per-mesh ray BVHs are the one user.
     */
    std::uint64_t mesh_cache_epoch_ = 1;

public:
    /** @brief See `mesh_cache_epoch_`. */
    std::uint64_t mesh_cache_epoch() const { return mesh_cache_epoch_; }

private:
    std::pair<ObjectId, uint64_t> parent_choices_key_{0, ~0ull};         // Relations > Parent list cache (properties.h)
    std::vector<std::string> parent_choice_names_;
    std::vector<ObjectId> parent_choice_ids_;
    std::unordered_map<std::string, std::string> mesh_resolve_cache_;   // (dir, mesh key) -> resolved path; see mesh_for_object_()
    std::string stats_cache_;                                           // see scene_stats_()
    std::tuple<uint64_t, uint64_t, size_t, size_t> stats_key_{~0ull, 0, 0, 0};

    // Hierarchy / browser.
    ObjectId context_target_ = 0;
    ObjectId rename_id_ = 0;
    int rename_frames_ = 0;
    int weather_sel_ = 0;              ///< World > Weather: the condition being edited.
    bool weather_preview_effects_ = false;   ///< World > Weather > Preview: show effects in edit mode.
    int weather_preview_speed_ = 0;    ///< World > Weather > Preview: transition fast-forward (0 = 1x .. 3 = instant).
    int weather_palette_ = 0;          ///< World > Weather > Sky Colours: the palette being edited (0 day, 1 twilight, 2 night).
    // Edit > Preferences (ui/preferences.h); saved in ~/.toyengine_editor.yaml.
    float ui_scale_pref_ = 1.0f;          ///< Interface Scale, on top of the display's scale.
    float tooltip_delay_pref_ = 0.6f;
    bool invert_zoom_ = false;            ///< Wheel up zooms out.
    bool trackpad_swipe_pans_ = false;    ///< A two-finger swipe pans (Shift+swipe orbits).
    std::string runtime_sel_;          ///< The selected runtime object's ':' path (ui/weather.h); empty = none.
    int asset_cat_ = 1;
    std::string asset_filter_;
    std::string render_settings_filter_;   ///< Render tab: settings search
    std::string selected_asset_;
    double asset_click_time_ = 0.0;

    // Mesh tool parameters.
    float extrude_dist_ = 0.5f, inset_amount_ = 0.2f, bevel_width_ = 0.1f, merge_dist_ = 0.001f, uv_scale_ = 1.0f;

    // Dialogs.
    FileDialog file_dialog_;
    std::string pending_modal_;
    std::function<void()> pending_after_confirm_;
    std::string new_project_path_;
    std::string package_dir_;
    bool package_keep_yaml_ = false;

    // Log / status.
    std::deque<std::pair<int, std::string>> log_;
    std::string status_;
    int status_level_ = 0;
    std::chrono::steady_clock::time_point status_time_ = std::chrono::steady_clock::now();

    bool quit_ = false;
    bool force_quit_ = false;
    bool restart_ = false;
    bool project_settings_mode_ = false;          ///< drawing the Project Settings modal: rows edit config.yaml
    std::string project_settings_category_ = "General";
    std::string project_settings_filter_;
    std::optional<fs::path> switch_project_;
};

} // namespace toy::editor

#endif // TOYEDITOR_APP_EDITOR_APP_H
