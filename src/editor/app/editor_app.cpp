#include <uicoopa/ui_resources.h>
#include "editor/app/editor_app.h"

#include <limits>

#include <toyengine/cloth/character_cloth.h>
#include <toyengine/rig/ik_components.h>
#include <toyengine/cloth/cloth_mesh_system.h>
#include "editor/app/thumbnail_cache.h"
#include "editor/schema/inspector.h"
#include "editor/schema/inspector_sections.h"
#include "editor/app/ui/terrain_common.h"
#include "editor/app/ui/console_panel.h"
#include "editor/app/ui/weather.h"
#include "editor/app/ui/viewport_chrome.h"
#include "editor/app/ui/ui_canvas.h"
#include "editor/app/ui/topbar.h"
#include "editor/app/ui/timeline.h"
#include "editor/app/ui/tile_mode.h"
#include "editor/app/ui/terrain.h"
#include "editor/app/ui/instance_paint.h"
#include "editor/app/ui/sculpt.h"
#include "editor/app/ui/properties.h"
#include "editor/app/ui/paint.h"
#include "editor/app/ui/mesh_tools.h"
#include "editor/app/ui/instances.h"
#include "editor/app/ui/assets.h"
#include "editor/app/ui/weights.h"
#include "editor/app/ui/world_generator.h"
#include "editor/app/ui/preferences.h"
#include "editor/app/ui/build.h"
#include "editor/app/ui/tile_terrain_panel.h"
#include "editor/app/ui/particle_panel.h"
#include "editor/app/ui/theme_editor.h"
#include "editor/app/ui/project_settings.h"
#include "editor/app/ui/statusbar.h"
#include "editor/app/ui/node_graph.h"
#include "editor/app/ui/outliner.h"
#include "editor/app/ui/curve_pen.h"
#include "editor/app/editor_context.h"

#include <toyengine/world/terra_store.h>
#include <toyengine/instance/instance_set.h>
#include <toyengine/render/toy_render_pipeline.h>
#include <toyengine/scene/skinned_mesh_renderer.h>
#include <toyengine/scene/runtime_object.h>
#include <toyengine/instance/instance_painter.h>
#include <toyengine/procgraph/procedural_graph.h>

namespace toy {
namespace editor {

void apply_editor_render_overrides(core::AppConfig& cfg) {
    auto& r = cfg.render;
    if (r.resolution_mode == "divisor") r.render_height = std::max(1u, cfg.window.height / std::max(1u, r.scale_divisor));
    r.resolution_mode = "fill";
    r.upscale_mode = "fit";
}

EditorApp::EditorApp(core::Engine& engine, Project project, const fs::path& scene, EditorState state)
    : engine_(engine), project_(std::move(project)) {
    // A panel's view of this app, and the panels that have been extracted onto it.
    ed_ctx_ = std::make_unique<EditorContext>(*this);
    console_ = std::make_unique<ConsolePanel>(*ed_ctx_);
    weather_panel_ = std::make_unique<WeatherPanel>(*this);
    viewport_chrome_panel_ = std::make_unique<ViewportChromePanel>(*this);
    ui_canvas_panel_ = std::make_unique<UiCanvasPanel>(*this);
    node_graph_panel_ = std::make_unique<NodeGraphPanel>(*this);
    topbar_panel_ = std::make_unique<TopbarPanel>(*this);
    timeline_panel_ = std::make_unique<TimelinePanel>(*this);
    tile_mode_panel_ = std::make_unique<TileModePanel>(*this);
    terrain_panel_ = std::make_unique<TerrainPanel>(*this);
    instance_paint_panel_ = std::make_unique<InstancePaintPanel>(*this);
    sculpt_panel_ = std::make_unique<SculptPanel>(*this);
    properties_panel_ = std::make_unique<PropertiesPanel>(*this);
    paint_panel_ = std::make_unique<PaintPanel>(*this);
    mesh_tools_panel_ = std::make_unique<MeshToolsPanel>(*this);
    instances_panel_ = std::make_unique<InstancesPanel>(*this);
    assets_panel_ = std::make_unique<AssetsPanel>(*this);
    weights_panel_ = std::make_unique<WeightsPanel>(*this);
    world_generator_panel_ = std::make_unique<WorldGeneratorPanel>(*this);
    preferences_panel_ = std::make_unique<PreferencesPanel>(*this);
    build_panel_ = std::make_unique<BuildPanel>(*this);
    tile_terrain_panel_ = std::make_unique<TileTerrainPanel>(*this);
    particle_panel_ = std::make_unique<ParticlePanel>(*this);
    theme_editor_panel_ = std::make_unique<ThemeEditorPanel>(*this);
    project_settings_panel_ = std::make_unique<ProjectSettingsPanel>(*this);
    statusbar_panel_ = std::make_unique<StatusBarPanel>(*this);
    outliner_panel_ = std::make_unique<OutlinerPanel>(*this);
    curve_pen_panel_ = std::make_unique<CurvePenPanel>(*this);
    // Thumbnails live on the GPU, so they need the device the engine already owns. Eviction
    // goes through the pipeline so the UI pass drops its descriptor first -- see
    // ThumbnailCache's file doc for what happens when it does not.
    thumbnails_ = std::make_unique<ThumbnailCache>(
        engine_.device(), engine_.allocator(), engine_.command_pool(),
        [this](coopa::gfx::TextureView view) { engine_.pipeline().unregister_screen_ui_texture(view); });
    register_builtin_sections();
    // The two hand-written component inspectors. They still live with the panels because they
    // reach into the running editor (live particle counts, the tile-set browser); the registry
    // is how draw_component() finds them, so nothing has to know their names.
    register_inspector_section("ParticleSystem", [this](imm::Context& ctx, SectionContext& sc) {
        return particle_panel_->draw_particle_panel_(ctx, sc.object_id, sc.comp, sc.env);
    });
    register_inspector_section("HeightmapTerrain.edit", [this](imm::Context& ctx, SectionContext& sc) {
        return terrain_panel_->draw_terrain_inspector_header_(ctx, sc.object_id);
    });
    register_inspector_section("InstancePainter.edit", [this](imm::Context& ctx, SectionContext& sc) {
        return instance_paint_panel_->draw_instance_inspector_header_(ctx, sc.object_id);
    });
    // Hair's guides are curves, so the pen owns that section: its button makes one and starts
    // drawing it, which nothing else in the inspector can do.
    register_inspector_section("Hair.guides", [this](imm::Context& ctx, SectionContext& sc) {
        return curve_pen_panel_->draw_hair_guides_(ctx, sc);
    });
    // The way into Cloth Paint from the component that consumes the paint, mirroring the
    // terrain inspector's "Edit Terrain" button.
    register_inspector_section("CharacterCloth.paint", [this](imm::Context& ctx, SectionContext& sc) {
        EditResult out;
        if (ctx.button("Paint Cloth Channels", -1, sc.object_id != 0 && !playing(), imm::Icon::WeightPaint)) {
            set_interaction_mode(InteractionMode::ClothPaint);
        }
        ctx.tooltip("Cloth Paint\nPaint Max Distance, Backstop and Anim Drive on the garment mesh "
                    "(saved as the mesh's `cloth:` key; 0 Max Distance rides the skinning, more "
                    "simulates). Tab leaves and saves.");
        return out;
    });
    register_inspector_section("TileTerrain", [this](imm::Context& ctx, SectionContext& sc) {
        return tile_terrain_panel_->draw_tile_terrain_panel_(ctx, sc.object_id, sc.comp, sc.env);
    });
    // "Terrain" is the one name a freshly authored terrain carries (terrain_component.h's
    // type_name()), in either mode -- so unlike "TileTerrain"/"HeightmapTerrain" it cannot
    // dedicate itself to one panel. Read the mode and hand off to whichever hand-written panel
    // owns it; the heightmap half reuses the "HeightmapTerrain" schema+sections path (its
    // "HeightmapTerrain.edit" custom section included) via draw_component_as, rather than
    // duplicating it.
    register_inspector_section("Terrain", [this](imm::Context& ctx, SectionContext& sc) {
        if (terrain_mode_of(doc_, sc.object_id) == toy::world::TerrainMode::Heightmap) {
            return draw_component_as(ctx, "HeightmapTerrain", sc.comp, sc.env);
        }
        return tile_terrain_panel_->draw_tile_terrain_panel_(ctx, sc.object_id, sc.comp, sc.env);
    });
    ui_scene_ = std::make_unique<coopa::scene::Scene>("EditorUI");
    canvas_ = coopa::ui::build_immediate_canvas(*ui_scene_, "EditorUI", 100000);
    canvas_->on_draw = [this](coopa::ui::imm::Context& ctx) { draw_(ctx); };
    // While the running game has the mouse (play mode, after a click in the viewer), the
    // editor UI sees nothing but the keys that hand it back (Esc) or stop play (F5).
    trackpad::install();   // pinch and trackpad-vs-wheel scrolls (macOS)
    canvas_->filter_input = [this](imm::FrameInput& in) {
        if (!game_focused_) return;
        in.mouse = glm::vec2(-1e6f);
        in.mouse_delta = glm::vec2(0.0f);
        for (int b = 0; b < 3; ++b) in.down[b] = in.pressed[b] = in.released[b] = false;
        in.scroll = glm::vec2(0.0f);
        in.chars.clear();
        std::erase_if(in.keys, [](const coopa::input::KeyEvent& e) {
            return e.key != coopa::input::Key::Escape && e.key != coopa::input::Key::F5;
        });
    };
    const std::string font_path = std::string(PROJ_DIR) + "/uicoopa/assets/fonts/Inter-Regular.ttf";
    default_font_ = current_font_ = font_path;
    canvas_->context().text.set_font(coopa::ui::UIResourceCache::instance().font_for_path(font_path));
    sync_ui_scale_();   // before the first frame, or it lays out at 1x and then jumps
    {
        const Node prefs = Project::load_prefs();
        std::string id = default_theme_id();
        if (prefs.contains("theme") && prefs.at("theme").is_string()) id = prefs.at("theme").get_value<std::string>();
        if (!load_theme_(id)) load_theme_(default_theme_id());
        if (prefs.contains("viewport_ao") && prefs.at("viewport_ao").is_boolean()) viewport_ao_ = prefs.at("viewport_ao").get_value<bool>();
        if (prefs.contains("show_engine_assets") && prefs.at("show_engine_assets").is_boolean()) {
            show_engine_assets_ = prefs.at("show_engine_assets").get_value<bool>();
        }
        if (prefs.contains("asset_sort") && prefs.at("asset_sort").is_string()) {
            asset_sort_ = assets_panel_->asset_sort_from_name_(prefs.at("asset_sort").get_value<std::string>());
        }
        if (prefs.contains("asset_sort_reverse") && prefs.at("asset_sort_reverse").is_boolean()) {
            asset_sort_reverse_ = prefs.at("asset_sort_reverse").get_value<bool>();
        }
        if (prefs.contains("isolate_edit_mode") && prefs.at("isolate_edit_mode").is_boolean()) {
            isolate_in_edit_ = prefs.at("isolate_edit_mode").get_value<bool>();
        }
        preferences_panel_->prefs_load_(prefs);   // ui/preferences.h
    }
    engine_.boot_frame();
    camera_.create(*ui_scene_);
    camera_.focus = state.cam_focus;
    camera_.yaw_deg = state.cam_yaw;
    camera_.pitch_deg = state.cam_pitch;
    camera_.distance = state.cam_distance;
    camera_.apply();

    engine_.set_overlay_scene(ui_scene_.get());
    // The stats HUD is the editor's to show (View > Stats Overlay), whatever the project's
    // config.yaml starts its game with.
    engine_.debug_overlay().set_mode(toy::debug::OverlayMode::Off);
    engine_.set_edit_mode(true);
    engine_.assets().set_hot_reload(true);
    engine_.assets().set_poll_interval(0.5f);
    core::FrameHooks hooks;
    hooks.post_late_update = [this](float dt) { post_late_update_(dt); };
    hooks.pre_render = [this](float dt) { pre_render_(dt); };
    engine_.set_frame_hooks(std::move(hooks));

    sync_.fallback_path = project_.assets() / "scenes" / "untitled" / "scene.yaml";
    shading_ = state.shading;
    if (state.config) config_ = std::move(*state.config);
    else config_.load(project_.config_path());
    // Scenes run with config.yaml plus their own `scene.settings` overrides; the Engine
    // layers them, on the edited config.yaml rather than the one it started with.
    engine_.set_config_source(config_.node, apply_editor_render_overrides);

    engine_.boot_frame();
    if (state.scene) {
        doc_ = std::move(*state.scene);
        active_type_ = doc_.is_object_asset() ? AssetType::Object : AssetType::Scene;
        active_path_ = doc_.path();
        rebuild_scene_();
    } else if (!scene.empty()) {
        open_scene(scene);
    } else {
        const std::string def = get_string(config_.node.contains("scene") ? config_.node.at("scene") : Node::mapping(),
                                           "default_scene");
        const fs::path p = def.empty() ? fs::path() : project_.root() / def;
        if (!p.empty() && coopa::yaml::document_exists(p)) open_scene(p);
        else new_scene();
    }
    Project::remember(project_.root());
    log_info("Opened project " + project_.root().string());
    setup_file_dialog_();
}

EditorApp::~EditorApp() {
    engine_.set_frame_hooks({});
    ui_canvas_panel_->release();
    engine_.set_overlay_scene(nullptr);
    // The drawers below close over this app; the registry outlives it (one editor is built
    // and torn down per test), so they go with it.
    for (const char* id : {"ParticleSystem", "TileTerrain", "Terrain", "HeightmapTerrain.edit",
                           "InstancePainter.edit", "Hair.guides", "CharacterCloth.paint"}) {
        unregister_inspector_section(id);
    }
    engine_.wait_idle();
    thumbnails_.reset();   // while the device is still alive: it unregisters its views
}

// Out-of-line because editor_app.h only forward-declares the panel (ui/project_settings.h).
void EditorApp::rebuild_renderer() { project_settings_panel_->rebuild_renderer_(); }

void EditorApp::open_project_settings(const std::string& category) {
    project_settings_panel_->open_project_settings_(category);
}

// Build forwarders (see the declarations in editor_app.h).
std::string EditorApp::default_build_command() { return BuildPanel::default_build_command(); }
void EditorApp::build_refresh(const std::string& command) { build_panel_->build_refresh(command); }
const Task& EditorApp::build_task() const { return build_panel_->build_task(); }
const std::vector<Diagnostic>& EditorApp::build_diagnostics() const { return build_panel_->build_diagnostics(); }
bool EditorApp::relaunch_requested() const { return build_panel_->relaunch_requested(); }
bool EditorApp::build_relaunch_offered() const { return build_panel_->build_relaunch_offered(); }
bool EditorApp::set_preference(const std::string& key, const Node& value) {
    return preferences_panel_->set_preference(key, value);
}

bool EditorApp::animation_record() const { return timeline_panel_->animation_record(); }
void EditorApp::edit_theme(const std::string& label, const std::function<void(Node&)>& fn,
                           const std::string& merge_key) {
    theme_editor_panel_->edit_theme(label, fn, merge_key);
}

coopa::maps::MapConfig& EditorApp::world_generator_config() { return world_generator_panel_->world_generator_config(); }
void EditorApp::world_generator_generate() { world_generator_panel_->world_generator_generate(); }
bool EditorApp::world_generator_open() const { return world_generator_panel_->world_generator_open(); }
int& EditorApp::world_generator_world_tiles() { return world_generator_panel_->world_generator_world_tiles(); }

bool EditorApp::new_ui_asset(const std::string& name, const std::string& template_id) { return ui_canvas_panel_->new_ui_asset(name, template_id); }
ObjectId EditorApp::place_ui_asset(const std::string& ui_rel, ObjectId parent) { return ui_canvas_panel_->place_ui_asset(ui_rel, parent); }
UiCanvasPanel& EditorApp::ui_workspace() { return *ui_canvas_panel_; }
NodeGraphPanel& EditorApp::graph_workspace() { return *node_graph_panel_; }
bool EditorApp::save_theme() { return theme_editor_panel_->save_theme(); }
void EditorApp::set_ui_interact(bool on) { ui_canvas_panel_->set_ui_interact(on); }
ThemeDocument& EditorApp::theme_document() { return theme_editor_panel_->theme_document(); }
imm::Box EditorApp::ui_frame() const { return ui_canvas_panel_->ui_frame(); }
bool EditorApp::ui_interacting() const { return ui_canvas_panel_->ui_interacting(); }
bool EditorApp::ui_mode() const { return ui_canvas_panel_->ui_mode(); }
std::vector<std::string> EditorApp::ui_templates() { return UiCanvasPanel::ui_templates(); }

bool EditorApp::convert_flat_tile_terrain(Node& comp) { return TileTerrainPanel::convert_flat_tile_terrain(comp); }
void EditorApp::set_terrain_mode(bool on) { terrain_panel_->set_terrain_mode(on); }
TerrainBrushSettings& EditorApp::terrain_brush() { return terrain_panel_->terrain_brush(); }
const UndoStack<TerrainPatch>& EditorApp::terrain_history() const { return terrain_panel_->terrain_history(); }
bool EditorApp::terrain_mode() const { return terrain_panel_->terrain_mode(); }
void EditorApp::set_instance_paint_mode(bool on) { instance_paint_panel_->set_instance_mode(on); }
InstanceBrushSettings& EditorApp::instance_brush() { return instance_paint_panel_->brush(); }
const UndoStack<InstancePatch>& EditorApp::instance_history() const { return instance_paint_panel_->instance_history(); }
bool EditorApp::instance_paint_mode() const { return instance_paint_panel_->instance_mode(); }
void EditorApp::save_instances() { instance_paint_panel_->save_instances_(); }
void EditorApp::edit_instance_component(const std::string& label, const std::function<void(Node&)>& fn,
                                        const std::string& merge) {
    instance_paint_panel_->instance_edit_component_(label, fn, merge);
}
std::size_t EditorApp::instance_selection_size() const { return instance_paint_panel_->selection_.size(); }
void EditorApp::turn_instance_selection(float radians) { instance_paint_panel_->turn_selection_(radians); }
void EditorApp::delete_instance_selection() { instance_paint_panel_->delete_selection_(); }
void EditorApp::tile_edit_selection(const std::string& label, const std::function<void(toy::world::TileCell&)>& edit) { tile_mode_panel_->tile_edit_selection(label, edit); }
TileSelection& EditorApp::tile_selection() { return tile_mode_panel_->tile_selection(); }
const std::vector<std::string>& EditorApp::tile_set_assets() { return tile_terrain_panel_->tile_set_assets(); }

SculptSettings& EditorApp::sculpt_settings() { return sculpt_panel_->sculpt_settings(); }
PaintSettings& EditorApp::vertex_paint_settings() { return paint_panel_->vertex_paint_settings(); }
PaintSettings& EditorApp::weight_paint_settings() { return paint_panel_->weight_paint_settings(); }
PaintSettings& EditorApp::cloth_paint_settings() { return cpaint_; }

void EditorApp::set_tile_mode(bool on) { tile_mode_panel_->set_tile_mode(on); }
TileBrushSettings& EditorApp::tile_brush() { return tile_mode_panel_->tile_brush(); }
const UndoStack<TilePatch>& EditorApp::tile_history() const { return tile_mode_panel_->tile_history(); }
bool EditorApp::tile_mode() const { return tile_mode_panel_->tile_mode(); }

bool EditorApp::create_object_asset_from_selection() { return assets_panel_->create_object_asset_from_selection(); }
std::string EditorApp::duplicate_tile_set(const std::string& rel) { return assets_panel_->duplicate_tile_set(rel); }
MirrorSettings& EditorApp::edit_symmetry() { return sculpt_panel_->edit_symmetry(); }
std::string EditorApp::edited_mesh_shader() { return paint_panel_->edited_mesh_shader(); }
bool EditorApp::loop_cut_active() const { return mesh_tools_panel_->loop_cut_active(); }
int EditorApp::loop_cut_cuts() const { return mesh_tools_panel_->loop_cut_cuts(); }

void EditorApp::add_animation_event(float time, const std::string& name) { timeline_panel_->add_animation_event(time, name); }
void EditorApp::add_animator(ObjectId id) { timeline_panel_->add_animator(id); }
const ClipModel* EditorApp::animation_clip() const { return timeline_panel_->animation_clip(); }
std::vector<std::string> EditorApp::animation_clip_sharers() { return timeline_panel_->animation_clip_sharers(); }
std::string EditorApp::animation_clip_state() const { return timeline_panel_->animation_clip_state(); }
std::string EditorApp::animation_instance_asset(ObjectId id) const { return timeline_panel_->animation_instance_asset(id); }
ObjectId EditorApp::animation_rig() const { return timeline_panel_->animation_rig(); }
bool EditorApp::animation_state_inherited(const std::string& name) const { return timeline_panel_->animation_state_inherited(name); }
std::vector<std::string> EditorApp::animation_state_names() const { return timeline_panel_->animation_state_names(); }
std::vector<std::string> EditorApp::assets_listed() { return assets_panel_->assets_listed(); }
bool EditorApp::copy_engine_asset_to_project(AssetType t, const std::string& rel) { return assets_panel_->copy_engine_asset_to_project(t, rel); }
void EditorApp::delete_animation_clip(bool keep_file) { timeline_panel_->delete_animation_clip(keep_file); }
void EditorApp::delete_selected_animation_event() { timeline_panel_->delete_selected_animation_event(); }
std::vector<std::string> EditorApp::engine_assets_listed(AssetType t) { return assets_panel_->engine_assets_listed(t); }
void EditorApp::insert_keyframes() { timeline_panel_->insert_keyframes(); }
void EditorApp::key_channel(ObjectId id, const std::string& property) { timeline_panel_->key_channel(id, property); }
bool EditorApp::keyed_now(ObjectId id, const std::string& property) const { return timeline_panel_->keyed_now(id, property); }
std::vector<std::string> EditorApp::list_assets(AssetType t) { return timeline_panel_->list_assets(t); }
void EditorApp::move_selected_animation_event(float to_time) { timeline_panel_->move_selected_animation_event(to_time); }
void EditorApp::new_animation_clip(const std::string& name) { timeline_panel_->new_animation_clip(name); }
void EditorApp::open_animation_clip(const std::string& state) { timeline_panel_->open_animation_clip(state); }
void EditorApp::open_asset(AssetType t, const std::string& item) { assets_panel_->open_asset(t, item); }
bool EditorApp::open_object_asset(const fs::path& path) { return assets_panel_->open_object_asset(path); }
ObjectId EditorApp::place_object_asset(const std::string& object_rel, std::optional<glm::vec3> at) { return assets_panel_->place_object_asset(object_rel, at); }
void EditorApp::rename_animation_clip(const std::string& to) { timeline_panel_->rename_animation_clip(to); }
void EditorApp::rename_selected_animation_event(const std::string& name) { timeline_panel_->rename_selected_animation_event(name); }
void EditorApp::select_all_keys() { timeline_panel_->select_all_keys(); }
void EditorApp::select_all_bone_keys() { timeline_panel_->select_all_bone_keys(); }
void EditorApp::delete_selected_bone_keys() { timeline_panel_->delete_selected_bone_keys(); }
void EditorApp::set_selected_bone_key_interpolation(const std::string& ease) { timeline_panel_->set_selected_bone_key_interpolation(ease); }
std::vector<float> EditorApp::bone_clip_key_times() const { return timeline_panel_->bone_clip_key_times(); }
void EditorApp::select_animation_event(int index) { timeline_panel_->select_animation_event(index); }
int EditorApp::selected_animation_event() const { return timeline_panel_->selected_animation_event(); }
void EditorApp::set_animation_record(bool on) { timeline_panel_->set_animation_record(on); }
void EditorApp::set_animation_time(float t) { timeline_panel_->set_animation_time(t); }
void EditorApp::set_asset_sort(AssetSort s, bool reverse) { assets_panel_->set_asset_sort(s, reverse); }
void EditorApp::set_asset_tag_filter(const std::vector<std::string>& tags, bool match_all) { assets_panel_->set_asset_tag_filter(tags, match_all); }
void EditorApp::set_asset_tags(AssetType t, const std::string& rel, const std::vector<std::string>& tags) { assets_panel_->set_asset_tags(t, rel, tags); }
void EditorApp::set_object_transform(ObjectId id, const glm::vec3& p, const glm::vec3& r, const glm::vec3& s) { timeline_panel_->set_object_transform(id, p, r, s); }
void EditorApp::set_selected_key_interpolation(const std::string& ease) { timeline_panel_->set_selected_key_interpolation(ease); }
void EditorApp::set_show_engine_assets(bool on) { assets_panel_->set_show_engine_assets(on); }
void EditorApp::set_timeline_rest_pose(bool on) { timeline_panel_->set_timeline_rest_pose(on); }
bool EditorApp::show_engine_assets() const { return assets_panel_->show_engine_assets(); }
void EditorApp::show_timeline() { timeline_panel_->show_timeline(); }

void EditorApp::open_preferences(const std::string& category) { preferences_panel_->open_preferences(category); }

bool EditorApp::add_hair_to_selection() {
    const ObjectId id = doc_.primary();
    const Node* obj = id ? doc_.find(id) : nullptr;
    if (!obj || playing()) return false;
    if (object_mesh_key_(instances_panel_->effective_(*obj)).empty()) {
        log_error("Add Hair: select the mesh the hair grows from (a head, a scalp cap, a body)");
        return false;
    }
    if (doc_.find_component(id, "Hair") >= 0) {
        log_info("Add Hair: this object already grows hair -- shape it in the Hair component");
        return false;
    }
    apply_(doc_.add_component(id, default_component("Hair")));
    log_info("Add Hair: " + timeline_panel_->anim_name_of_(id, "the object") +
             " grows a groom from its faces. Shape it in the Hair component; Add Guide there draws a guide curve.");
    return true;
}

bool EditorApp::make_garment_from_selection() { return weights_panel_->make_garment_from_selection(); }

void EditorApp::preview_cloth_simulation(bool on) {
    if (on && interaction_mode() != InteractionMode::Object) set_interaction_mode(InteractionMode::Object);
    cloth_preview_ = on;
    queue_rebuild_();
    log_info(on ? "Cloth Simulation: garments simulate in the editor (viewport overlays turn it off)"
                : "Cloth Simulation: off");
}

bool EditorApp::bind_selection_to_rig(BindWeights kind) { return weights_panel_->bind_selection_to_rig(kind); }
bool EditorApp::bind_targets(ObjectId& skin, ObjectId& rig) { return weights_panel_->bind_targets(skin, rig); }
void EditorApp::close_world_generator() { world_generator_panel_->close_world_generator(); }
void EditorApp::open_world_generator(ObjectId id) { world_generator_panel_->open_world_generator(id); }
std::uint64_t EditorApp::world_generator_preview_serial() const { return world_generator_panel_->world_generator_preview_serial(); }


EditorState EditorApp::take_state() {
    EditorState s;
    s.scene = std::move(doc_);
    s.shading = shading_;
    s.cam_focus = camera_.focus;
    s.cam_yaw = camera_.yaw_deg;
    s.cam_pitch = camera_.pitch_deg;
    s.cam_distance = camera_.distance;
    s.config = std::move(config_);
    return s;
}

void EditorApp::show_document_view() { set_view_(doc_.is_object_asset() ? AssetType::Object : AssetType::Scene); active_path_ = doc_.path(); }

bool EditorApp::set_theme(const std::string& id) {
    if (!load_theme_(id)) return false;
    Node prefs = Project::load_prefs();
    prefs["theme"] = Node(id);
    Project::save_prefs(prefs);
    return true;
}

std::optional<imm::Box> EditorApp::test_rect(const std::string& name) const {
    auto it = test_rects_.find(name);
    if (it == test_rects_.end()) return std::nullopt;
    return it->second;
}

std::optional<imm::Box> EditorApp::outliner_eye_rect(ObjectId id) const {
    auto it = eye_rects_.find(id);
    if (it == eye_rects_.end()) return std::nullopt;
    return it->second;
}

void EditorApp::toggle_proportional() {
    proportional_.enabled = !proportional_.enabled;
    log_info(std::string("Proportional Editing ") + (proportional_.enabled ? "on" : "off"));
}

void EditorApp::cycle_proportional_falloff() {
    proportional_.falloff = static_cast<Falloff>((static_cast<int>(proportional_.falloff) + 1) % kFalloffCount);
    log_info(std::string("Proportional Falloff: ") + falloff_name(proportional_.falloff));
}

Node EditorApp::shown_component(ObjectId id, const std::string& type) const { Node c; instances_panel_->shown_component_(id, type, c); return c; }

void EditorApp::revert_override_field(ObjectId id, const std::string& type, const std::string& key) {
    Node m = Node::mapping(); m["type"] = Node(type); instances_panel_->revert_override_field_(id, m, key);
}

void EditorApp::apply_component_to_asset(ObjectId id, const std::string& type) {
    Node m = Node::mapping(); m["type"] = Node(type); instances_panel_->apply_component_to_asset_(id, m);
}

bool EditorApp::has_unsaved() const {
    return doc_.dirty() || (mesh_.open() && mesh_.dirty()) || (material_.open() && material_.dirty()) ||
           (game_theme_.open() && game_theme_.dirty()) || (graph_doc_.open() && graph_doc_.dirty()) ||
           config_.dirty();
}

bool EditorApp::request_close() {
    if (!has_unsaved() || force_quit_) return true;
    confirm_unsaved_([this] { force_quit_ = true; quit_ = true; });
    return false;
}

void EditorApp::new_scene() {
    stop();
    doc_.reset("untitled");
    Node starter = Project::default_scene_node("untitled");
    for (const auto& o : starter.at("scene").at("root_objects").as_seq()) {
        Node copy = o;
        doc_.add_object(copy, 0, -1, "New Scene");
    }
    doc_.undo_stack().clear();
    rebuild_scene_();
    frame_all();
}

bool EditorApp::open_scene(const fs::path& path) {
    if (assets_panel_->refuse_engine_asset_(path)) return false;   // toyengine's scenes are read-only here
    stop();
    try {
        doc_.load(path);
    } catch (const std::exception& e) {
        log_error(std::string("Open failed: ") + e.what());
        return false;
    }
    if (doc_.is_object_asset()) { return assets_panel_->open_object_asset(path); }
    // A scene opened fresh reads its terrains from disk (dropping any unsaved strokes of a
    // previous visit), and their history goes with them.
    terrain_panel_->exit_terrain_mode_();
    terrain_panel_->terrain_undo_.clear();
    tile_mode_panel_->exit_tile_mode_();
    tile_mode_panel_->tile_undo_.clear();
    instance_paint_panel_->instance_undo_.clear();
    tile_mode_panel_->tile_regen_data_.reset();
    toy::world::TerraStore::instance().clear();
    // Painted instances are shared through their own store, keyed by file, for the same reason
    // the two above are: the editor re-parses components constantly and must not lose records.
    toy::instance::InstanceSetStore::instance().clear();
    set_view_(AssetType::Scene);
    active_path_ = path;
    sync_.fallback_path = path;
    rebuild_scene_();
    frame_all();
    log_info("Opened " + project_.relative(path));
    return true;
}

bool EditorApp::save_scene() {
    if (doc_.path().empty()) { save_scene_as_dialog_(); return false; }
    return save_scene_as(doc_.path());
}

bool EditorApp::save_scene_as(const fs::path& path) {
    if (active_type_ == AssetType::UI) ui_canvas_panel_->ui_store_editor_extras_();
    try {
        doc_.save(path);
        terrain_panel_->save_terrains_();   // heightmaps and paint layers live in their own files
        tile_mode_panel_->save_tile_maps_();  // ...and tile terrains' tiles in theirs
        instance_paint_panel_->save_instances_();  // ...and painted instances in theirs
        sync_.fallback_path = path;
        // Instances elsewhere override this asset's parts by name: follow any renames.
        if (doc_.is_object_asset() && active_type_ == AssetType::Object) instances_panel_->follow_asset_renames_(path);
        project_.refresh();
        log_info("Saved " + project_.relative(path));
        return true;
    } catch (const std::exception& e) {
        log_error(std::string("Save failed: ") + e.what());
        return false;
    }
}

ObjectId EditorApp::create_primitive(const std::string& primitive, ObjectId parent) {
    std::string key = primitive;
    std::transform(key.begin(), key.end(), key.begin(), ::tolower);
    for (char& c : key) if (c == ' ') c = '_';
    // A file of its own per object: Edit Mode edits the file, so two objects sharing one would
    // be edited together.
    const std::string object_name = doc_.unique_name(key, parent);
    fs::path mesh_path = project_.assets() / "meshes" / (key + ".yaml");
    for (int i = 1; coopa::yaml::document_exists(mesh_path); ++i) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "_%03d", i);
        mesh_path = project_.assets() / "meshes" / (key + buf + ".yaml");
    }
    key = mesh_path.stem().string();
    try {
        coopa::yaml::save_document(mesh_path, mesh_to_node(make_primitive(primitive)));
        project_.refresh();
    } catch (const std::exception& e) {
        log_error(std::string("Could not write mesh: ") + e.what());
    }
    Node obj = doc_.make_object(object_name);
    set_object_position_(obj, spawn_point_());
    Node mr = default_component("MeshRenderer");
    mr["mesh_path"] = Node(key);
    obj["components"].as_seq().push_back(mr);
    const ObjectId id = doc_.add_object(obj, parent, -1, "Create " + primitive);
    after_structure_change_(id);
    // Adjust Last Operation: the primitive's parameters (sizes, subdivisions...).
    LastOp op;
    op.kind = LastOp::Kind::AddObjectPrimitive;
    op.object = id;
    op.prim = PrimitiveParams::defaults(primitive);
    op.doc_revision_after = doc_.undo_revision();
    last_op_ = op;
    return id;
}

ObjectId EditorApp::create_character(const std::string& base_name) {
    const std::string name = doc_.unique_name(base_name.empty() ? std::string("character") : base_name, 0);
    auto unique_file = [&](const char* dir) {
        fs::path p = project_.assets() / dir / (name + ".yaml");
        for (int i = 1; coopa::yaml::document_exists(p); ++i) {
            char buf[16];
            std::snprintf(buf, sizeof(buf), "_%03d", i);
            p = project_.assets() / dir / (name + buf + ".yaml");
        }
        return p;
    };
    const fs::path mesh_path = unique_file("meshes");
    const fs::path rig_path = unique_file("rigs");
    CharacterBase base = build_character_base();
    base.rig.name = rig_path.stem().string();
    try {
        fs::create_directories(mesh_path.parent_path());
        fs::create_directories(rig_path.parent_path());
        coopa::yaml::save_document(mesh_path, mesh_to_node(base.mesh));
        coopa::yaml::save_document(rig_path, base.rig.to_node());
        project_.refresh();
    } catch (const std::exception& e) {
        log_error(std::string("Could not write the character: ") + e.what());
        return 0;
    }

    exit_mesh_mode_();
    exit_pose_mode_();
    exit_rig_edit_mode_();
    Node root = doc_.make_object(name);
    set_object_position_(root, spawn_point_());
    Node rig = Node::mapping();
    rig["type"] = Node(std::string("Rig"));
    rig["rig"] = Node(project_.relative(rig_path));
    root["components"].as_seq().push_back(rig);
    root["components"].as_seq().push_back(default_component("SkeletalAnimator"));
    const ObjectId id = doc_.add_object(root, 0, -1, "Create Character");

    Node body = doc_.make_object("body");
    // The MeshRenderer carries the material alone; the mesh is the SkinnedMeshRenderer's.
    Node renderer = default_component("MeshRenderer");
    erase_key(renderer, "mesh_path");
    body["components"].as_seq().push_back(renderer);
    Node skin = default_component("SkinnedMeshRenderer");
    skin["mesh_path"] = Node(mesh_path.stem().string());
    body["components"].as_seq().push_back(skin);
    doc_.add_object(body, id, -1, "Create Character");
    after_structure_change_(id);

    LastOp op;
    op.kind = LastOp::Kind::AddCharacter;
    op.object = id;
    op.character_mesh = mesh_path;
    op.character_rig = rig_path;
    op.doc_revision_after = doc_.undo_revision();
    last_op_ = op;
    return id;
}

ObjectId EditorApp::create_empty(ObjectId parent) {
    Node obj = doc_.make_object(doc_.unique_name("empty", parent));
    set_object_position_(obj, parent ? glm::vec3(0.0f) : spawn_point_());
    const ObjectId id = doc_.add_object(obj, parent, -1, "Create Empty");
    after_structure_change_(id);
    return id;
}

ObjectId EditorApp::create_with_component(const std::string& type, const std::string& name, ObjectId parent) {
    Node obj = doc_.make_object(doc_.unique_name(snake_case(name), parent));
    set_object_position_(obj, spawn_point_() + glm::vec3(0, 0, type == "Camera" ? 2.0f : 3.0f));
    obj["components"].as_seq().push_back(default_component(type));
    const ObjectId id = doc_.add_object(obj, parent, -1, "Create " + name);
    after_structure_change_(id);
    return id;
}

ObjectId EditorApp::create_armature() {
    Node obj = doc_.make_object(doc_.unique_name("armature", 0));
    set_object_position_(obj, spawn_point_());
    const ObjectId id = doc_.add_object(obj, 0, -1, "Create Armature");
    after_structure_change_(id);
    // Open the mode by HAND rather than through enter_rig_edit_mode_: that reloads the document
    // from the object's Rig component, which does not exist in the LIVE scene until the next
    // rebuild -- so re-entering here would throw away the bone we are about to seed. Instead the
    // mode is opened directly on a fresh one-bone model, and rig_edit_save_ writes both the
    // rigs/<name>.yaml and the Rig component that makes the object editable from then on.
    exit_mesh_mode_();
    exit_pose_mode_();
    exit_rig_edit_mode_();
    rig_edit_object_ = id;
    rig_edit_ = RigDocument{};   // rig_edit_save_ names the model after the object itself
    rig_edit_sel_ = toy::editor::rig_sel::RigSelection{};
    rig_edit_modal_.cancel();
    rig_edit_.model.add_bone("bone", -1, glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, 0.3f));
    rig_edit_.dirty = true;
    rig_edit_save_();
    select_rig_bone(0);
    return id;
}

std::vector<ObjectId> EditorApp::own_selection_() {
    std::vector<ObjectId> out;
    for (ObjectId id : doc_.selection()) if (!doc_.is_inherited(id)) out.push_back(id);
    if (out.size() != doc_.selection().size()) log_warn("Parts of an object asset stay: open the asset to delete or copy them (or Revert their overrides)");
    return out;
}

void EditorApp::delete_selected() {
    if (doc_.selection().empty()) return;
    apply_(doc_.delete_objects(own_selection_()));
}

void EditorApp::duplicate_selected() {
    if (doc_.selection().empty()) return;
    const auto own = own_selection_();
    if (own.empty()) return;
    auto ids = doc_.duplicate_objects(own);
    doc_.clear_selection();
    for (ObjectId id : ids) doc_.select(id, true);
    queue_rebuild_();
}

EditorApp::UndoTarget EditorApp::undo_target_() const {
    // First: Rig Edit owns the whole viewport while it is open, and without this Ctrl+Z falls
    // through to the SCENE -- which can delete the very object being edited out from under it.
    if (rig_edit_mode_() && rig_edit_.open()) return UndoTarget::RigEdit;
    // Pose Mode on a Rig: its own timeline of pose and key edits, for the same reason.
    if (pose_rig_component_() && (!pose_undo_steps_.empty() || !pose_redo_steps_.empty())) return UndoTarget::Pose;
    if ((mesh_edit_view_() || paint_panel_->in_brush_mode_()) && mesh_.open()) return UndoTarget::Mesh;
    // The Timeline's clip: while the panel is under the mouse, or while recording keys.
    if (anim_clip_.open() && show_bottom_ && bottom_view_ == 1 && (timeline_hovered_ || anim_record_)) return UndoTarget::Clip;
    if (active_type_ == AssetType::Material && material_.open()) return UndoTarget::Material;
    // Without this a Ctrl+Z in the graph workspace undoes the open SCENE instead.
    if (active_type_ == AssetType::NodeGraph && graph_doc_.open()) return UndoTarget::NodeGraph;
    if (prop_tab_ == PropTab::Theme && game_theme_.open() && properties_hovered_) return UndoTarget::Theme;
    const bool config_tab = prop_tab_ == PropTab::Render || prop_tab_ == PropTab::Output || prop_tab_ == PropTab::World;
    // Settings rows edit config.yaml or the scene's overrides: undo whichever changed last.
    if (properties_hovered_ && config_tab) return settings_edit_was_scene_ ? UndoTarget::Scene : UndoTarget::Config;
    return UndoTarget::Scene;
}

void EditorApp::undo() {
    switch (undo_target_()) {
        case UndoTarget::Mesh: mesh_.do_undo(); break;
        case UndoTarget::Material: material_.do_undo(); refresh_material_preview_(); break;
        case UndoTarget::NodeGraph: graph_doc_.do_undo(); node_graph_panel_->refresh_from_document(); break;
        case UndoTarget::Theme: game_theme_.do_undo(); theme_editor_panel_->theme_changed_(); break;
        case UndoTarget::Config: config_.do_undo(); apply_config_live(); break;
        case UndoTarget::Scene: scene_undo_(); break;
        case UndoTarget::Clip:
            if (const ClipModel* m = anim_clip_.undo.undo()) { anim_clip_.model = *m; timeline_panel_->anim_save_clip_(); anim_sel_keys_.clear(); anim_sel_event_ = -1; }
            break;
        case UndoTarget::RigEdit: rig_edit_.do_undo(); rig_edit_validate_selection_(); break;
        case UndoTarget::Pose: pose_undo_(false); break;
    }
}

void EditorApp::redo() {
    switch (undo_target_()) {
        case UndoTarget::Mesh: mesh_.do_redo(); break;
        case UndoTarget::Material: material_.do_redo(); refresh_material_preview_(); break;
        case UndoTarget::NodeGraph: graph_doc_.do_redo(); node_graph_panel_->refresh_from_document(); break;
        case UndoTarget::Theme: game_theme_.do_redo(); theme_editor_panel_->theme_changed_(); break;
        case UndoTarget::Config: config_.do_redo(); apply_config_live(); break;
        case UndoTarget::Scene: scene_redo_(); break;
        case UndoTarget::Clip:
            if (const ClipModel* m = anim_clip_.undo.redo()) { anim_clip_.model = *m; timeline_panel_->anim_save_clip_(); anim_sel_keys_.clear(); anim_sel_event_ = -1; }
            break;
        case UndoTarget::RigEdit: rig_edit_.do_redo(); rig_edit_validate_selection_(); break;
        case UndoTarget::Pose: pose_undo_(true); break;
    }
}

void EditorApp::scene_undo_() {
    if (playing()) return;
    uint64_t best = doc_.undo_stack().top_undo_seq();
    fs::path mesh_path;
    if (mesh_.scene_owned && mesh_.undo.top_undo_seq() > best) { best = mesh_.undo.top_undo_seq(); mesh_path = mesh_.path; }
    for (const auto& [p, d] : parked_meshes_) {
        if (d.scene_owned && d.undo.top_undo_seq() > best) { best = d.undo.top_undo_seq(); mesh_path = p; }
    }
    // Terrain strokes (Terrain Mode), tile edits (Tile Mode) and painted instances (Instance
    // Paint Mode) share this one timeline: whichever stack's newest step is the newest overall
    // goes first, so Ctrl Z walks back through the work in the order it was done.
    const uint64_t terrain_seq = terrain_panel_->terrain_undo_.top_undo_seq();
    const uint64_t tile_seq = tile_mode_panel_->tile_undo_.top_undo_seq();
    const uint64_t inst_seq = instance_paint_panel_->instance_undo_.top_undo_seq();
    if (inst_seq > best && inst_seq > terrain_seq && inst_seq > tile_seq) {
        instance_paint_panel_->instance_apply_undo_(false);
        return;
    }
    if (tile_seq > best && tile_seq > terrain_seq) { tile_mode_panel_->tile_apply_undo_(false); return; }
    if (terrain_seq > best) { terrain_panel_->terrain_apply_undo_(false); return; }
    if (best == 0) return;
    if (mesh_path.empty()) { doc_.undo(); queue_rebuild_(); return; }
    if (!activate_scene_mesh_(mesh_path)) return;
    mesh_.do_undo();
    commit_scene_mesh_();
}

void EditorApp::scene_redo_() {
    if (playing()) return;
    uint64_t best = 0;
    bool scene = false;
    fs::path mesh_path;
    auto consider = [&](uint64_t seq, bool is_scene, const fs::path& p) {
        if (seq != 0 && (best == 0 || seq < best)) { best = seq; scene = is_scene; mesh_path = p; }
    };
    if (doc_.undo_stack().redo_fresh()) consider(doc_.undo_stack().top_redo_seq(), true, {});
    if (mesh_.scene_owned && mesh_.undo.redo_fresh()) consider(mesh_.undo.top_redo_seq(), false, mesh_.path);
    for (const auto& [p, d] : parked_meshes_) {
        if (d.scene_owned && d.undo.redo_fresh()) consider(d.undo.top_redo_seq(), false, p);
    }
    // The three brush-mode stacks redo in the same order: the OLDEST undone step first, so redo
    // retraces exactly the path undo took. `consider` already holds the oldest of the document
    // and mesh stacks, so each of these only has to beat that and each other.
    struct SideStack {
        uint64_t seq;
        std::function<void()> apply;
    };
    std::vector<SideStack> sides;
    if (terrain_panel_->terrain_undo_.redo_fresh()) {
        sides.push_back({terrain_panel_->terrain_undo_.top_redo_seq(),
                         [this]() { terrain_panel_->terrain_apply_undo_(true); }});
    }
    if (tile_mode_panel_->tile_undo_.redo_fresh()) {
        sides.push_back({tile_mode_panel_->tile_undo_.top_redo_seq(),
                         [this]() { tile_mode_panel_->tile_apply_undo_(true); }});
    }
    if (instance_paint_panel_->instance_undo_.redo_fresh()) {
        sides.push_back({instance_paint_panel_->instance_undo_.top_redo_seq(),
                         [this]() { instance_paint_panel_->instance_apply_undo_(true); }});
    }
    const SideStack* oldest = nullptr;
    for (const SideStack& side : sides) {
        if (side.seq != 0 && (oldest == nullptr || side.seq < oldest->seq)) oldest = &side;
    }
    if (oldest != nullptr && (best == 0 || oldest->seq < best)) {
        oldest->apply();
        return;
    }
    if (best == 0) return;
    if (scene) { doc_.redo(); queue_rebuild_(); return; }
    if (!activate_scene_mesh_(mesh_path)) return;
    mesh_.do_redo();
    commit_scene_mesh_();
}

bool EditorApp::activate_scene_mesh_(const fs::path& path) {
    if (mesh_.open() && mesh_.path == path) return true;
    try { switch_mesh_doc_(path); } catch (const std::exception& e) { log_error(e.what()); return false; }
    mesh_.scene_owned = true;
    return true;
}

void EditorApp::shade_selected_(bool smooth) {
    if (playing() || asset_view_() || edit_object_) return;
    std::set<fs::path> done;
    for (ObjectId id : doc_.selection()) {
        const Node* obj = doc_.find(id);
        const std::string key = obj ? object_mesh_key_(instances_panel_->effective_(*obj)) : std::string();
        if (key.empty()) continue;
        const fs::path path = resolve_mesh_key_(key);
        if (!done.insert(path).second || !coopa::yaml::document_exists(path) || assets_panel_->refuse_engine_asset_(path)) continue;
        if (!activate_scene_mesh_(path)) continue;
        mesh_.edit(smooth ? "Shade Smooth" : "Shade Flat", [smooth](EditMesh& m, MeshSelection&) {
            set_smooth(m, MeshSelection{}, smooth);   // the whole mesh, whatever Edit Mode had selected
        });
        commit_scene_mesh_();
    }
}

void EditorApp::commit_scene_mesh_() {
    if (!edit_object_) save_mesh();
    force_scene_push_ = true;
    mesh_cache_.clear();
    ++mesh_cache_epoch_;
    mesh_resolve_cache_.clear();
    stats_cache_.clear();   // mesh totals may have changed
}

void EditorApp::park_mesh_doc_() {
    if (mesh_.open() && mesh_.dirty() && !mesh_.path.empty()) save_mesh();
    if (mesh_.open() && !mesh_.path.empty()) {
        const fs::path p = mesh_.path;
        parked_order_.erase(std::remove(parked_order_.begin(), parked_order_.end(), p), parked_order_.end());
        parked_meshes_.erase(p);
        parked_meshes_.emplace(p, std::move(mesh_));
        parked_order_.push_back(p);
        while (parked_order_.size() > kMaxParkedMeshes) {
            parked_meshes_.erase(parked_order_.front());
            parked_order_.erase(parked_order_.begin());
        }
    }
    mesh_ = MeshDocument{};
}

void EditorApp::switch_mesh_doc_(const fs::path& path) {
    if (mesh_.open() && mesh_.path == path) return;
    park_mesh_doc_();
    auto it = parked_meshes_.find(path);
    if (it != parked_meshes_.end()) {
        std::error_code ec;
        const auto now = fs::last_write_time(coopa::yaml::resolve_variant(path), ec);
        if (!ec && now == it->second.file_time) {
            mesh_ = std::move(it->second);
            ++mesh_.geometry_revision;
        }
        parked_meshes_.erase(it);
        parked_order_.erase(std::remove(parked_order_.begin(), parked_order_.end(), path), parked_order_.end());
        if (mesh_.open() && mesh_.path == path) return;
    }
    mesh_.load(path);
}

void EditorApp::frame_selected() {
    if (active_type_ == AssetType::UI) { ui_canvas_panel_->ui_frame_selection_(); return; }
    if (active_type_ == AssetType::NodeGraph) { node_graph_panel_->frame_selection(); return; }
    glm::vec3 lo(1e30f), hi(-1e30f);
    bool any = false;
    if (mesh_edit_view_() && mesh_.open()) {
        const glm::mat4 w = mesh_world_();
        const auto vs = mesh_.selection.affected_vertices(mesh_.mesh);
        auto add = [&](const glm::vec3& p) { const glm::vec3 q(w * glm::vec4(p, 1.0f)); lo = glm::min(lo, q); hi = glm::max(hi, q); };
        if (vs.empty()) for (const auto& p : mesh_.mesh.positions) add(p);
        else for (uint32_t v : vs) add(mesh_.mesh.positions[v]);
        any = true;
    } else {
        for (ObjectId id : doc_.selection()) any |= object_bounds_(id, lo, hi);
    }
    if (any) camera_.frame(lo, hi);
    else frame_all();
}

void EditorApp::frame_all() {
    if (active_type_ == AssetType::UI) { ui_canvas_panel_->ui_fit_ = true; return; }
    if (active_type_ == AssetType::NodeGraph) { node_graph_panel_->frame_all(); return; }
    glm::vec3 lo(1e30f), hi(-1e30f);
    bool any = false;
    if (asset_view_()) {
        if (active_type_ == AssetType::Mesh) mesh_.mesh.bounds(lo, hi);
        else if (active_type_ == AssetType::Texture) { lo = glm::vec3(-0.55f, -0.55f, 0.0f); hi = glm::vec3(0.55f, 0.55f, 0.0f); }
        else { lo = glm::vec3(-0.6f, -0.6f, -0.1f); hi = glm::vec3(0.6f, 0.6f, 1.1f); }
        any = true;
    } else {
        for (ObjectId id : doc_.all_ids()) {
            const bool got = object_bounds_(id, lo, hi, /*meshes_only=*/true);
            auto* lv = sync_.live(id);
            log_info("FRAMEDBG id=" + std::to_string(static_cast<unsigned long long>(id)) +
                     " got=" + std::to_string(got ? 1 : 0) + " live=" + std::to_string(lv ? 1 : 0) +
                     " terrain=" + std::to_string((lv && lv->get_component<toy::world::TerrainComponent>()) ? 1 : 0));
            any |= got;
        }
    }
    log_info("FRAMEDBG any=" + std::to_string(any ? 1 : 0) + " diag=" + std::to_string(glm::length(hi - lo)));
    if (any && glm::length(hi - lo) < 1e5f) camera_.frame(lo, hi);
}

void EditorApp::play() {
    if (playing() || active_type_ != AssetType::Scene) return;   // play runs the open scene
    exit_mesh_mode_();   // the play scene is built from the document; isolation stays in the editor
    deferred_.push_back([this] {
        const std::string anchor = (doc_.path().empty() ? sync_.fallback_path : doc_.path()).string();
        try {
            engine_.assets().reload_changed();   // clip files the Timeline wrote since they were loaded
            coopa::scene::Scene scene = coopa::scene::SceneLoader::load_from_node(doc_.node(), anchor);
            play_scene_ = &engine_.push_scene(std::move(scene), true, doc_.scene_settings());
            engine_.set_edit_mode(false);
            play_scene_->set_simulating(true);
            // The editor builds the scene straight from the open document rather than loading it
            // from a file, so load_scene_async()'s own cover never applies here -- begin_scene_
            // warmup() is the entry point written for exactly this case (see its doc comment).
            // The cover sits at overlay order 50, in_display_rect=true, so it covers the viewport
            // and not the editor chrome.
            engine_.begin_scene_warmup(engine_.loading_options(doc_.scene_settings()));
            // The editor viewport camera held main while the scene started, so hand it to the
            // scene's `main: true` camera (else its first camera), as a standalone run would.
            coopa::gfx::engine::components::CameraComponent* game_cam = nullptr;
            for (auto* c : play_scene_->get_components<coopa::gfx::engine::components::CameraComponent>())
                if (!game_cam || (c->is_main && !game_cam->is_main)) game_cam = c;
            if (game_cam) game_cam->make_main();
            // The game runs, but gets no input until the viewer is clicked (Esc releases).
            set_game_focus_(false);
            log_info("Play  (click the viewer to control the game, Esc to release)");
        } catch (const std::exception& e) {
            play_scene_ = nullptr;
            log_error(std::string("Play failed: ") + e.what());
        }
    });
}

void EditorApp::stop() {
    if (!play_scene_) return;
    set_game_focus_(false);
    engine_.audio().resume_all();   // a paused game's audio must not stay frozen
    engine_.audio().stop_all();
    engine_.remove_scene(play_scene_);
    play_scene_ = nullptr;
    engine_.set_edit_mode(true);          // releases the cursor if the game still held it
    // Back to the engine default (edit mode drives nothing anyway). After set_edit_mode():
    // before it, this would re-capture the cursor for the still-active play scene's camera.
    engine_.set_game_input_focus(true);
    if (sync_.scene()) engine_.activate_scene(sync_.scene());
    camera_.make_main();
    log_info("Stop");
}

void EditorApp::set_shading(Shading s) {
    shading_ = s;
    apply_shading_();
}

void EditorApp::set_view_(AssetType t) {
    const bool was_asset = asset_view_();
    shading_by_type_[static_cast<int>(active_type_)] = shading_;
    if (edit_object_ || mode_ != InteractionMode::Object) exit_mesh_mode_();
    if (t != AssetType::UI && ui_canvas_panel_->ui_interact_) ui_canvas_panel_->ui_set_interact_(false);
    active_type_ = t;
    set_shading(shading_by_type_[static_cast<int>(t)]);
    prop_tab_ = t == AssetType::Material ? PropTab::Material : t == AssetType::Mesh ? PropTab::Data
              : t == AssetType::UI ? PropTab::Object
              : t == AssetType::NodeGraph ? PropTab::Graph : PropTab::Tool;
    const bool now_asset = asset_view_();
    if (was_asset != now_asset) {
        // The asset preview and the scene each keep their own view.
        gizmo_ = Gizmo{};
        CameraPose& out = was_asset ? asset_pose_ : scene_pose_;
        const CameraPose& in = now_asset ? asset_pose_ : scene_pose_;
        out = {camera_.focus, camera_.yaw_deg, camera_.pitch_deg, camera_.distance, camera_.ortho, true};
        if (in.valid && !now_asset) {
            camera_.focus = in.focus; camera_.yaw_deg = in.yaw; camera_.pitch_deg = in.pitch;
            camera_.distance = in.distance; camera_.ortho = in.ortho; camera_.auto_ortho = false;
            camera_.apply();
        }
    }
    deferred_.push_back([this] { ensure_active_scene_(); });
}

bool EditorApp::open_mesh(const fs::path& path) {
    try {
        switch_mesh_doc_(path);
        mesh_.scene_owned = false;
    } catch (const std::exception& e) {
        log_error(std::string("Open mesh failed: ") + e.what());
        return false;
    }
    set_view_(AssetType::Mesh);
    active_path_ = path;
    uploaded_revision_ = 0;
    deferred_.push_back([this] { assets_panel_->ensure_preview_(); frame_all(); });
    log_info("Opened mesh " + project_.relative(path) + " (Tab: Edit Mode)");
    return true;
}

void EditorApp::new_mesh(const std::string& primitive) {
    std::string key = primitive;
    std::transform(key.begin(), key.end(), key.begin(), ::tolower);
    for (char& c : key) if (c == ' ') c = '_';
    exit_mesh_mode_();
    park_mesh_doc_();
    mesh_.reset(make_primitive(primitive), unique_asset_name_(assets_panel_->new_asset_dir_("meshes"), key));
    if (!creating_tags_.empty()) mesh_.path = project_.assets() / assets_panel_->new_asset_dir_("meshes") / (mesh_.name + ".yaml");
    set_view_(AssetType::Mesh);
    active_path_.clear();
    uploaded_revision_ = 0;
    deferred_.push_back([this] { assets_panel_->ensure_preview_(); frame_all(); });
}

bool EditorApp::save_mesh() {
    if (!mesh_.open()) return false;
    if (mesh_.path.empty()) mesh_.path = project_.assets() / assets_panel_->new_asset_dir_("meshes") / (mesh_.name + ".yaml");
    try {
        fs::create_directories(mesh_.path.parent_path());
        mesh_.save();
        project_.refresh();
        // Every user of the file -- render meshes, MeshColliders, water sources -- re-reads
        // it now, not a hot-reload poll later: a Play started this frame must not build its
        // scene from the previous version.
        engine_.assets().reload_changed();
        log_info("Saved mesh " + project_.relative(mesh_.path));
        if (coopa::yaml::document_exists(fs::path(mesh_.path).replace_extension(".lod.yaml"))) {
            log_warn("This mesh has a .lod.yaml sidecar: its simplified LODs regenerate at load, "
                     "but hand-authored LOD meshes may be stale.");
        }
        mesh_cache_.clear();
        ++mesh_cache_epoch_;
    mesh_resolve_cache_.clear();
    stats_cache_.clear();   // mesh totals may have changed
        return true;
    } catch (const std::exception& e) {
        log_error(std::string("Save mesh failed: ") + e.what());
        return false;
    }
}

bool EditorApp::open_material(const fs::path& path) {
    // Referenced by its short form (no tag folders): found by name wherever it's tagged.
    const std::string ref = strip_yaml_ext(short_ref(project_.relative(path)));
    try {
        material_.load(path, ref);
    } catch (const std::exception& e) {
        log_error(std::string("Open material failed: ") + e.what());
        return false;
    }
    set_view_(AssetType::Material);
    active_path_ = path;
    uploaded_revision_ = 0;
    deferred_.push_back([this] { assets_panel_->ensure_preview_(); refresh_material_preview_(); frame_all(); });
    log_info("Opened material " + ref);
    return true;
}

bool EditorApp::create_material(const std::string& name, const Node& from) {
    const std::string dir = assets_panel_->new_asset_dir_("materials");
    const std::string n = unique_asset_name_(dir, name);
    const fs::path path = project_.assets() / dir / (n + ".yaml");
    Node m = from.is_mapping() ? from : Node::mapping();
    erase_key(m, "base");
    if (m.size() == 0) {
        m["albedo"] = make_color(glm::vec3(0.8f));
        m["metallic"] = make_float(0.0);
        m["roughness"] = make_float(0.5);
    }
    try {
        fs::create_directories(path.parent_path());
        coopa::yaml::save_document(path, m);
        project_.refresh();
    } catch (const std::exception& e) {
        log_error(std::string("Create material failed: ") + e.what());
        return false;
    }
    return open_material(path);
}

bool EditorApp::save_material() {
    if (!material_.open()) return false;
    try {
        material_.save();
        log_info("Saved material " + material_.ref);
        queue_rebuild_();   // every renderer referencing it re-parses
        return true;
    } catch (const std::exception& e) {
        log_error(std::string("Save material failed: ") + e.what());
        return false;
    }
}

void EditorApp::set_scene_setting(const std::string& section, const std::string& key, const Node* value) {
    if (value && (section == "render" || section == "physics")) {
        // Back to the project's value: no override left (as a row edit does).
        for (const auto& groups : {render_settings_groups(), project_settings_groups()}) {
            for (const auto& g : groups) {
                if (g.has_toggle() && g.toggle.key == key && equals_project_value_(g.toggle, config_.section(section), *value)) value = nullptr;
                for (const auto& f : g.fields) {
                    if (value && f.key == key && equals_project_value_(f, config_.section(section), *value)) value = nullptr;
                }
            }
        }
    }
    settings_edit_was_scene_ = true;
    apply_(doc_.set_scene_setting(section, key, value, (value ? "Override " : "Revert ") + section + "." + key));
}

void EditorApp::apply_config_live() {
    engine_.set_config_source(config_.node, apply_editor_render_overrides);
    if (coopa::scene::Scene* s = sync_.scene()) engine_.set_scene_settings(*s, doc_.scene_settings());
    refresh_config_debug_view_();
}

void EditorApp::refresh_config_debug_view_() {
    // The viewport shading mode owns the live debug_view while the editor runs.
    coopa::scene::Scene* s = sync_.scene();
    config_base_debug_view_ = s ? engine_.scene_config(*s).render.debug_view
                                : core::AppConfig::from_node(config_.node).render.debug_view;
    apply_shading_();
}

bool EditorApp::save_config() {
    try {
        config_.save();
        log_info("Saved config.yaml");
        return true;
    } catch (const std::exception& e) {
        log_error(std::string("Save config failed: ") + e.what());
        return false;
    }
}

PackageReport EditorApp::package(const fs::path& out_dir, bool keep_yaml) {
    PackageOptions opt;
    opt.out_dir = out_dir;
    opt.keep_yaml = keep_yaml;
    opt.engine_assets = fs::path(ROOT_DIR) / "assets";
    opt.library_layers = default_library_layers(project_.root());
    if (BuildEnvironment::compiled()) {
        // This editor's own game executable (cmake/ToyProject.cmake). toyengine's own is the
        // generic player any assets-only project runs on; a game project's binary carries that
        // project's code, so it only ships with that project.
        const fs::path game = BuildEnvironment::current().game_binary;
        std::error_code same_ec;
        const bool generic = std::string(toy::io::build_project_root()) == std::string(ROOT_DIR);
        if (fs::exists(game) && (generic || fs::equivalent(project_.root(), fs::path(toy::io::build_project_root()), same_ec))) {
            opt.game_binary = game;
        }
    } else {
        const fs::path game = fs::path(ROOT_DIR) / "build" / "toyengine";
        if (fs::exists(game)) opt.game_binary = game;
    }
    PackageReport rep = package_project(project_, opt);
    if (rep.ok()) log_info("Packaged " + std::to_string(rep.files) + " files (" + std::to_string(rep.encoded) +
                           " encoded) to " + out_dir.string());
    else for (const auto& e : rep.errors) log_error(e);
    return rep;
}


void EditorApp::baked_subtree_hit_(const coopa::scene::SceneObject& obj, const glm::vec3& o,
                                   const glm::vec3& d, float& nearest) const {
    const auto* tc = obj.get_transform();
    const glm::mat4 world = tc ? tc->transform().get_world_matrix() : glm::mat4(1.0f);

    // A box test, not a triangle test: baked output is usually hundreds of instances, and the
    // click only has to decide WHICH OBJECT was meant -- the owner -- never which triangle.
    auto box_hit = [&](const glm::mat4& m, const glm::vec3& lo, const glm::vec3& hi) {
        if (lo.x > hi.x || lo.y > hi.y || lo.z > hi.z) return;
        const glm::mat4 inv = glm::inverse(m);
        const glm::vec3 ro = glm::vec3(inv * glm::vec4(o, 1.0f));
        const glm::vec3 rd = glm::vec3(inv * glm::vec4(d, 0.0f));
        if (!ray_aabb(ro, rd, lo, hi)) return;
        const glm::vec3 centre = glm::vec3(m * glm::vec4((lo + hi) * 0.5f, 1.0f));
        nearest = std::min(nearest, glm::dot(centre - o, d));
    };

    if (const auto* mr = obj.get_component<coopa::gfx::engine::components::MeshRenderer>()) {
        if (const auto* mesh = mr->get_mesh().get()) box_hit(world, mesh->bounds_min(), mesh->bounds_max());
    }
    if (const auto* painter = obj.get_component<toy::instance::InstancePainter>();
        painter && painter->data) {
        for (const auto& c : painter->data->chunks()) {
            const auto* records = painter->data->records(c);
            if (records == nullptr) continue;
            for (const auto& r : *records) {
                if (r.prototype >= painter->prototypes.size()) continue;
                const auto& proto = painter->prototypes[r.prototype];
                if (!proto.resolved) continue;
                box_hit(r.matrix(), proto.bounds_min, proto.bounds_max);
            }
        }
    }
    for (const auto& child : obj.children()) baked_subtree_hit_(*child, o, d, nearest);
}


void EditorApp::draw_baked_outline_(imm::Context& ctx, const ViewProj& vp,
                                    const coopa::scene::SceneObject& obj, const glm::vec4& col,
                                    std::size_t& budget) const {
    if (budget == 0 || !obj.active()) return;
    const auto* tc = obj.get_transform();
    const glm::mat4 world = tc ? tc->transform().get_world_matrix() : glm::mat4(1.0f);

    // A box per renderable, not its edges: baked output has no CPU mesh to walk (it is a
    // synthesized asset, not a file, so mesh_for_object_() cannot reach it) and is often
    // hundreds of instances. The box reads as "this is what the graph made", which is the
    // question the highlight answers.
    auto box = [&](const glm::mat4& m, const glm::vec3& lo, const glm::vec3& hi) {
        if (budget == 0 || lo.x > hi.x || lo.y > hi.y || lo.z > hi.z) return;
        --budget;
        ++baked_outlines_drawn_;
        const glm::vec3 c[8] = {{lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, hi.y, lo.z}, {lo.x, hi.y, lo.z},
                                {lo.x, lo.y, hi.z}, {hi.x, lo.y, hi.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z}};
        std::optional<glm::vec2> p[8];
        for (int i = 0; i < 8; ++i) p[i] = vp.project(glm::vec3(m * glm::vec4(c[i], 1.0f)));
        static constexpr int kEdges[12][2] = {{0,1},{1,2},{2,3},{3,0}, {4,5},{5,6},{6,7},{7,4}, {0,4},{1,5},{2,6},{3,7}};
        for (const auto& e : kEdges) {
            if (p[e[0]] && p[e[1]]) ctx.line(*p[e[0]], *p[e[1]], col, 1.5f);
        }
    };

    if (const auto* mr = obj.get_component<coopa::gfx::engine::components::MeshRenderer>()) {
        if (const auto* mesh = mr->get_mesh().get()) box(world, mesh->bounds_min(), mesh->bounds_max());
    }
    if (const auto* painter = obj.get_component<toy::instance::InstancePainter>();
        painter && painter->data) {
        for (const auto& c : painter->data->chunks()) {
            const auto* records = painter->data->records(c);
            if (records == nullptr) continue;
            for (const auto& r : *records) {
                if (budget == 0) return;
                if (r.prototype >= painter->prototypes.size()) continue;
                const auto& proto = painter->prototypes[r.prototype];
                if (!proto.resolved) continue;
                box(r.matrix(), proto.bounds_min, proto.bounds_max);
            }
        }
    }
    for (const auto& child : obj.children()) draw_baked_outline_(ctx, vp, *child, col, budget);
}

std::vector<ObjectId> EditorApp::pick_candidates_(glm::vec2 px) {
    const auto vp = view_proj_();
    if (!vp) return {};
    glm::vec3 o, d;
    vp->ray(px, o, d);
    struct Hit {
        ObjectId id;
        float depth;        ///< Along the ray, so nearest sorts first.
        bool loose_glyph;   ///< A glyph grazed rather than clicked on; yields to every surface.
    };
    std::vector<Hit> hits;
    for (const auto& [id, live] : sync_.live_objects()) {
        const Node* node = doc_.find(id);
        if (!node || !live || !live->get_transform()) continue;
        // Not drawn, not clickable: hidden (H, isolation, `active: false`) here or above.
        bool shown = true;
        for (const auto* a = live; a && shown; a = a->parent()) shown = a->active();
        if (!shown) continue;
        const glm::mat4 world = live->get_transform()->transform().get_world_matrix();
        if (const CachedMesh* cm = mesh_for_object_(*node)) {
            const glm::mat4 inv = glm::inverse(world);
            const glm::vec3 lo_ = glm::vec3(inv * glm::vec4(o, 1.0f));
            const glm::vec3 ld = glm::vec3(inv * glm::vec4(d, 0.0f));
            if (!ray_aabb(lo_, ld, cm->lo - glm::vec3(1e-3f), cm->hi + glm::vec3(1e-3f))) continue;
            float nearest = 1e30f;
            for (const auto& f : cm->mesh.faces) {
                for (size_t k = 1; k + 1 < f.corners.size(); ++k) {
                    auto t = ray_triangle(lo_, ld, cm->mesh.positions[f.corners[0].v], cm->mesh.positions[f.corners[k].v],
                                          cm->mesh.positions[f.corners[k + 1].v]);
                    if (!t) continue;
                    nearest = std::min(nearest, glm::dot(glm::vec3(world * glm::vec4(lo_ + ld * *t, 1.0f)) - o, d));
                }
            }
            if (nearest < 1e29f) hits.push_back({id, nearest, false});
        } else if (const auto* ht = live->get_component<toy::world::HeightmapTerrain>(); ht && ht->field.data()) {
            // A heightmap terrain has no edit mesh: ray-march its grid.
            float ht_t = 0.0f;
            if (ht->field.data()->raycast_surface(o - ht->origin(), d, 1e5f, ht_t)) hits.push_back({id, ht_t, false});
        } else {
            // No mesh: pick by the glyph it draws -- the whole bone or axis line, not just a
            // dot on its origin.
            const float gp = viewport_chrome_panel_->origin_glyph_pick_px_(id, *vp, world, px);
            if (gp < 8.0f) hits.push_back({id, glm::dot(glm::vec3(world[3]) - o, d), gp >= 4.0f});
        }
    }
    // Geometry a ProceduralGraph baked is NOT in the document -- it is a runtime subtree under
    // the owner -- so the loop above skips it. Raycast those subtrees here and report the
    // OWNER, which is what the user means by "select the railing": the object carrying the
    // component, the only thing they can edit.
    for (const auto& [id, live] : sync_.live_objects()) {
        if (!doc_.find(id) || !live) continue;
        if (live->get_component<toy::procgraph::ProceduralGraph>() == nullptr) continue;
        bool shown = true;
        for (const auto* a = live; a && shown; a = a->parent()) shown = a->active();
        if (!shown) continue;
        float nearest = 1e30f;
        for (const auto& child : live->children()) {
            const auto* marker = child->get_component<toy::scene::RuntimeObject>();
            if (marker == nullptr || marker->owner_system != "ProceduralGraph") continue;
            baked_subtree_hit_(*child, o, d, nearest);
        }
        if (nearest < 1e29f) hits.push_back({id, nearest, false});
    }

    // Nearest first; a glyph only grazed yields to every surface, as it did before.
    std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
        if (a.loose_glyph != b.loose_glyph) return b.loose_glyph;
        return a.depth < b.depth;
    });
    std::vector<ObjectId> out;
    out.reserve(hits.size());
    for (const Hit& h : hits) out.push_back(h.id);
    return out;
}

ObjectId EditorApp::pick_object(glm::vec2 px) {
    const std::vector<ObjectId> c = pick_candidates_(px);
    return c.empty() ? 0 : c.front();
}

ObjectId EditorApp::click_pick_(glm::vec2 px) {
    std::vector<ObjectId> c;
    for (ObjectId raw : pick_candidates_(px)) {
        const ObjectId id = instances_panel_->click_target_(raw);   // an instance as a whole first
        if (id && std::find(c.begin(), c.end(), id) == c.end()) c.push_back(id);
    }
    const bool same_spot = glm::distance(px, last_pick_px_) < 4.0f;
    last_pick_px_ = px;
    if (c.empty()) return 0;
    // Clicking the same spot again carries on past whatever is already selected, so a second
    // click reaches the bone under the mesh the first one found (Blender).
    if (same_spot) {
        for (size_t i = 0; i < c.size(); ++i) {
            if (doc_.is_selected(c[i])) return c[(i + 1) % c.size()];
        }
    }
    return c.front();
}

void EditorApp::push_log_(int level, const std::string& s) {
    log_.push_back({level, s});
    if (log_.size() > 200) log_.pop_front();
    status_ = s;
    status_level_ = level;
    status_time_ = std::chrono::steady_clock::now();
    if (level >= 1) std::fprintf(stderr, "[editor] %s\n", s.c_str());
}

std::string EditorApp::unique_asset_name_(const std::string& dir, const std::string& raw_base) {
    std::string base = snake_case(raw_base);
    if (base.empty()) base = "untitled";
    const std::string type = asset_type_dir(dir + "/x");
    auto exists = [&](const std::string& n) {
        return coopa::yaml::document_exists(project_.assets() / dir / (n + ".yaml")) || assets_panel_->asset_name_taken_(type, n);
    };
    if (!exists(base)) return base;
    for (int i = 1; i < 1000; ++i) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "_%02d", i);
        if (!exists(base + buf)) return base + buf;
    }
    return base;
}

void EditorApp::set_object_position_(Node& obj, const glm::vec3& p) {
    for (auto& c : obj["components"].as_seq()) if (component_type(c) == "Transform") c["position"] = make_vec3(p);
}

InspectorEnv EditorApp::inspector_env_() {
    InspectorEnv env;
    env.list_assets = [this](const std::string& dir, const std::string& ext) {
        std::vector<std::string> out = project_.list(dir, ext);
        // toyengine's assets resolve under the project's: offer them too (while shown).
        if (show_engine_assets_) for (const auto& e : project_.list_engine(dir, ext)) out.push_back(e);
        // Scene-local assets (assets/scenes/<name>/meshes/...) resolve first at load time.
        if (!doc_.path().empty()) {
            const fs::path local = doc_.path().parent_path() / dir;
            std::error_code ec;
            if (fs::is_directory(local, ec)) {
                for (const auto& e : fs::directory_iterator(local, ec)) {
                    if (!e.is_regular_file()) continue;
                    const std::string fe = e.path().extension().string();
                    const std::string fname = e.path().filename().string();
                    if (fname.find(".lod.") != std::string::npos) continue;
                    if (!ext.empty() && fe != ext && !(ext == ".yaml" && fe == ".caml")) continue;
                    const std::string rel = dir + "/" + fname;
                    if (std::find(out.begin(), out.end(), rel) == out.end()) out.push_back(rel);
                }
            }
        }
        std::sort(out.begin(), out.end());
        return out;
    };
    // BoneRef fields: the bones of the rig on the selected object or the nearest one above it.
    env.bone_names = [this] {
        std::vector<std::string> out;
        for (std::optional<ObjectId> cur = doc_.primary(); cur && *cur != 0; cur = doc_.parent_of(*cur)) {
            if (!rig_edit_target_of_(*cur)) continue;
            if (rig_edit_object_ == *cur) {
                for (const RigModelBone& b : rig_edit_.model.bones) out.push_back(b.name);
            } else if (auto* live = sync_.live(*cur)) {
                if (auto* rig = live->get_component<toy::rig::Rig>()) {
                    for (size_t i = 0; i < rig->bone_count(); ++i) out.push_back(rig->bone_name(i));
                }
            }
            break;
        }
        return out;
    };
    // ChildRef fields (a Slider's fill, a reactor's target): the selected object's
    // descendants first -- what such a name usually refers to -- then every other object.
    env.object_names = [this] {
        std::vector<std::string> out;
        const ObjectId sel = doc_.primary();
        std::function<void(const Node&)> walk = [&](const Node& o) {
            if (!o.contains("children") || !o.at("children").is_sequence()) return;
            for (const auto& c : o.at("children").as_seq()) { out.push_back(get_string(c, "name")); walk(c); }
        };
        if (const Node* s = sel ? doc_.find(sel) : nullptr) walk(*s);
        doc_.for_each_object([&](const Node& o, int) {
            const std::string n = get_string(o, "name");
            if (std::find(out.begin(), out.end(), n) == out.end()) out.push_back(n);
        });
        return out;
    };
    env.object_name = [this](ObjectId id) -> std::string {
        const Node* o = id ? doc_.find(id) : nullptr;
        return o ? get_string(*o, "name") : std::string();
    };
    env.asset_path = [this](const std::string& rel) -> std::string {
        if (rel.empty()) return {};
        const fs::path abs = project_.absolute(rel);
        std::error_code ec;
        return fs::is_regular_file(abs, ec) ? abs.string() : std::string{};
    };
    env.object_id = doc_.primary();
    env.playing = playing();
    // The live object behind the selection, for a custom section that shows runtime state.
    env.live_object = [this]() -> coopa::scene::SceneObject* {
        const ObjectId id = doc_.primary();
        return id ? sync_.live(id) : nullptr;
    };
    env.open_asset = [this](const std::string& rel) {
        assets_panel_->open_asset(AssetsPanel::asset_type_of_(rel), rel);
    };
    env.texture_preview = [this](const std::string& rel) -> coopa::gfx::TextureView {
        if (!thumbnails_) return {};
        const fs::path abs = project_.absolute(rel);
        std::error_code ec;
        if (!fs::is_regular_file(abs, ec)) return {};
        return thumbnails_->view(abs);
    };
    return env;
}

void EditorApp::rebuild_scene_() {
    stop();   // set_scene() below replaces every engine scene, a playing one included
    mesh_cache_.clear();
    ++mesh_cache_epoch_;
    mesh_resolve_cache_.clear();
    stats_cache_.clear();   // mesh totals may have changed
    // No theme library to reset: a screen names its own theme file and loads it in start(),
    // so one asset's look cannot leak into the next.
    theme_editor_panel_->apply_theme_preview_();   // an open theme's unsaved edits shadow its file (ui/theme_editor.h)
    // Instances' inherited children get their nodes first (ui/instances.h): the ids the
    // live objects map to. Asset files may have changed, so the resolved view is stale too.
    instances_panel_->sync_instance_placeholders_();
    ++instances_panel_->scene_gen_;
    sync_.rebuild(engine_, doc_);
    if (!sync_.last_error.empty()) { log_error("Scene: " + sync_.last_error); sync_.last_error.clear(); }
    assets_panel_->add_object_view_lights_();
    preview_scene_ = nullptr;   // set_scene() replaced every engine scene
    preview_object_ = nullptr;
    preview_ground_ = nullptr;
    uploaded_revision_ = 0;
    scene_uploaded_revision_ = 0;   // re-show an unsaved edited mesh on the new live objects
    if (edit_object_ && !doc_.find(edit_object_)) exit_mesh_mode_();
    for (auto it = hidden_.begin(); it != hidden_.end();) it = doc_.find(*it) ? std::next(it) : hidden_.erase(it);
    for (auto it = isolated_.begin(); it != isolated_.end();) it = doc_.find(*it) ? std::next(it) : isolated_.erase(it);
    ensure_active_scene_();
    apply_hidden_();
}

void EditorApp::queue_rebuild_() {
    if (rebuild_queued_) return;
    rebuild_queued_ = true;
    deferred_.push_back([this] { rebuild_queued_ = false; rebuild_scene_(); });
}

void EditorApp::apply_(Change c) {
    if (c.scope == ChangeScope::None) return;
    // A change inside a prefab instance (an override) rebuilds that instance, not the scene:
    // SceneSync rebuilds an outermost instance root from its node alone.
    if (c.scope == ChangeScope::Object && c.object) {
        if (const ObjectId root = doc_.outermost_instance_of(c.object)) c.object = root;
    }
    if (c.scope == ChangeScope::Settings) {   // config overrides: re-apply, rebuild nothing
        if (coopa::scene::Scene* s = sync_.scene()) engine_.set_scene_settings(*s, doc_.scene_settings());
        if (play_scene_) engine_.set_scene_settings(*play_scene_, doc_.scene_settings());   // render: live
        refresh_config_debug_view_();
        return;
    }
    if (c.scope == ChangeScope::Structure) { queue_rebuild_(); return; }
    if (c.scope == ChangeScope::Transform) {   // cheap and safe immediately
        sync_.apply(engine_, doc_, c);
        return;
    }
    deferred_.push_back([this, c] {
        if (rebuild_queued_) return;
        sync_.apply(engine_, doc_, c);
        apply_hidden_();               // the rebuilt objects start visible
        scene_uploaded_revision_ = 0;  // ...and from their files: re-show an unsaved edited mesh
    });
}

void EditorApp::after_structure_change_(ObjectId select) {
    doc_.select(select);
    queue_rebuild_();
}

void EditorApp::ensure_active_scene_() {
    coopa::scene::Scene* want = nullptr;
    if (asset_view_()) {
        assets_panel_->ensure_preview_();
        want = preview_scene_;
    } else {
        want = play_scene_ ? play_scene_ : sync_.scene();
    }
    if (want && engine_.has_scene() && &engine_.scene() != want) engine_.activate_scene(want);
    if (!play_scene_ || asset_view_()) camera_.make_main();
    apply_shading_();
}

coopa::gfx::engine::components::MeshRenderer* EditorApp::preview_renderer_() {
    return preview_object_ ? preview_object_->get_component<coopa::gfx::engine::components::MeshRenderer>() : nullptr;
}

void EditorApp::upload_preview_mesh_(const EditMesh& m, const std::string& id) {
    auto* mr = preview_renderer_();
    if (!mr || m.faces.empty()) return;
    try {
        auto cpu = coopa::gfx::engine::data::Mesh::build_cpu(mesh_to_node(m));
        auto mesh = std::make_shared<coopa::gfx::engine::data::Mesh>(
            coopa::gfx::engine::data::Mesh::from_cpu(engine_.device(), engine_.allocator(), std::move(cpu)));
        mr->set_mesh(engine_.assets().create<coopa::gfx::engine::data::Mesh>(id, std::move(mesh)));
    } catch (const std::exception& e) {
        log_error(std::string("Preview upload failed: ") + e.what());
    }
}

void EditorApp::refresh_material_preview_() {
    auto* mr = preview_renderer_();
    if (!mr) return;
    coopa::scene::SceneLoader::ParseContext ctx;
    ctx.scene_path = (project_.assets() / "__preview__.yaml").string();
    ctx.scene_dir = project_.assets().string();
    ctx.search_dirs = {ctx.scene_dir};
    mr->material = coopa::gfx::engine::components::PBRMaterial{};
    try {
        if (active_type_ == AssetType::Material) {
            coopa::gfx::engine::components::parse_material_value_(material_.node, mr->material, engine_.assets(), ctx);
        } else {
            Node m = Node::mapping();
            m["albedo"] = make_color(glm::vec3(0.72f));
            m["roughness"] = make_float(0.55);
            coopa::gfx::engine::components::parse_material_value_(m, mr->material, engine_.assets(), ctx);
        }
    } catch (const std::exception& e) {
        log_error(std::string("Material: ") + e.what());
    }
}

void EditorApp::post_late_update_(float dt) {
    poll_theme_(dt);
    build_panel_->poll_build_();
    // The cursor the UI asked for this frame (resize arrows on panel borders, I-beam in text).
    const coopa::input::CursorShape want = canvas_->context().mouse_cursor();
    if (want != applied_cursor_) { engine_.input_state().set_cursor_shape(want); applied_cursor_ = want; }
    // Run queued actions; actions may queue more (run those next frame).
    auto pending = std::move(deferred_);
    deferred_.clear();
    for (auto& fn : pending) fn();
    // Keep live objects showing an edited, unsaved mesh; keep hidden objects hidden.
    if (!asset_view_() && !playing()) { push_mesh_to_scene_(); apply_hidden_(); }
    if (game_focused_ && (!playing() || asset_view_())) set_game_focus_(false);
    // Unity's Step: one simulated tick, then paused again.
    if (step_countdown_ > 0 && --step_countdown_ == 0 && play_scene_) play_scene_->set_simulating(false);
    if (pause_after_start_ && play_scene_) { pause_after_start_ = false; play_scene_->set_simulating(true); step_countdown_ = 2; }
    // Keep the asset preview's mesh current.
    if (asset_view_() && preview_scene_) assets_panel_->update_preview_();
}

void EditorApp::sync_ui_scale_() {
    ui_scale_ = std::max(0.5f, std::max(1.0f, engine_.display_scale()) * ui_scale_pref_);
    if (auto* canvas = canvas_canvas_()) canvas->scaler.scale_factor = ui_scale_;
}

void EditorApp::sync_display_region_() {
    if (viewport_box_.empty()) return;
    render::LetterboxRect r;
    r.x = static_cast<int32_t>(viewport_box_.x * ui_scale_);
    r.y = static_cast<int32_t>(viewport_box_.y * ui_scale_);
    r.w = static_cast<uint32_t>(std::max(1.0f, viewport_box_.w * ui_scale_));
    r.h = static_cast<uint32_t>(std::max(1.0f, viewport_box_.h * ui_scale_));
    engine_.set_display_region(r);
}

void EditorApp::pre_render_(float dt) {
    sync_ui_scale_();
    sync_display_region_();
    update_scene_ui_placement_();
    if (!playing() || asset_view_()) camera_.make_main();
    sculpt_panel_->sculpt_frame_();
    terrain_panel_->terrain_frame_();
    instance_paint_panel_->instance_frame_();
    tile_mode_panel_->tile_frame_();
    paint_panel_->paint_frame_();
    timeline_panel_->timeline_frame_(dt);
    rig_edit_frame_(dt);
    // X-Ray: surfaces turn translucent over the backdrop (Solid / Material Preview; paint
    // modes look through the surface they paint on, so they stay opaque).
    engine_.render_config().editor_xray_alpha = xray_surfaces_() ? xray_alpha_ : 1.0f;
    if (grid_wanted_) push_grid_lines_();
    if (!playing()) push_particle_gizmos_();
    if (show_colliders_) push_collider_lines_();
    else collider_lines_drawn_ = 0;
    // Weather effects wait for Play unless the World tab's Preview shows them -- held here,
    // not on the system, because a scene rebuild makes a fresh WeatherSystem.
    if (toy::weather::WeatherSystem* w = weather_panel_->live_weather_()) w->set_preview_effects(weather_preview_effects_);
}

void EditorApp::push_collider_lines_() {
    using coopa::physx::components::Collider;
    coopa::scene::Scene* scene = weather_panel_->viewed_live_scene_();
    if (!scene) return;
    coopa::physx::debug::DebugDraw draw;
    constexpr uint32_t kSolid   = 0x66FF88FFu;   // RRGGBBAA: Unity-ish collider green
    constexpr uint32_t kTrigger = 0xFFE066FFu;   // triggers: yellow
    auto draw_object = [&](const coopa::scene::SceneObject& obj) {
        if (!obj.active() || !obj.get_transform()) return;
        const coopa::physx::util::Trs trs = coopa::physx::util::world_trs(obj.get_transform()->transform());
        for (const auto& comp : obj.components()) {
            const auto* col = dynamic_cast<const Collider*>(comp.get());
            if (!col) continue;
            coopa::physx::debug::add_shape(draw, col->make_shape(trs.scale), trs.position, trs.rotation,
                                            col->is_trigger() ? kTrigger : kSolid);
        }
    };
    if (collider_view_ == ColliderView::All) {
        for (const auto& root : scene->root_objects()) root->for_each_recursive(draw_object);
    } else {
        for (ObjectId id : doc_.selection()) {
            if (coopa::scene::SceneObject* obj = viewed_live_object_(id)) obj->for_each_recursive(draw_object);
        }
    }
    std::vector<render::DebugLine>& out = engine_.pipeline().debug_lines();
    out.reserve(out.size() + draw.lines.size());
    for (const auto& l : draw.lines) out.push_back(render::DebugLine{l.a, l.b, render::pack_gpu_color(l.color), false});
    collider_lines_drawn_ = draw.lines.size();
}

coopa::scene::SceneObject* EditorApp::viewed_live_object_(ObjectId id) const {
    if (!playing()) return sync_.live(id);
    std::vector<const Node*> chain;   // root .. id
    for (ObjectId cur = id; cur != 0;) {
        const Node* n = doc_.find(cur);
        if (!n) return nullptr;
        chain.push_back(n);
        const std::optional<ObjectId> parent = doc_.parent_of(cur);
        if (!parent) return nullptr;
        cur = *parent;
    }
    std::reverse(chain.begin(), chain.end());
    const Node* siblings = &doc_.root_objects();
    const std::vector<std::unique_ptr<coopa::scene::SceneObject>>* live = &play_scene_->root_objects();
    coopa::scene::SceneObject* found = nullptr;
    for (const Node* n : chain) {
        if (!siblings || !siblings->is_sequence()) return nullptr;
        size_t index = 0;
        bool hit = false;
        for (const auto& s : siblings->as_seq()) {
            if (SceneDocument::id_of(s) == SceneDocument::id_of(*n)) { hit = true; break; }
            ++index;
        }
        if (!hit || index >= live->size()) return nullptr;
        found = (*live)[index].get();
        if (!found || found->name() != get_string(*n, "name")) return nullptr;
        siblings = n->contains("children") ? &n->at("children") : nullptr;
        live = &found->children();
    }
    return found;
}

void EditorApp::push_particle_gizmos_() {
    using toy::particles::EmitShape;
    std::vector<render::DebugLine>& out = engine_.pipeline().debug_lines();
    const uint32_t shape_col = 0xE0'40'B0'FFu;   // ABGR bytes: warm orange, mostly opaque
    const uint32_t bounds_col = 0x60'40'B0'FFu;
    for (ObjectId id : doc_.selection()) {
        auto it = sync_.live_objects().find(id);
        if (it == sync_.live_objects().end() || !it->second) continue;
        auto* ps = it->second->get_component<toy::particles::ParticleSystem>();
        auto* tc = it->second->get_transform();
        if (!ps || !tc) continue;
        const glm::mat4 m = tc->transform().get_world_matrix();
        auto line = [&](glm::vec3 a, glm::vec3 b, uint32_t c) {
            out.push_back(render::DebugLine{glm::vec3(m * glm::vec4(a, 1.0f)), glm::vec3(m * glm::vec4(b, 1.0f)), c, false});
        };
        auto circle = [&](glm::vec3 centre, glm::vec3 u, glm::vec3 v, float r, float arc_deg) {
            const int seg = 32;
            const float arc = glm::radians(std::clamp(arc_deg, 0.0f, 360.0f));
            for (int i = 0; i < seg; ++i) {
                const float a0 = arc * i / seg, a1 = arc * (i + 1) / seg;
                line(centre + (u * std::cos(a0) + v * std::sin(a0)) * r, centre + (u * std::cos(a1) + v * std::sin(a1)) * r, shape_col);
            }
        };
        const auto& sh = ps->settings.shape;
        const glm::vec3 o = sh.offset, X(1, 0, 0), Y(0, 1, 0), Z(0, 0, 1);
        switch (sh.type) {
            case EmitShape::Cone: {
                const float spread = std::tan(glm::radians(std::clamp(sh.angle_deg, 0.0f, 89.0f)));
                const float h = 1.0f;
                circle(o, X, Y, sh.radius, sh.arc_deg);
                circle(o + Z * h, X, Y, sh.radius + spread * h, sh.arc_deg);
                for (int k = 0; k < 4; ++k) {
                    const float a = glm::radians(90.0f * k);
                    const glm::vec3 d(std::cos(a), std::sin(a), 0.0f);
                    line(o + d * sh.radius, o + d * (sh.radius + spread * h) + Z * h, shape_col);
                }
                break;
            }
            case EmitShape::Sphere:
            case EmitShape::Hemisphere:
                circle(o, X, Y, sh.radius, 360.0f);
                circle(o, X, Z, sh.radius, sh.type == EmitShape::Hemisphere ? 180.0f : 360.0f);
                circle(o, Y, Z, sh.radius, sh.type == EmitShape::Hemisphere ? 180.0f : 360.0f);
                break;
            case EmitShape::Circle:
                circle(o, X, Y, sh.radius, sh.arc_deg);
                break;
            case EmitShape::Box: {
                const glm::vec3 h = sh.box * 0.5f;
                for (int e = 0; e < 12; ++e) {
                    const int axis = e / 4, a = (e & 1) ? 1 : -1, b = (e & 2) ? 1 : -1;
                    glm::vec3 p0(0.0f), p1(0.0f);
                    p0[axis] = -h[axis]; p1[axis] = h[axis];
                    p0[(axis + 1) % 3] = p1[(axis + 1) % 3] = a * h[(axis + 1) % 3];
                    p0[(axis + 2) % 3] = p1[(axis + 2) % 3] = b * h[(axis + 2) % 3];
                    line(o + p0, o + p1, shape_col);
                }
                break;
            }
            case EmitShape::Edge:
                line(o - X * (0.5f * sh.length), o + X * (0.5f * sh.length), shape_col);
                break;
            case EmitShape::Point:
                for (const glm::vec3& d : {X, Y, Z}) line(o - d * 0.1f, o + d * 0.1f, shape_col);
                break;
            case EmitShape::Mesh:
                break;
        }
        if (ps->particle_count() > 0) {
            const glm::vec3 lo = ps->bounds_min(), hi = ps->bounds_max();
            for (int e = 0; e < 12; ++e) {
                const int axis = e / 4;
                glm::vec3 p0((e & 1) ? hi.x : lo.x, (e & 2) ? hi.y : lo.y, lo.z);
                if (axis == 0) p0 = glm::vec3(lo.x, (e & 1) ? hi.y : lo.y, (e & 2) ? hi.z : lo.z);
                if (axis == 1) p0 = glm::vec3((e & 1) ? hi.x : lo.x, lo.y, (e & 2) ? hi.z : lo.z);
                glm::vec3 p1 = p0;
                p1[axis] = hi[axis];
                out.push_back(render::DebugLine{p0, p1, bounds_col, false});
            }
        }
    }
}

void EditorApp::update_scene_ui_placement_() {
    // The workspace's preview is an engine overlay layer, and the engine draws those every
    // frame until something removes them. Driving it from here -- the one place that already
    // runs every frame and already knows which workspace is showing -- means "is the panel on
    // screen" has a single owner, and no open/close path can leave one painted over the scene.
    ui_canvas_panel_->set_preview_visible(active_type_ == AssetType::UI);

    // The UI designer is the one place an interface is previewed on purpose, so it is the one
    // place that asks for it. Everywhere else an authored HUD stays out of the way until the
    // scene actually runs: a level is built by looking at the level.
    if (active_type_ == AssetType::UI) {
        engine_.set_ui_preview(true);
        engine_.set_scene_ui_placement(ui_canvas_panel_->ui_preview_placement_());
        return;
    }
    engine_.set_ui_preview(false);
    // NodeGraph is not asset_view_(), so without naming it here the open scene's HUD would be
    // placed over display_rect() and paint on top of the graph canvas.
    if (asset_view_() || active_type_ == AssetType::NodeGraph || viewport_box_.empty()) {
        engine_.set_scene_ui_placement(std::nullopt);
        return;
    }
    core::Engine::ScreenUiPlacement p;
    p.rect = engine_.display_rect();
    p.input = playing() && game_focused_;
    engine_.set_scene_ui_placement(p);
}

coopa::ui::CanvasComponent* EditorApp::canvas_canvas_() {
    coopa::scene::SceneObject* o = canvas_->owner ? canvas_->owner->parent() : nullptr;
    return o ? o->get_component<coopa::ui::CanvasComponent>() : nullptr;
}

void EditorApp::setup_file_dialog_() {
    file_dialog_.favorites = {
        {project_.name(), project_.root(), imm::Icon::Package, "This project"},
        {"assets", project_.assets(), imm::Icon::Folder, "This project's assets"},
    };
    file_dialog_.kind_name = [](const std::string& e) -> std::string {
        if (e == ".yaml" || e == ".yml") return "toyengine Document";
        if (e == ".caml") return "toyengine Document (caml)";
        return {};
    };
    file_dialog_.format_group = [](const std::string& e) -> std::string {
        return e == ".yaml" || e == ".yml" || e == ".caml" ? "toyengine Document" : std::string();
    };
    file_dialog_.on_folder_used = [this](const fs::path& dir, FileDialog::Mode) {
        auto& r = file_dialog_.recent_dirs;
        r.erase(std::remove(r.begin(), r.end(), dir), r.end());
        r.insert(r.begin(), dir);
        if (r.size() > 8) r.resize(8);
    };
}

bool EditorApp::load_theme_(const std::string& id) {
    fs::path path = editor_themes_dir() / (id + ".yaml");
    try {
        imm::Theme t = imm::load_theme(path);
        theme_ = std::move(t);
    } catch (const std::exception& e) {
        log_error(std::string("Theme: ") + e.what());
        return false;
    }
    theme_id_ = id;
    et_ = editor_theme_from(theme_);
    imm::Context& ctx = canvas_->context();
    ctx.style = theme_.style;
    ctx.style.tooltip_delay = tooltip_delay_pref_;   // a preference, not the theme's
    const std::string font = theme_.font.empty() ? default_font_ : theme_.font;
    if (font != current_font_) {
        if (auto* f = coopa::ui::UIResourceCache::instance().font_for_path(font)) { ctx.text.set_font(f); current_font_ = font; }
    }
    theme_stamp_ = themes_stamp_();
    return true;
}

fs::file_time_type EditorApp::themes_stamp_() {
    fs::file_time_type t{};
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(editor_themes_dir(), ec)) t = std::max(t, e.last_write_time(ec));
    return t;
}

void EditorApp::poll_theme_(float dt) {
    theme_poll_ += dt;
    if (theme_poll_ < 0.5f) return;
    theme_poll_ = 0.0f;
    if (themes_stamp_() != theme_stamp_ && load_theme_(theme_id_)) log_info("Theme reloaded: " + theme_.name);
    theme_stamp_ = themes_stamp_();   // a broken edit isn't retried until the next save
}

void EditorApp::scroll_navigate_(const imm::FrameInput& in, double pinch, bool shift, bool ctrl) {
    const auto& tp = trackpad::state();
    const bool trackpad = trackpad_override_ ? *trackpad_override_ : tp.scroll_is_trackpad;
    if (pinch != 0.0) camera_.dolly(static_cast<float>(pinch) * 7.5f);   // +10% spread ~ one notch closer
    if (in.scroll == glm::vec2(0.0f)) return;
    const float zoom_dir = invert_zoom_ ? -1.0f : 1.0f;
    if (trackpad) {
        if (tp.momentum && !trackpad_override_) return;
        if (shift != trackpad_swipe_pans_) camera_.pan(in.scroll * glm::vec2(-20.0f, -20.0f), viewport_box_.h);
        else if (ctrl) camera_.dolly(in.scroll.y * zoom_dir);
        else camera_.orbit(in.scroll * -6.0f);
        return;
    }
    if (in.scroll.y != 0.0f) {
        if (shift) camera_.pan(glm::vec2(0.0f, in.scroll.y * -20.0f), viewport_box_.h);
        else if (ctrl) camera_.pan(glm::vec2(in.scroll.y * -20.0f, 0.0f), viewport_box_.h);
        else camera_.dolly(in.scroll.y * zoom_dir);
    }
    if (in.scroll.x != 0.0f && !shift && !ctrl) camera_.orbit(glm::vec2(in.scroll.x * -6.0f, 0.0f));
}

bool EditorApp::xray_surfaces_() const {
    return xray_ && !playing() && !paint_panel_->in_brush_mode_() &&
           (shading_ == Shading::Solid || shading_ == Shading::MaterialPreview);
}

float EditorApp::grid_step_() const {
    const float target = std::max(camera_.distance / 20.0f, 0.001f);
    const float base = std::pow(10.0f, std::floor(std::log10(target)));
    if (target <= base * 1.0001f) return base;
    return target <= base * 5.0001f ? base * 5.0f : base * 10.0f;
}

int EditorApp::grid_normal_axis_() const {
    const glm::vec3 f = camera_.forward();
    if (std::abs(f.x) > 0.999f) return 0;
    if (std::abs(f.y) > 0.999f) return 1;
    return 2;
}

void EditorApp::push_grid_lines_() {
    auto pack = [](glm::vec4 c) {
        auto b = [](float v) { return static_cast<uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
        return b(c.r) | (b(c.g) << 8) | (b(c.b) << 16) | (b(c.a) << 24);
    };
    std::vector<render::DebugLine>& out = engine_.pipeline().debug_lines();
    const imm::Style& st = canvas_->context().style;
    const glm::vec4* axis_col[3] = {&st.axis_x, &st.axis_y, &st.axis_z};
    const float step = grid_step_();
    const float half = step * 30.0f;
    const bool depth_tested = !xray_surfaces_();   // X-Ray: seen through the translucent surfaces
    // The plane: normal axis `nax`, spanned by `ua` / `va`, at `w` along the normal.
    const int nax = grid_normal_axis_();
    const int ua = nax == 0 ? 1 : 0, va = nax == 2 ? 1 : 2;
    const bool aligned_ortho = camera_.ortho && (nax != 2 || std::abs(camera_.forward().z) > 0.999f);
    const float w = aligned_ortho ? camera_.focus[nax] + camera_.forward()[nax] * camera_.distance * 10.0f : 0.0f;
    auto at3 = [&](float u, float v) { glm::vec3 p; p[ua] = u; p[va] = v; p[nax] = w; return p; };
    const glm::vec2 f2(camera_.focus[ua], camera_.focus[va]);
    const glm::vec2 c = glm::round(f2 / step) * step;
    const int n = 30;
    auto seg_line = [&](glm::vec2 a, glm::vec2 b, glm::vec4 col) {
        // Segmented so the radial fade (per-vertex alpha) stays smooth.
        const int k = 24;
        auto at = [&](int i) {
            const glm::vec2 p = glm::mix(a, b, i / float(k));
            const float fade = 1.0f - std::min(1.0f, glm::length(p - f2) / half);
            return std::pair{at3(p.x, p.y), pack(imm::with_alpha(col, col.a * fade))};
        };
        auto prev = at(0);
        for (int i = 1; i <= k; ++i) {
            auto cur = at(i);
            out.push_back(render::DebugLine{prev.first, cur.first, prev.second, depth_tested});
            prev = cur;
        }
    };
    for (int i = -n; i <= n; ++i) {
        const float u = c.x + i * step, v = c.y + i * step;
        const bool major_u = std::abs(std::remainder(u, step * 10.0f)) < step * 0.01f;
        const bool major_v = std::abs(std::remainder(v, step * 10.0f)) < step * 0.01f;
        glm::vec4 cu = major_u ? et_.viewport.grid_major : et_.viewport.grid;   // the line u = const runs along v
        glm::vec4 cv = major_v ? et_.viewport.grid_major : et_.viewport.grid;
        if (std::abs(u) < step * 0.01f) cu = imm::with_alpha(*axis_col[va], 0.6f);
        if (std::abs(v) < step * 0.01f) cv = imm::with_alpha(*axis_col[ua], 0.6f);
        seg_line({u, c.y - half}, {u, c.y + half}, cu);
        seg_line({c.x - half, v}, {c.x + half, v}, cv);
    }
}

void EditorApp::apply_shading_() {
    std::string view;
    switch (shading_) {
        case Shading::Wireframe: view = "wireframe"; break;
        // Painting shows its colours / weights in full: Solid tints only lightly by albedo,
        // so a paint mode looks at Solid through Material Preview's studio rig instead.
        case Shading::Solid: view = paint_active_ ? "material_preview" : "solid"; break;
        case Shading::MaterialPreview: view = "material_preview"; break;
        case Shading::Full: view = full_debug_view_.empty() ? std::string("off") : full_debug_view_; break;
    }
    engine_.render_config().debug_view = view;
    engine_.render_config().editor_ssao = viewport_ao_;
}

void EditorApp::set_viewport_ao(bool on) {
    viewport_ao_ = on;
    apply_shading_();
    Node prefs = Project::load_prefs();
    prefs["viewport_ao"] = Node(on);
    Project::save_prefs(prefs);
}

void EditorApp::toggle_stats_overlay() {
    auto& overlay = engine_.debug_overlay();
    overlay.set_mode(overlay.visible() ? toy::debug::OverlayMode::Off : toy::debug::OverlayMode::Full);
}

bool EditorApp::outline_bounds(ObjectId id, glm::vec3& lo, glm::vec3& hi) {
    const Node* node = doc_.find(id);
    const CachedMesh* cm = node ? mesh_for_object_(*node) : nullptr;
    if (!cm) return false;
    lo = cm->lo;
    hi = cm->hi;
    return true;
}

std::optional<ViewProj> EditorApp::view_proj_() {
    auto* cam = coopa::gfx::engine::components::CameraComponent::main();
    if (!cam) return std::nullopt;
    const uint32_t rw = engine_.pipeline().render_width(), rh = engine_.pipeline().render_height();
    const render::LetterboxRect box = engine_.display_rect();
    ViewProj vp;
    vp.view = cam->get_view_matrix();
    vp.proj = cam->get_projection_matrix(static_cast<float>(rw) / std::max(1u, rh));
    vp.rect = imm::Box{box.x / ui_scale_, box.y / ui_scale_, box.w / ui_scale_, box.h / ui_scale_};
    vp.ortho = cam->type == coopa::gfx::engine::components::CameraType::Orthographic;
    return vp;
}

const EditorApp::CachedMesh* EditorApp::mesh_for_object_(const Node& obj) {
    if (!obj.contains("components")) return nullptr;
    {
        const std::string key = object_mesh_key_(instances_panel_->effective_(obj));   // MeshRenderer's, else a WaterBody's (an instance's: its asset's)
        if (key.empty()) return nullptr;
        const fs::path dir = (doc_.path().empty() ? sync_.fallback_path : doc_.path()).parent_path();
        // Resolving walks the asset roots with several stat() calls; this runs per object per
        // frame (overlays, status bar), so remember each (dir, key) -> path that resolved to a
        // real file. Misses aren't cached, so a mesh created later is still found.
        std::string resolve_key = dir.string();
        resolve_key += '\n';
        resolve_key += key;
        std::string resolved;
        if (auto rc = mesh_resolve_cache_.find(resolve_key); rc != mesh_resolve_cache_.end()) {
            resolved = rc->second;
        } else {
            resolved = engine_.assets().source().resolve("meshes/" + key + ".yaml", dir.string());
            if (coopa::yaml::document_exists(resolved)) mesh_resolve_cache_[resolve_key] = resolved;
        }
        auto it = mesh_cache_.find(resolved);
        if (it != mesh_cache_.end()) return it->second.mesh.faces.empty() ? nullptr : &it->second;
        CachedMesh cm;
        if (mesh_.open() && !mesh_.path.empty() && coopa::yaml::resolve_variant(resolved) == mesh_.path) {
            cm.mesh = mesh_.mesh;
            cm.edges = cm.mesh.edges();
            cm.mesh.bounds(cm.lo, cm.hi);
            auto& slot = mesh_cache_[resolved] = std::move(cm);
            return slot.mesh.faces.empty() ? nullptr : &slot;
        }
        try {
            if (coopa::yaml::document_exists(resolved)) {
                cm.mesh = mesh_from_node(coopa::yaml::load_document(coopa::yaml::resolve_variant(resolved)));
                cm.edges = cm.mesh.edges();
                cm.mesh.bounds(cm.lo, cm.hi);
            }
        } catch (...) {}
        auto& slot = mesh_cache_[resolved] = std::move(cm);
        return slot.mesh.faces.empty() ? nullptr : &slot;
    }
    return nullptr;
}

bool EditorApp::object_bounds_(ObjectId id, glm::vec3& lo, glm::vec3& hi, bool meshes_only) {
    auto* live = sync_.live(id);
    const Node* node = doc_.find(id);
    if (!live || !node || !live->get_transform()) return false;
    const glm::mat4 world = live->get_transform()->transform().get_world_matrix();
    if (const CachedMesh* cm = mesh_for_object_(*node)) {
        for (int i = 0; i < 8; ++i) {
            const glm::vec3 p((i & 1) ? cm->hi.x : cm->lo.x, (i & 2) ? cm->hi.y : cm->lo.y, (i & 4) ? cm->hi.z : cm->lo.z);
            const glm::vec3 w = glm::vec3(world * glm::vec4(p, 1.0f));
            lo = glm::min(lo, w);
            hi = glm::max(hi, w);
        }
        return true;
    }
    // A heightmap terrain: its grid's box (it has no edit mesh).
    if (const auto* ht = live->get_component<toy::world::HeightmapTerrain>(); ht && ht->field.data()) {
        const glm::vec3 o = ht->origin();
        const glm::vec2 range = ht->field.data()->height_range();
        lo = glm::min(lo, o + glm::vec3(0.0f, 0.0f, range.x));
        hi = glm::max(hi, o + glm::vec3(ht->field.geometry().size(), range.y));
        return true;
    }
    // A tile terrain: the box its authored extent occupies. Read from `params` first and from the
    // baked field only to refine, because frame_all() runs when a scene OPENS -- before the
    // generator has produced a field at all. Requiring the field here meant a terrain scene
    // contributed no bounds on open, so nothing was framed and the camera kept its 12-unit
    // default; on a round world of radius 122 that put the viewport inside the terrain, looking at
    // back-faces through the atmosphere shell.
    if (const auto* tt = live->get_component<toy::world::TerrainComponent>()) {
        const bool baked = !tt->field.empty() && tt->field.data() != nullptr;
        // `height_scale` is the world height of the full elevation range -- already in world
        // units, so it stands in for the tallest column until a bake gives the real one.
        float height = std::max(tt->params.height_scale, tt->params.height_step);
        if (baked) {
            int top = 1;
            for (const auto& r : tt->field.data()->tiles()) top = std::max<int>(top, r.steps);
            height = static_cast<float>(top) * tt->params.height_step;
        }
        if (tt->topology != nullptr) {
            // What the terrain actually OCCUPIES -- not the flat slab its tiles are STORED as,
            // which is what the field's tiles_x/tiles_y would describe (world/tile_grid.h).
            glm::vec3 local_centre(0.0f);
            float r = 0.0f;
            tt->topology->world_bounds(tt->params, height, local_centre, r);
            const glm::vec3 centre = glm::vec3(world * glm::vec4(local_centre, 1.0f));
            lo = glm::min(lo, centre - glm::vec3(r));
            hi = glm::max(hi, centre + glm::vec3(r));
            return true;
        }
        const float authored = static_cast<float>(tt->params.tiles_for_grid(0));
        const float tiles_x  = baked ? static_cast<float>(tt->field.geometry().tiles_x) : authored;
        const float tiles_y  = baked ? static_cast<float>(tt->field.geometry().tiles_y) : authored;
        const glm::vec3 extent(tiles_x * tt->params.tile_size, tiles_y * tt->params.tile_size, height);
        if (extent.x <= 0.0f || extent.y <= 0.0f) return false;
        for (int i = 0; i < 8; ++i) {
            const glm::vec3 c((i & 1) ? extent.x : 0.0f, (i & 2) ? extent.y : 0.0f, (i & 4) ? extent.z : 0.0f);
            const glm::vec3 w = glm::vec3(world * glm::vec4(c, 1.0f));
            lo = glm::min(lo, w);
            hi = glm::max(hi, w);
        }
        return true;
    }
    if (meshes_only) return false;
    const glm::vec3 p(world[3]);
    lo = glm::min(lo, p - glm::vec3(0.5f));
    hi = glm::max(hi, p + glm::vec3(0.5f));
    return true;
}

void EditorApp::extract_material_(ObjectId id, const Node& comp) {
    const std::string base = get_string(*doc_.find(id), "name", "material");
    std::string name = base;
    std::transform(name.begin(), name.end(), name.begin(), ::tolower);
    for (char& ch : name) if (!std::isalnum(static_cast<unsigned char>(ch))) ch = '_';
    const std::string n = unique_asset_name_("materials", name);
    // Into whatever tag folder the asset browser is filtered to, like every other New Asset.
    const std::string dir = assets_panel_->new_asset_dir_("materials");
    const fs::path path = project_.assets() / dir / (n + ".yaml");
    Node m = comp.at("material");
    erase_key(m, "base");
    try {
        fs::create_directories(path.parent_path());
        coopa::yaml::save_document(path, m);
        project_.refresh();
    } catch (const std::exception& e) {
        log_error(std::string("Extract failed: ") + e.what());
        return;
    }
    // A reference carries no tag folder: assets resolve by type and name, so re-tagging the
    // material later does not break the objects using it.
    Node c = comp;
    c["material"] = Node("materials/" + n);
    instances_panel_->edit_component_(id, c, "Extract Material");
    log_info("Extracted material to " + dir + "/" + n + ".yaml");
    assets_panel_->open_asset(AssetType::Material, dir + "/" + n + ".yaml");
}

void EditorApp::add_mesh_to_scene_(const std::string& item, std::optional<glm::vec3> at) {
    if (playing()) return;
    std::string key = fs::path(item).stem().string();
    Node obj = doc_.make_object(doc_.unique_name(key));
    set_object_position_(obj, at.value_or(spawn_point_()));
    Node mr = default_component("MeshRenderer");
    mr["mesh_path"] = Node(mesh_ref(item));
    obj["components"].as_seq().push_back(mr);
    after_structure_change_(doc_.add_object(obj, 0, -1, "Add " + key));
}

void EditorApp::assign_material_(const std::string& item, ObjectId only) {
    if (playing()) return;
    std::string ref = item.substr(0, item.size() - fs::path(item).extension().string().size());
    std::vector<ObjectId> targets = only ? std::vector<ObjectId>{only} : doc_.selection();
    for (ObjectId id : targets) {
        const int ci = doc_.find_component(id, "MeshRenderer");
        if (ci < 0) continue;
        Node c = doc_.find(id)->at("components").as_seq()[static_cast<size_t>(ci)];
        c["material"] = Node(ref);
        apply_(doc_.set_component(id, ci, c, "Assign Material"));
    }
}

void EditorApp::draw_mesh_tools_(imm::Context& ctx) {
    auto& md = mesh_;
    std::string name = md.name;
    if (ctx.input_text("Name", &name) && !name.empty()) md.name = name;
    ctx.label_dim(md.path.empty() ? std::string("(not saved yet: meshes/") + md.name + ".yaml)" : project_.relative(md.path));
    ctx.label_dim(std::to_string(md.mesh.positions.size()) + " verts  " + std::to_string(md.mesh.faces.size()) + " faces  " +
                  std::to_string(md.mesh.triangle_count()) + " tris" + (md.dirty() ? "  (modified)" : ""));
    if (ctx.button("Save Mesh", 120)) save_mesh();
    ctx.same_line();
    if (ctx.button("Make Object Asset", 150)) {
        if (md.path.empty() || md.dirty()) save_mesh();
        if (!md.path.empty()) assets_panel_->create_object_asset_from_mesh_(project_.relative(md.path));
    }
    ctx.tooltip("Make Object Asset\nWrites objects/<mesh>.yaml: an object with a MeshRenderer using this mesh, ready to place in scenes");
    ctx.spacing();
    if (ctx.collapsing_header("Select")) {
        if (ctx.button("All (A)", 90)) md.selection.select_all(md.mesh);
        ctx.same_line();
        if (ctx.button("None", 70)) md.selection.clear();
        ctx.same_line();
        if (ctx.button("Linked (L)", 90)) select_linked(md.mesh, md.selection);
    }
    if (ctx.collapsing_header("Modelling")) {
        ctx.drag_float("Extrude dist", &extrude_dist_, 0.01f, -100.0f, 100.0f);
        if (ctx.button("Extrude (Ctrl+E)", -1)) extrude_();
        ctx.drag_float("Inset amount", &inset_amount_, 0.005f, 0.0f, 0.99f);
        if (ctx.button("Inset (I)", -1)) md.edit("Inset", [&](EditMesh& m, MeshSelection& s) { inset_faces(m, s, inset_amount_); });
        ctx.drag_float("Bevel width", &bevel_width_, 0.005f, 0.0f, 10.0f);
        if (ctx.button("Bevel (Ctrl+B)", -1)) md.edit("Bevel", [&](EditMesh& m, MeshSelection& s) { bevel_edges(m, s, bevel_width_); });
        if (ctx.button("Delete (X)", -1)) md.edit("Delete", [](EditMesh& m, MeshSelection& s) { delete_selection(m, s); });
        if (ctx.button("Merge at Center (M)", -1)) md.edit("Merge", [](EditMesh& m, MeshSelection& s) { merge_at_center(m, s); });
        ctx.drag_float("Merge distance", &merge_dist_, 0.0005f, 0.0f, 10.0f, "%.4f");
        if (ctx.button("Merge by Distance", -1)) {
            size_t removed = 0;
            md.edit("Merge by Distance", [&](EditMesh& m, MeshSelection& s) { removed = merge_by_distance(m, s, merge_dist_); });
            log_info("Merged " + std::to_string(removed) + " vertices");
        }
        if (ctx.button("Flip Normals", -1)) md.edit("Flip Normals", [](EditMesh& m, MeshSelection& s) { flip_normals(m, s); });
        if (ctx.button("Shade Smooth", -1)) md.edit("Shade Smooth", [](EditMesh& m, MeshSelection& s) { set_smooth(m, s, true); });
        if (ctx.button("Shade Flat", -1)) md.edit("Shade Flat", [](EditMesh& m, MeshSelection& s) { set_smooth(m, s, false); });
    }
    if (ctx.collapsing_header("UVs")) {
        ctx.drag_float("Box scale", &uv_scale_, 0.01f, 0.001f, 1000.0f);
        if (ctx.button("Box Project", -1)) md.edit("Box UV", [&](EditMesh& m, MeshSelection& s) { uv_box_project(m, s, uv_scale_); });
        if (ctx.button("Planar X", 80)) md.edit("Planar UV", [](EditMesh& m, MeshSelection& s) { uv_planar_project(m, s, 0); });
        ctx.same_line();
        if (ctx.button("Planar Y", 80)) md.edit("Planar UV", [](EditMesh& m, MeshSelection& s) { uv_planar_project(m, s, 1); });
        ctx.same_line();
        if (ctx.button("Planar Z", 80)) md.edit("Planar UV", [](EditMesh& m, MeshSelection& s) { uv_planar_project(m, s, 2); });
    }
    if (ctx.collapsing_header("Selection Transform", false)) {
        const auto vs = md.selection.affected_vertices(md.mesh);
        if (!vs.empty()) {
            glm::vec3 c = selection_center(md.mesh, md.selection);
            glm::vec3 nc = c;
            if (ctx.drag_floatn("Center", &nc.x, 3, 0.01f)) {
                const glm::vec3 d = nc - c;
                md.edit("Move Vertices", [&](EditMesh& m, MeshSelection& s) { translate_selection(m, s, d); }, "sel_center");
            }
            if (ctx.last_deactivated()) md.undo.end_merge();
        } else {
            ctx.label_dim("Nothing selected.");
        }
    }
}

void EditorApp::extrude_() {
    auto& md = mesh_;
    if (md.selection.mode == SelectMode::Edge) {
        glm::vec3 n(0, 0, extrude_dist_);
        md.edit("Extrude Edges", [&](EditMesh& m, MeshSelection& s) { extrude_edges(m, s, n); });
    } else {
        md.edit("Extrude", [&](EditMesh& m, MeshSelection& s) { extrude_faces(m, s, extrude_dist_); });
    }
}

void EditorApp::draw_material_editor_(imm::Context& ctx) {
    auto& md = material_;
    // Name first: renaming here goes through Project::rename_asset(), which rewrites every
    // scene, object and material that refers to it, so the rename cannot orphan anything.
    {
        std::string name = fs::path(md.ref).stem().string();
        if (ctx.input_text("Name", &name) && !name.empty() && name != fs::path(md.ref).stem().string()) {
            const std::string from = md.ref + ".yaml";
            const std::string parent = fs::path(md.ref).parent_path().string();
            const std::string to = (parent.empty() ? std::string("materials") : parent) + "/" + name + ".yaml";
            if (md.dirty()) save_material();
            const std::vector<std::string> touched = project_.rename_asset(from, to);
            project_.refresh();
            assets_panel_->open_asset(AssetType::Material, to);
            log_info("Renamed to " + to + (touched.empty() ? "" : "  (" + std::to_string(touched.size()) + " file(s) updated)"));
        }
    }
    ctx.label_dim(md.ref + (md.dirty() ? "  (modified)" : ""));
    if (ctx.button("Save Material", 130, true, imm::Icon::Save)) save_material();
    ctx.same_line();
    if (ctx.button("Assign to Selected", 150, true, imm::Icon::Material)) assign_material_(md.ref + ".yaml");
    if (ctx.button("Revert", 130, md.dirty(), imm::Icon::Restart) && !md.path.empty()) {
        const fs::path path = md.path;
        const std::string ref = md.ref;
        open_material(path);
        log_info("Reverted " + ref + " to the file on disk");
    }
    ctx.tooltip("Revert\nThrow away the unsaved edits and read the file back from disk");
    ctx.spacing();
    Node before = md.node;
    InspectorEnv env = inspector_env_();
    EditResult r = draw_material_block(ctx, md.node, env);
    if (r.changed) {
        md.commit("Edit " + r.key, before, r.active ? "m:" + r.key : std::string());
        refresh_material_preview_();
    }
    if (r.finished) md.undo.end_merge();
}

std::string EditorApp::setting_text_(const Node* n, const std::string& fallback) {
    if (!n || n->is_null()) return fallback;
    if (n->is_boolean()) return n->get_value<bool>() ? "On" : "Off";
    if (n->is_string()) return n->get_value<std::string>();
    if (n->is_integer()) return std::to_string(n->get_value<int64_t>());
    if (n->is_float_number()) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%g", n->get_value<double>());
        return buf;
    }
    if (n->is_sequence()) {
        std::string out = "[";
        for (const auto& e : n->as_seq()) out += (out.size() > 1 ? ", " : "") + setting_text_(&e, "?");
        return out + "]";
    }
    return "...";
}

std::vector<double> EditorApp::setting_numbers_(const Node& n) {
    if (n.is_boolean()) return {n.get_value<bool>() ? 1.0 : 0.0};
    if (n.is_integer()) return {static_cast<double>(n.get_value<int64_t>())};
    if (n.is_float_number()) return {n.get_value<double>()};
    std::vector<double> out;
    auto push = [&](const Node& e) {
        const std::vector<double> v = setting_numbers_(e);
        if (v.size() != 1) return false;
        out.push_back(v[0]);
        return true;
    };
    if (n.is_sequence()) {
        for (const auto& e : n.as_seq()) if (!push(e)) return {};
        return out;
    }
    if (n.is_mapping()) {
        for (const char* keys : {"xyzw", "rgba"}) {
            out.clear();
            for (const char* k = keys; *k; ++k) {
                const std::string key(1, *k);
                if (!n.contains(key)) break;
                if (!push(n.at(key))) return {};
            }
            if (!out.empty() && out.size() == n.size()) return out;
        }
    }
    return {};
}

bool EditorApp::equals_project_value_(const FieldDesc& f, const Node& section, const Node& value) {
    Node project;
    if (section.contains(f.key)) {
        project = section.at(f.key);
    } else if (f.tier_driven) {
        return false;
    } else {
        switch (f.kind) {
            case FieldKind::Bool:  project = Node(f.def.x != 0.0f); break;
            case FieldKind::Int:   project = Node(static_cast<int64_t>(std::lround(f.def.x))); break;
            case FieldKind::Float: project = Node(static_cast<double>(f.def.x)); break;
            case FieldKind::Vec3:
            case FieldKind::Color: {
                project = Node::sequence();
                for (int i = 0; i < 3; ++i) project.as_seq().push_back(Node(static_cast<double>(f.def[i])));
                break;
            }
            case FieldKind::Enum:
                if (!f.default_string.empty()) project = Node(f.default_string);
                else if (!f.options.empty()) project = Node(f.options.front());
                else return false;
                break;
            default: return false;
        }
    }
    if (project.is_string() || value.is_string()) {
        return project.is_string() && value.is_string() && project.get_value<std::string>() == value.get_value<std::string>();
    }
    const std::vector<double> a = setting_numbers_(project), b = setting_numbers_(value);
    if (a.empty() || a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::abs(a[i] - b[i]) > 1e-6 * std::max(1.0, std::abs(a[i]))) return false;
    }
    return true;
}

int EditorApp::group_override_count_(const SettingsGroup& g, const std::string& section) const {
    if (!scene_settings_layer_()) return 0;
    int n = g.has_toggle() && doc_.scene_setting(section, g.toggle.key) ? 1 : 0;
    for (const auto& f : g.fields) n += doc_.scene_setting(section, f.key) ? 1 : 0;
    return n;
}

void EditorApp::draw_setting_row_(imm::Context& ctx, const FieldDesc& f, Node& section, const InspectorEnv& env, const std::string& section_name) {
    using I = imm::Icon;
    if (weather_panel_->weather_locks_(section_name, f.key)) {   // the scene's weather drives it (ui/weather.h)
        ctx.push_id(f.key);
        weather_panel_->draw_weather_locked_row_(ctx, f, section_name);
        ctx.pop_id();
        return;
    }
    ctx.push_id(f.key);
    if (f.project_only && scene_settings_layer_() && (section_name == "render" || section_name == "physics")) {
        // Baked in at engine start-up: no scene override, shown read-only.
        const imm::Box rb = ctx.next_box(ctx.style.row_height);
        ctx.text_in(rb, f.display() + ":  " + setting_text_(section.contains(f.key) ? &section.at(f.key) : nullptr, f.def.x != 0.0f ? "On" : "Off") +
                            "   (project)", ctx.style.text_disabled, 0.0f);
        ctx.tooltip(f.display() + "\n" + f.tooltip + "\nProject-wide only: change it in Edit > Project Settings");
        ctx.pop_id();
        return;
    }
    const bool layered = scene_overridable_(section_name, f);
    const Node* over = layered ? doc_.scene_setting(section_name, f.key) : nullptr;
    const bool in_config = section.contains(f.key);

    const glm::vec2 top = ctx.cursor();
    const imm::Box band{top.x - 4.0f, top.y, ctx.available_width() + 4.0f, ctx.style.row_height};
    if (over) {
        ctx.fill(band, et_.chrome.setting_override);
        ctx.fill(imm::Box{band.x, band.y + 1.0f, 2.0f, band.h - 2.0f}, et_.chrome.setting_override_bar);
    }

    if (layered) {
        // Edit a view of the project's section with this scene's value on top.
        Node view = section;
        if (over) view[f.key] = *over;
        const EditResult r = draw_field(ctx, f, view, env);
        if (over) ctx.tooltip(f.display() + "\nOverridden by this scene -- Scene: " + setting_text_(over) +
                              "   Project: " + setting_text_(in_config ? &section.at(f.key) : nullptr) +
                              "\nRight-click to revert or apply to the project");
        if (r.changed) {
            const Node* value = view.contains(f.key) ? &view.at(f.key) : nullptr;
            // Back to the project's value: no override left (the tint goes with it).
            if (value && equals_project_value_(f, section, *value)) value = nullptr;
            settings_edit_was_scene_ = true;
            apply_(doc_.set_scene_setting(section_name, f.key, value, "Override " + section_name + "." + f.key,
                                          r.active ? "set:" + section_name + "." + f.key : std::string()));
        }
        if (r.finished) doc_.end_merge();
    } else {
        const Node before = config_.node;
        const EditResult r = draw_field(ctx, f, section, env);
        if (r.changed) commit_setting_(before, section_name, f, r.active);
        if (r.finished) config_.undo.end_merge();
    }

    const imm::Box row{band.x, band.y, band.w, std::max(band.h, ctx.cursor().y - top.y)};
    setting_context_menu_(ctx, row, f, section, section_name);
    ctx.pop_id();
}

void EditorApp::setting_context_menu_(imm::Context& ctx, const imm::Box& row, const FieldDesc& f, Node& section, const std::string& section_name) {
    using I = imm::Icon;
    const bool layered = scene_overridable_(section_name, f);
    const Node* over = layered ? doc_.scene_setting(section_name, f.key) : nullptr;
    const bool in_config = section.contains(f.key);
    if (ctx.is_hovered(row) && ctx.input().released[1]) ctx.open_popup("setting_ctx");
    if (ctx.begin_popup("setting_ctx", 230)) {
        if (layered) {
            if (ctx.menu_item("Revert to Project Setting", "", nullptr, over != nullptr, I::Restart)) {
                settings_edit_was_scene_ = true;
                apply_(doc_.set_scene_setting(section_name, f.key, nullptr, "Revert " + section_name + "." + f.key));
            }
            if (ctx.menu_item("Apply to Project Settings", "", nullptr, over != nullptr, I::Save)) {
                // Into config.yaml (the project's value), then drop the now-redundant override.
                const Node value = *over;
                const Node before = config_.node;
                section[f.key] = value;
                commit_setting_(before, section_name, f, false);
                settings_edit_was_scene_ = true;
                apply_(doc_.set_scene_setting(section_name, f.key, nullptr, "Apply " + section_name + "." + f.key + " to project"));
            }
            // No Reset to Default here: resetting config.yaml is a project action (Project
            // Settings), and from a scene it would leave this scene's override -- and its tint.
            ctx.end_popup();
            return;
        }
        if (ctx.menu_item("Reset to Default", "", nullptr, in_config, I::Restart)) {
            const Node before = config_.node;
            erase_key(section, f.key);
            commit_setting_(before, section_name, f, false);
        }
        ctx.tooltip("Reset to Default\nRemoves the key from config.yaml so its quality preset / engine default applies");
        ctx.end_popup();
    }
}

void EditorApp::commit_setting_(const Node& before, const std::string& section_name, const FieldDesc& f, bool merging) {
    settings_edit_was_scene_ = false;
    config_.commit("Edit " + section_name + "." + f.key, before, merging ? "cfg:" + f.key : std::string());
    if (section_name == "render" || section_name == "physics") apply_config_live();
    if (f.project_only) log_info(f.key + " applies after Render > Restart Editor Engine");
}

glm::mat4 EditorApp::mesh_world_() {
    if (!asset_view_() && edit_object_) {
        if (auto* live = sync_.live(edit_object_); live && live->get_transform()) return live->get_transform()->transform().get_world_matrix();
    }
    return glm::mat4(1.0f);
}

void EditorApp::draw_viewport_(imm::Context& ctx, const imm::Box& area, bool mesh_edit) {
    if (active_type_ == AssetType::UI) { ui_canvas_panel_->draw_ui_view_(ctx, area); return; }   // the UI designer (ui/ui_canvas.h)
    if (active_type_ == AssetType::NodeGraph) { node_graph_panel_->draw_graph_view_(ctx, area); return; }   // the node canvas (ui/node_graph.h)
    const imm::Box hb = area_header_(ctx, area);
    viewport_chrome_panel_->draw_viewport_header_(ctx, hb, mesh_edit);
    viewport_box_ = imm::Box{area.x, hb.bottom(), area.w, std::max(1.0f, area.h - hb.h)};
    // Now, not only in pre_render_: the bars below (and picking) read the display rect, and
    // one from last frame's box leaves a sliver of the black overlay clear uncovered.
    sync_display_region_();
    ctx.push_clip(viewport_box_);
    // In fill mode the render matches the panel; bars only show while a resize waits out
    // the pipeline-rebuild debounce (Engine::update_fill_extent_). Painted like Blender's
    // viewport background rather than leaving them black.
    if (auto vpr = view_proj_()) {
        const imm::Box r = vpr->rect.intersect(viewport_box_);
        if (!r.empty()) {
            const glm::vec4 bars{0.23f, 0.23f, 0.23f, 1.0f};
            ctx.fill({viewport_box_.x, viewport_box_.y, viewport_box_.w, r.y - viewport_box_.y}, bars);
            ctx.fill({viewport_box_.x, r.bottom(), viewport_box_.w, viewport_box_.bottom() - r.bottom()}, bars);
            ctx.fill({viewport_box_.x, r.y, r.x - viewport_box_.x, r.h}, bars);
            ctx.fill({r.right(), r.y, viewport_box_.right() - r.right(), r.h}, bars);
        }
    }
    handle_viewport_input_(ctx, mesh_edit);
    draw_viewport_overlay_(ctx, mesh_edit);
    if (modal_.active()) {
        std::string h = modal_.header();
        if (proportional_live_()) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "   Proportional: %.3f (%s, wheel resizes)", proportional_.radius,
                          falloff_name(proportional_.falloff));
            h += buf;
        }
        const imm::Box b{viewport_box_.x + (show_toolbar_ ? ui::k_tool_size + 20 : 10), viewport_box_.bottom() - 34, ctx.text_width(h) + 18, 24};
        ctx.fill_rounded(b, et_.viewport.modal_backdrop);
        ctx.text_in(b, h, ctx.style.text);
    }
    if (playing() && !asset_view_()) {
        const std::string h = game_focused_ ? "Esc to release the mouse" : "Click to control the game";
        const float w = ctx.text_width(h) + 18;
        const imm::Box b{viewport_box_.center().x - w * 0.5f, viewport_box_.y + 8, w, 24};
        ctx.fill_rounded(b, et_.viewport.modal_backdrop);
        ctx.text_in(b, h, ctx.style.text);
    }
    // Furniture last, so it draws over the overlays (its rects were excluded from input).
    mesh_tools_panel_->draw_last_op_panel_(ctx, viewport_box_);
    if (show_toolbar_ && !viewport_chrome_panel_->preview_only_view_()) viewport_chrome_panel_->draw_toolbar_(ctx, mesh_edit);
    if (show_overlays_ || true) viewport_chrome_panel_->draw_nav_gizmo_(ctx);
    if (show_sidebar_) viewport_chrome_panel_->draw_sidebar_(ctx, mesh_edit);
    ctx.pop_clip();
    draw_viewport_popups_(ctx, mesh_edit);
    // Asset drops into the viewport.
    if (!mesh_edit && !asset_view_()) {
        if (auto dropped = ctx.drop_target("asset", viewport_box_)) {
            const std::string& item = *dropped;
            switch (assets_panel_->asset_type_of_(item)) {
                case AssetType::Object: assets_panel_->place_object_asset(item, ground_point_(ctx.mouse())); break;
                case AssetType::UI: ui_canvas_panel_->place_ui_asset(item); break;   // a HUD / menu the scene starts with
                case AssetType::Mesh: add_mesh_to_scene_(item, ground_point_(ctx.mouse())); break;
                case AssetType::Material: {
                    const ObjectId hit = pick_object(ctx.mouse());
                    if (hit) assign_material_(item, hit);
                    break;
                }
                default: assets_panel_->open_asset(assets_panel_->asset_type_of_(item), item); break;
            }
        }
    } else if (active_type_ == AssetType::Mesh) {
        // A material dropped on the mesh previews on the slot under the cursor.
        if (auto dropped = ctx.drop_target("asset", viewport_box_); dropped && assets_panel_->asset_type_of_(*dropped) == AssetType::Material) {
            const std::string ref = dropped->substr(0, dropped->size() - fs::path(*dropped).extension().string().size());
            uint32_t slot = 0;
            if (auto vp2 = view_proj_()) {
                glm::vec3 o, d;
                mesh_tools_panel_->mesh_local_ray_(*vp2, ctx.mouse(), o, d);
                if (auto hit = mesh_tools_panel_->mesh_bvh_().raycast(mesh_.mesh, o, d)) slot = mesh_.mesh.faces[hit->face].slot;
            }
            if (slot_preview_materials_.size() <= slot) slot_preview_materials_.resize(slot + 1);
            slot_preview_materials_[slot] = ref;
            assets_panel_->apply_slot_preview_materials_();
        }
    }
}

glm::vec3 EditorApp::ground_point_(glm::vec2 px) {
    auto vp = view_proj_();
    if (!vp) return spawn_point_();
    glm::vec3 o, d;
    vp->ray(px, o, d);
    if (std::abs(d.z) < 1e-5f) return spawn_point_();
    const float t = -o.z / d.z;
    if (t < 0) return spawn_point_();
    const glm::vec3 p = o + d * t;
    return glm::vec3(std::round(p.x * 4) / 4, std::round(p.y * 4) / 4, 0.0f);
}

glm::vec3 EditorApp::surface_point_(glm::vec2 px) {
    auto vp = view_proj_();
    if (!vp) return spawn_point_();
    glm::vec3 o, d;
    vp->ray(px, o, d);
    float best = 1e30f;
    for (const auto& [id, live] : sync_.live_objects()) {
        const Node* node = doc_.find(id);
        if (!node || !live || !live->active() || !live->get_transform()) continue;
        const CachedMesh* cm = mesh_for_object_(*node);
        if (!cm) continue;
        const glm::mat4 world = live->get_transform()->transform().get_world_matrix();
        for (const auto& f : cm->mesh.faces) {
            for (size_t k = 1; k + 1 < f.corners.size(); ++k) {
                const glm::vec3 a = glm::vec3(world * glm::vec4(cm->mesh.positions[f.corners[0].v], 1));
                const glm::vec3 b = glm::vec3(world * glm::vec4(cm->mesh.positions[f.corners[k].v], 1));
                const glm::vec3 c = glm::vec3(world * glm::vec4(cm->mesh.positions[f.corners[k + 1].v], 1));
                if (auto t = ray_triangle(o, d, a, b, c); t && *t < best) best = *t;
            }
        }
    }
    if (best < 1e29f) return o + d * best;
    if (std::abs(d.z) > 1e-5f && -o.z / d.z > 0) return o + d * (-o.z / d.z);
    return spawn_point_();
}

void EditorApp::handle_viewport_input_(imm::Context& ctx, bool mesh_edit) {
    const auto& in = ctx.input();
    const glm::vec2 m = ctx.mouse();
    const bool alt = has(in.mods, Mods::Alt);
    const bool shift = has(in.mods, Mods::Shift);
    const bool ctrl = has(in.mods, Mods::Control) || has(in.mods, Mods::Super);
    // The toolbar, navigation gizmo and sidebar are drawn after this (on top); clicks on
    // them must not select or navigate.
    const bool hovered = ctx.is_hovered(viewport_box_) && !viewport_chrome_panel_->over_viewport_chrome_(m, mesh_edit);
    viewport_hovered_ = hovered;
    // Pinches are taken every frame, so one made over another panel never lands here later.
    const double pinch = trackpad::take_magnify() + std::exchange(pinch_override_, 0.0);
    // Play mode: a click in the viewer hands the game the keyboard and mouse.
    if (playing() && !asset_view_()) {
        if (!game_focused_ && hovered && in.pressed[0]) set_game_focus_(true);
        return;
    }
    const auto vp = view_proj_();
    if (!vp) return;

    // --- a running modal operator owns all input ---
    if (modal_.active()) {
        run_modal_(ctx, *vp, ctrl, shift);
        return;
    }
    if (bone_modal_.active()) {
        run_bone_modal_(ctx, *vp, ctrl, shift);
        // The modal ended this frame: a confirm leaves a changed pose, a cancel the old one
        // (which pose_push_undo_ sees as no change and drops).
        if (!bone_modal_.active() && pose_modal_pending_) {
            pose_modal_pending_ = false;
            const size_t steps = pose_undo_steps_.size();
            pose_push_undo_("Pose Bones", std::move(pose_modal_before_));
            pose_modal_before_ = PoseSnapshot{};
            // Auto-Key: a confirmed pose is keyed at the playhead straight away.
            if (anim_record_ && rig_pose_clip_.open() && pose_undo_steps_.size() > steps) rig_pose_insert_keys_();
        }
        return;
    }
    if (rig_edit_modal_.active()) {
        run_rig_edit_modal_(ctx, *vp, ctrl, shift);
        return;
    }
    if (pending_extrude_ && mesh_edit) {
        pending_extrude_ = false;
        extrude_interactive_(*vp, ctx.is_hovered(viewport_box_) ? m : viewport_box_.center());
        return;
    }
    if (pending_modal_kind_ != ModalKind::None && (hovered || ctx.is_hovered(viewport_box_))) {
        const ModalKind k = pending_modal_kind_;
        pending_modal_kind_ = ModalKind::None;
        start_modal_(k, *vp, m, mesh_edit, pending_modal_axis_);
        pending_modal_axis_.reset();
        return;
    }

    // --- Alt+click loop / ring select (edit mode); Alt+drag still navigates ---
    if (mesh_edit && hovered && in.pressed[0] && alt && !loopcut_.active) {
        alt_click_ = true;
        alt_press_ = m;
        alt_shift_ = shift;
        alt_ctrl_ = ctrl;
    }
    if (alt_click_) {
        if (in.released[0]) {
            alt_click_ = false;
            if (glm::distance(m, alt_press_) <= 4.0f) mesh_tools_panel_->loop_select_at_(alt_press_, alt_ctrl_, alt_shift_);
            return;
        }
        if (!in.down[0]) { alt_click_ = false; }
        else if (glm::distance(m, alt_press_) > 4.0f) {
            alt_click_ = false;
            nav_active_ = true;
            nav_button_ = 0;
            nav_mode_ = alt_shift_ ? 1 : alt_ctrl_ ? 2 : 0;
        } else {
            return;
        }
    }

    // --- navigation ---
    const bool nav_press = hovered && (in.pressed[2] || (in.pressed[0] && alt && !mesh_edit));
    if (nav_press) {
        nav_active_ = true;
        nav_button_ = in.pressed[2] ? 2 : 0;
        nav_mode_ = shift ? 1 : ctrl ? 2 : 0;
    }
    if (nav_active_) {
        if (!in.down[nav_button_]) nav_active_ = false;
        else if (in.mouse_delta != glm::vec2(0.0f)) {
            if (nav_mode_ == 1) camera_.pan(in.mouse_delta, viewport_box_.h);
            else if (nav_mode_ == 2) camera_.dolly(-in.mouse_delta.y * 0.05f);
            else camera_.orbit(in.mouse_delta);
        }
        return;
    }
    if (loopcut_.active) {
        if (mesh_edit) mesh_tools_panel_->run_loop_cut_(ctx, *vp, hovered);
        else loopcut_.active = false;
        return;
    }
    if (curve_pen_panel_->in_pen_mode_()) {
        // The Pen owns clicks in the viewport, as a brush mode does: a click places a point
        // rather than re-selecting, so object picking must not also run.
        if (hovered && !ctx.popup_hovered()) scroll_navigate_(in, pinch, shift, ctrl);
        curve_pen_panel_->handle_pen_input_(ctx, *vp, hovered);
        return;
    }
    if (paint_panel_->in_brush_mode_()) {
        // Scroll navigation stays (below is skipped), so handle it here first.
        if (hovered && !ctx.popup_hovered() && !stroke_.active && !paint_stroke_.active && !terrain_panel_->terrain_stroke_.active && !tile_mode_panel_->tile_stroke_.active) scroll_navigate_(in, pinch, shift, ctrl);
        if (hovered && in.pressed[1]) ctx.open_popup("mode_menu_vp", m);
        if (terrain_panel_->in_terrain_mode_()) terrain_panel_->handle_terrain_input_(ctx, *vp, hovered);
        else if (instance_paint_panel_->in_instance_mode_()) instance_paint_panel_->handle_instance_input_(ctx, *vp, hovered);
        else if (tile_mode_panel_->in_tile_mode_()) tile_mode_panel_->handle_tile_input_(ctx, *vp, hovered);
        else if (in_sculpt_mode_()) sculpt_panel_->handle_sculpt_input_(ctx, *vp, hovered);
        else paint_panel_->handle_paint_input_(ctx, *vp, hovered);
        return;
    }
    if (hovered && !ctx.popup_hovered()) scroll_navigate_(in, pinch, shift, ctrl);

    // --- gizmo (the Move / Rotate / Scale tools) ---
    bool gizmo_took_mouse = false;
    const bool can_edit = !(playing() && !asset_view_());
    if (tool_ != Tool::Select && show_gizmo_ && can_edit) {
        gizmo_.mode = tool_ == Tool::Move ? GizmoMode::Translate : tool_ == Tool::Rotate ? GizmoMode::Rotate : GizmoMode::Scale;
        glm::vec3 pivot;
        glm::mat3 basis(1.0f);
        if (gizmo_target_(mesh_edit, pivot, basis)) {
            if (snap_adaptive_) gizmo_.translate_snap = grid_step_();
            const GizmoDelta g = gizmo_.update(*vp, pivot, basis, m, in.pressed[0] && !alt, in.down[0], in.released[0], ctrl != snap_on_,
                                               hovered && !ctx.popup_hovered());
            gizmo_took_mouse = g.active || gizmo_.hot_axis() >= 0;
            if (g.started) begin_transform_(mesh_edit);
            if (g.active) {
                const int kind = gizmo_.mode == GizmoMode::Translate ? 0 : gizmo_.mode == GizmoMode::Rotate ? 1 : 2;
                apply_transform_(mesh_edit, kind, g.translate, g.rotate_axis, g.rotate_deg, g.scale, basis);
                if (mesh_edit && proportional_.enabled) {
                    draw_proportional_circle_(ctx, *vp, prop_pivot_ + (kind == 0 ? g.translate : glm::vec3(0.0f)));
                }
            }
            if (g.finished) { if (mesh_edit) mesh_.undo.end_merge(); else doc_.end_merge(); }
        }
    }

    // --- 3D cursor (Shift+RMB) and context menu (RMB) ---
    if (hovered && in.pressed[1]) {
        if (shift) cursor3d_ = surface_point_(m);
        else ctx.open_popup(mesh_edit ? "vp_mesh_ctx" : rig_edit_mode_() ? "vp_rig_ctx" : "vp_obj_ctx", m);
    }

    // --- click / box select ---
    if (tool_ == Tool::Cursor && hovered && in.pressed[0] && !alt) {
        cursor3d_ = surface_point_(m);   // the Cursor tool: click places the 3D cursor
        return;
    }
    if (!gizmo_took_mouse && hovered && in.pressed[0] && !alt) {
        select_press_ = m;
        select_pending_ = true;
    }
    if (select_pending_ && in.down[0] && glm::distance(m, select_press_) > 5.0f) box_selecting_ = true;
    if (select_pending_ && in.released[0]) {
        if (!mesh_edit && rig_pose_mode_()) {
            if (box_selecting_) rig_pose_box_select_(select_press_, m, shift, ctrl);
            else rig_pose_click_select_(m, shift);
        }
        else if (!mesh_edit && rig_edit_mode_()) {
            if (box_selecting_) rig_edit_box_select_(*vp, select_press_, m, shift, ctrl);
            else rig_edit_click_select_(*vp, m, shift);
        }
        else if (box_selecting_) box_select_(mesh_edit, select_press_, m, shift, ctrl);
        else if (mesh_edit) mesh_tools_panel_->pick_mesh_element_(m, shift);
        else {
            const ObjectId id = click_pick_(m);   // cycles past the selection on a repeat click
            if (id == 0) { if (!shift) doc_.clear_selection(); }
            else if (shift) {
                // Blender: shift-click makes an unselected object active-selected, and an
                // already active one deselected.
                if (doc_.is_selected(id) && doc_.primary() == id) doc_.select(id, true);
                else { if (doc_.is_selected(id)) doc_.select(id, true); doc_.select(id, true); }
            } else doc_.select(id);
        }
        select_pending_ = box_selecting_ = false;
    }
    if (!in.down[0] && !in.released[0]) select_pending_ = box_selecting_ = false;
    if (box_selecting_) {
        const imm::Box r{std::min(select_press_.x, m.x), std::min(select_press_.y, m.y),
                         std::abs(m.x - select_press_.x), std::abs(m.y - select_press_.y)};
        ctx.fill(r, et_.viewport.box_select_fill);
        ctx.outline(r, et_.viewport.box_select_outline);
    }

    if (hovered && !ctx.wants_keyboard() && !ctx.any_popup_open()) viewport_keymap_(ctx, *vp, mesh_edit, can_edit);
}

void EditorApp::viewport_keymap_(imm::Context& ctx, const ViewProj& vp, bool mesh_edit, bool can_edit) {
    const glm::vec2 m = ctx.mouse();
    // Blender's I in Object Mode: key the selected rig objects on the Timeline's clip.
    if (!mesh_edit && can_edit && !paint_panel_->in_brush_mode_() && anim_rig_ && !rig_pose_mode_() && !rig_edit_mode_() && ctx.shortcut(Key::I)) {
        timeline_panel_->anim_insert_keys_();
    }
    // --- views (any mode) ---
    if (ctx.shortcut(Key::Kp1)) camera_.axis_view('f', false);
    if (ctx.shortcut(Key::Kp1, Mods::Control)) camera_.axis_view('f', true);
    if (ctx.shortcut(Key::Kp3)) camera_.axis_view('r', false);
    if (ctx.shortcut(Key::Kp3, Mods::Control)) camera_.axis_view('r', true);
    if (ctx.shortcut(Key::Kp7)) camera_.axis_view('t', false);
    if (ctx.shortcut(Key::Kp7, Mods::Control)) camera_.axis_view('t', true);
    if (ctx.shortcut(Key::Kp5)) camera_.set_ortho(!camera_.ortho);
    if (ctx.shortcut(Key::Kp0)) view_through_scene_camera_();
    if (ctx.shortcut(Key::Kp0, Mods::Control | Mods::Alt)) align_scene_camera_to_view_();
    if (ctx.shortcut(Key::Kp4)) camera_.turn(-15.0f, 0.0f);
    if (ctx.shortcut(Key::Kp6)) camera_.turn(15.0f, 0.0f);
    if (ctx.shortcut(Key::Kp8)) camera_.turn(0.0f, -15.0f);
    if (ctx.shortcut(Key::Kp2)) camera_.turn(0.0f, 15.0f);
    if (ctx.shortcut(Key::KpAdd) || ctx.shortcut(Key::Equal)) camera_.dolly(1.0f);
    if (ctx.shortcut(Key::KpSubtract) || ctx.shortcut(Key::Minus)) camera_.dolly(-1.0f);
    // Frame Selected: numpad . (Blender), . on the main keyboard (no numpad needed) in every
    // mode, and F where F is free -- Edit Mode's F is Make Face, the brush modes' F is radius.
    if (ctx.shortcut(Key::KpDecimal) || ctx.shortcut(Key::Period)) frame_selected();
    if (!mesh_edit && !paint_panel_->in_brush_mode_() && ctx.shortcut(Key::F)) frame_selected();
    if (ctx.shortcut(Key::Home)) frame_all();
    if (ctx.shortcut(Key::GraveAccent)) ctx.open_popup("vp_view_menu", m);
    if (ctx.shortcut(Key::Z)) ctx.open_popup("vp_shading_menu", m);
    if (ctx.shortcut(Key::Z, Mods::Alt)) {
        xray_ = !xray_;
        log_info(xray_ ? "X-Ray on (Alt Z toggles)" : "X-Ray off");
    }
    if (ctx.shortcut(Key::Z, Mods::Shift)) set_shading(shading_ == Shading::Wireframe ? Shading::Solid : Shading::Wireframe);
    if (ctx.shortcut(Key::N)) show_sidebar_ = !show_sidebar_;
    if (ctx.shortcut(Key::T)) show_toolbar_ = !show_toolbar_;
    if (ctx.shortcut(Key::F3)) engine_.debug_overlay().cycle();
    if (ctx.shortcut(Key::B)) tool_ = Tool::Select;
    if (ctx.shortcut(Key::Space, Mods::Control)) maximized_ = !maximized_;
    if (ctx.shortcut(Key::S, Mods::Shift)) ctx.open_popup("vp_snap_menu", m);
    if (ctx.shortcut(Key::C, Mods::Shift)) { cursor3d_ = glm::vec3(0.0f); frame_all(); }
    if (ctx.shortcut(Key::Space, Mods::Shift)) ctx.open_popup("vp_tool_menu", m);
    if (ctx.shortcut(Key::Tab, Mods::Control)) ctx.open_popup("mode_menu_vp", m);   // Blender's mode pie
    if (!can_edit) return;

    // Tab belongs ABOVE the per-mode dispatch below: Pose and Rig Edit each `return` out of it,
    // so a binding placed after them is unreachable from those modes and Tab becomes a one-way
    // trip into them. It is the mode key in every mode, so it is bound once, here.
    if (ctx.shortcut(Key::Tab)) { toggle_edit_mode_(); return; }

    if (!mesh_edit && rig_pose_mode_()) {
        rig_pose_keymap_(ctx, vp, m);
        return;
    }
    if (!mesh_edit && rig_edit_mode_()) {
        rig_edit_keymap_(ctx, vp, m);
        return;
    }

    if (mesh_edit) {
        auto& md = mesh_;
        // Switching select mode converts the selection; pressing the current mode is a no-op.
        auto set_mode = [&](SelectMode sm) { if (md.selection.mode != sm) convert_selection(md.mesh, md.selection, sm); };
        if (ctx.shortcut(Key::Num1)) set_mode(SelectMode::Vertex);
        if (ctx.shortcut(Key::Num2)) set_mode(SelectMode::Edge);
        if (ctx.shortcut(Key::Num3)) set_mode(SelectMode::Face);
        if (ctx.shortcut(Key::A)) md.selection.select_all(md.mesh);
        if (ctx.shortcut(Key::A, Mods::Alt)) md.selection.clear();
        if (ctx.shortcut(Key::I, Mods::Control)) invert_mesh_selection_();
        if (ctx.shortcut(Key::L, Mods::Control)) select_linked(md.mesh, md.selection);
        if (ctx.shortcut(Key::L)) { mesh_tools_panel_->pick_mesh_element_(m, true); select_linked(md.mesh, md.selection); }
        if (ctx.shortcut(Key::G)) start_modal_(ModalKind::Grab, vp, m, true);
        if (ctx.shortcut(Key::R)) start_modal_(ModalKind::Rotate, vp, m, true);
        if (ctx.shortcut(Key::S)) start_modal_(ModalKind::Scale, vp, m, true);
        if (ctx.shortcut(Key::O)) toggle_proportional();
        if (ctx.shortcut(Key::O, Mods::Shift)) cycle_proportional_falloff();
        if (ctx.shortcut(Key::E)) extrude_interactive_(vp, m);
        if (ctx.shortcut(Key::I)) start_modal_(ModalKind::Inset, vp, m, true);
        if (ctx.shortcut(Key::B, Mods::Control)) start_modal_(ModalKind::Bevel, vp, m, true);
        if (ctx.shortcut(Key::F)) { bool ok = false; md.edit("Make Face", [&](EditMesh& mm, MeshSelection& s) { ok = fill_face(mm, s); }); if (!ok) log_warn("Make Face needs 3+ selected vertices"); }
        if (ctx.shortcut(Key::D, Mods::Shift)) {
            md.edit("Duplicate", [](EditMesh& mm, MeshSelection& s) { duplicate_faces(mm, s); });
            start_modal_(ModalKind::Grab, vp, m, true);
        }
        if (ctx.shortcut(Key::R, Mods::Control)) mesh_tools_panel_->begin_loop_cut();
        if (ctx.shortcut(Key::T, Mods::Control)) md.edit("Triangulate", [](EditMesh& mm, MeshSelection& s) { triangulate(mm, s); });
        if (ctx.shortcut(Key::J, Mods::Alt)) md.edit("Tris to Quads", [](EditMesh& mm, MeshSelection& s) { tris_to_quads(mm, s); });
        if (ctx.shortcut(Key::E, Mods::Control)) mesh_tools_panel_->bridge_selected_();
        if (ctx.shortcut(Key::A, Mods::Shift)) ctx.open_popup("vp_mesh_add", m);
        if (ctx.shortcut(Key::W)) ctx.open_popup("vp_mesh_ctx", m);
        if (ctx.shortcut(Key::X) || ctx.shortcut(Key::Delete)) ctx.open_popup("vp_mesh_delete", m);
        if (ctx.shortcut(Key::M)) ctx.open_popup("vp_mesh_merge", m);
        if (ctx.shortcut(Key::M, Mods::Control)) ctx.open_popup("vp_mesh_mirror", m);
        if (ctx.shortcut(Key::U)) ctx.open_popup("vp_mesh_uv", m);
        if (ctx.shortcut(Key::N, Mods::Alt)) ctx.open_popup("vp_mesh_normals", m);
        return;
    }
    if (asset_view_()) return;
    if (ctx.shortcut(Key::A)) { doc_.clear_selection(); for (ObjectId id : visible_ids_()) doc_.select(id, true); }
    if (ctx.shortcut(Key::A, Mods::Alt)) doc_.clear_selection();
    if (ctx.shortcut(Key::I, Mods::Control)) {
        std::vector<ObjectId> inv;
        for (ObjectId id : visible_ids_()) if (!doc_.is_selected(id)) inv.push_back(id);
        doc_.clear_selection();
        for (ObjectId id : inv) doc_.select(id, true);
    }
    if (ctx.shortcut(Key::G)) start_modal_(ModalKind::Grab, vp, m, false);
    if (ctx.shortcut(Key::R)) start_modal_(ModalKind::Rotate, vp, m, false);
    if (ctx.shortcut(Key::S)) start_modal_(ModalKind::Scale, vp, m, false);
    if (ctx.shortcut(Key::G, Mods::Alt)) clear_transform_(0);
    if (ctx.shortcut(Key::R, Mods::Alt)) clear_transform_(1);
    if (ctx.shortcut(Key::S, Mods::Alt)) clear_transform_(2);
    if (ctx.shortcut(Key::D, Mods::Shift) && !doc_.selection().empty()) {
        duplicate_selected();
        pending_modal_kind_ = ModalKind::Grab;
    }
    if (ctx.shortcut(Key::X)) { if (!doc_.selection().empty()) ctx.open_popup("vp_delete_confirm", m); }
    if (ctx.shortcut(Key::Delete)) delete_selected();
    if (ctx.shortcut(Key::A, Mods::Shift)) ctx.open_popup("vp_add_menu", m);
    if (ctx.shortcut(Key::H)) hide_(doc_.selection());
    if (ctx.shortcut(Key::H, Mods::Shift)) {
        std::vector<ObjectId> others;
        for (ObjectId id : doc_.all_ids()) if (!doc_.is_selected(id) && !doc_.is_ancestor(id, doc_.primary())) others.push_back(id);
        hide_(others);
    }
    if (ctx.shortcut(Key::H, Mods::Alt)) unhide_all_();
    if (ctx.shortcut(Key::P, Mods::Control)) parent_selection_to_active_();
    if (ctx.shortcut(Key::P, Mods::Alt)) ctx.open_popup("vp_clear_parent", m);
}

void EditorApp::draw_viewport_popups_(imm::Context& ctx, bool mesh_edit) {
    auto vp = view_proj_();
    const glm::vec2 m = ctx.mouse();
    if (open_add_menu_) { open_add_menu_ = false; ctx.open_popup("vp_add_menu", m); }
    if (ctx.begin_popup("mode_menu_vp", 170)) {
        viewport_chrome_panel_->draw_mode_menu_items_(ctx);
        ctx.end_popup();
    }
    if (ctx.begin_popup("vp_view_menu", 170)) {
        if (ctx.menu_item("Front", "Num1")) camera_.axis_view('f', false);
        if (ctx.menu_item("Back", "Ctrl Num1")) camera_.axis_view('f', true);
        if (ctx.menu_item("Right", "Num3")) camera_.axis_view('r', false);
        if (ctx.menu_item("Left", "Ctrl Num3")) camera_.axis_view('r', true);
        if (ctx.menu_item("Top", "Num7")) camera_.axis_view('t', false);
        if (ctx.menu_item("Bottom", "Ctrl Num7")) camera_.axis_view('t', true);
        ctx.menu_separator();
        if (ctx.menu_item("Camera", "Num0")) view_through_scene_camera_();
        if (ctx.menu_item("Align Camera to View", "Ctrl Alt Num0")) align_scene_camera_to_view_();
        if (ctx.menu_item("Frame Selected", "F / .")) frame_selected();
        if (ctx.menu_item("Frame All", "Home")) frame_all();
        if (ctx.menu_item(camera_.ortho ? "Perspective" : "Orthographic", "Num5")) camera_.set_ortho(!camera_.ortho);
        ctx.end_popup();
    }
    if (ctx.begin_popup("vp_shading_menu", 150)) {
        bool w = shading_ == Shading::Wireframe, s = shading_ == Shading::Solid, f = shading_ == Shading::Full;
        bool mp = shading_ == Shading::MaterialPreview;
        if (ctx.menu_item("Wireframe", "", &w)) set_shading(Shading::Wireframe);
        if (ctx.menu_item("Solid", "", &s)) set_shading(Shading::Solid);
        if (ctx.menu_item("Material Preview", "", &mp)) set_shading(Shading::MaterialPreview);
        if (ctx.menu_item("Rendered", "", &f)) set_shading(Shading::Full);
        ctx.end_popup();
    }
    if (ctx.begin_popup("vp_tool_menu", 140)) {
        if (ctx.menu_item("Select")) tool_ = Tool::Select;
        if (ctx.menu_item("Move")) tool_ = Tool::Move;
        if (ctx.menu_item("Rotate")) tool_ = Tool::Rotate;
        if (ctx.menu_item("Scale")) tool_ = Tool::Scale;
        ctx.end_popup();
    }
    if (ctx.begin_popup("vp_snap_menu", 210)) {
        if (ctx.menu_item("Cursor to Selected")) { glm::vec3 p; glm::mat3 b; if (gizmo_target_(mesh_edit, p, b)) cursor3d_ = p; }
        if (ctx.menu_item("Cursor to World Origin")) cursor3d_ = glm::vec3(0.0f);
        if (ctx.menu_item("Cursor to Grid")) { const float g = grid_step_(); cursor3d_ = glm::round(cursor3d_ / g) * g; }
        if (ctx.menu_item("Selection to Cursor", "", nullptr, !mesh_edit && !asset_view_())) selection_to_cursor_();
        ctx.end_popup();
    }
    if (ctx.begin_popup("vp_add_menu", 180)) {
        ctx.label_dim("Add");
        if (ctx.begin_menu("Mesh")) {
            for (const auto& p : primitive_names()) if (ctx.menu_item(p)) create_primitive(p);
            ctx.end_menu();
        }
        if (ctx.begin_menu("Light")) {
            if (ctx.menu_item("Sun")) create_with_component("DirectionalLight", "Sun");
            if (ctx.menu_item("Point")) create_with_component("PointLight", "Point Light");
            if (ctx.menu_item("Spot")) create_with_component("SpotLight", "Spot Light");
            if (ctx.menu_item("Environment")) create_with_component("EnvironmentLight", "Environment");
            ctx.end_menu();
        }
        if (ctx.menu_item("Camera")) create_with_component("Camera", "Camera");
        if (ctx.menu_item("Particle System")) create_with_component("ParticleSystem", "Particle System");
        if (ctx.menu_item("Empty")) create_empty();
        if (ctx.menu_item("Reflection Probe")) create_with_component("ReflectionProbe", "Reflection Probe");
        if (ctx.menu_item("Heightmap Terrain")) create_with_component("HeightmapTerrain", "Terrain");
        if (ctx.menu_item("Tile Terrain")) create_with_component("TileTerrain", "Tile Terrain");
        ctx.end_popup();
    }
    if (ctx.begin_popup("vp_delete_confirm", 150)) {
        if (ctx.menu_item("Delete")) delete_selected();
        ctx.end_popup();
    }
    if (ctx.begin_popup("vp_clear_parent", 230)) {
        if (ctx.menu_item("Clear Parent")) { for (ObjectId id : doc_.selection()) apply_(doc_.reparent(id, 0)); }
        if (ctx.menu_item("Clear and Keep Transformation")) clear_parent_keep_transform_();
        ctx.end_popup();
    }
    if (ctx.begin_popup("vp_obj_ctx", 230)) {
        const bool any = !doc_.selection().empty();
        instances_panel_->draw_instance_menu_items_(ctx, doc_.primary());   // Open Object Asset, Revert / Apply overrides
        if (ctx.menu_item("Edit Mode", "Tab", nullptr, any)) toggle_edit_mode_();
        ctx.menu_separator();
        if (ctx.menu_item("Duplicate", "Shift D", nullptr, any)) { duplicate_selected(); pending_modal_kind_ = ModalKind::Grab; }
        if (ctx.menu_item("Delete", "X", nullptr, any)) delete_selected();
        if (ctx.menu_item("Rename", "F2", nullptr, any && !doc_.is_inherited(doc_.primary()))) { rename_id_ = doc_.primary(); rename_frames_ = 0; }
        ctx.menu_separator();
        if (ctx.menu_item("Shade Smooth", "", nullptr, any)) shade_selected_(true);
        if (ctx.menu_item("Shade Flat", "", nullptr, any)) shade_selected_(false);
        ctx.menu_separator();
        if (ctx.menu_item("Parent to Active", "Ctrl P", nullptr, doc_.selection().size() > 1)) parent_selection_to_active_();
        if (ctx.menu_item("Clear Parent (keep transform)", "Alt P", nullptr, any)) clear_parent_keep_transform_();
        ctx.menu_separator();
        if (ctx.menu_item("Hide", "H", nullptr, any)) hide_(doc_.selection());
        if (ctx.menu_item("Unhide All", "Alt H")) unhide_all_();
        if (ctx.menu_item("Frame Selected", "F / .", nullptr, any)) frame_selected();
        if (ctx.menu_item("Set 3D Cursor Here", "Shift RMB")) cursor3d_ = surface_point_(ctx_popup_origin_(m));
        ctx.end_popup();
    }
    // Pose Mode's menu (W): what has no key of its own.
    if (ctx.begin_popup("vp_pose_ctx", 240)) {
        const int active_bone = pose_bones_selected_.empty() ? -1 : pose_bones_selected_.back();
        if (ctx.menu_item("Add IK to Bone", "", nullptr, active_bone >= 0)) add_ik_to_pose_bone(active_bone);
        ctx.tooltip("Add IK to Bone\nMake the selected bone reach for a target: the two bones above it bend to carry it "
                    "there, toward a pole. The target and pole are new empties under the character -- move them in "
                    "Object Mode, or key them, to drive the limb.");
        if (ctx.menu_item("Mirror IK to Other Side")) mirror_pose_ik();
        ctx.tooltip("Mirror IK to Other Side\nGive every _l / _r IK chain its opposite number, with mirrored target and pole");
        if (ctx.menu_item("Bake IK to Clip", "", nullptr, rig_pose_clip_.open())) bake_pose_ik_to_clip();
        ctx.tooltip("Bake IK to Clip\nKey every bone IK moves, at each frame of the open clip, at the pose IK gives it");
        ctx.menu_separator();
        if (ctx.menu_item("Insert Keyframe", "I", nullptr, active_bone >= 0)) rig_pose_insert_keys_();
        if (ctx.menu_item("Mirror Pose", "Ctrl M", nullptr, active_bone >= 0)) mirror_selected_bones_pose_();
        if (ctx.menu_item("Clear Rotation", "Alt R", nullptr, active_bone >= 0)) clear_bone_transform_(1);
        ctx.end_popup();
    }
    // Rig Edit's armature menu (W, or RMB) -- Blender's Armature menu, minus what is already a key.
    if (ctx.begin_popup("vp_rig_ctx", 240)) {
        if (ctx.menu_item("Extrude", "E")) rig_edit_add_or_extrude_(true);
        if (ctx.menu_item("Extrude Mirrored", "Shift E")) rig_edit_extrude_mirrored_();
        ctx.tooltip("Extrude Mirrored\nExtrudes each selected tail and its mirror image across X as a named _l / _r pair, "
                    "and turns X-Axis Mirror on so moving one tip moves the other.");
        if (ctx.menu_item("Duplicate", "Shift D")) rig_edit_duplicate_selected_();
        if (ctx.menu_item("Subdivide")) rig_edit_subdivide_(1);
        if (ctx.menu_item("Subdivide x3")) rig_edit_subdivide_(3);
        if (ctx.menu_item("Fill Between Joints", "F")) rig_edit_fill_();
        if (ctx.menu_item("Merge Within Chain", "Alt M")) rig_edit_merge_();
        ctx.menu_separator();
        if (ctx.menu_item("Symmetrize (+X to -X)")) rig_edit_symmetrize_(true);
        ctx.tooltip("Symmetrize (+X to -X)\nCopies every fully-selected bone on the +X side onto its opposite-side partner, "
                    "mirrored across the rig's X axis -- creating the partner if it does not exist yet. "
                    "A bone with no _l / _r in its name is named by the side it stands on first.");
        if (ctx.menu_item("Symmetrize (-X to +X)")) rig_edit_symmetrize_(false);
        ctx.tooltip("Symmetrize (-X to +X)\nThe same, copying from the -X side.");
        if (ctx.menu_item("Auto-Name Left/Right")) rig_edit_auto_name_sides_();
        ctx.tooltip("Auto-Name Left/Right\nAdds _l (on -X) or _r (on +X) to every selected bone that stands off the centre "
                    "and has no side in its name. Clips, IK and vertex groups follow the new name.");
        if (ctx.menu_item("Flip Names")) rig_edit_flip_names_();
        ctx.tooltip("Flip Names\nSwaps _l and _r in the selected bones' names; a selected pair trades names.");
        bool xm = rig_edit_x_mirror_;
        if (ctx.menu_item("X-Axis Mirror", "", &xm)) rig_edit_x_mirror_ = !rig_edit_x_mirror_;
        ctx.tooltip("X-Axis Mirror\nWhile on, moving a bone moves its _l / _r partner the mirrored way at the "
                    "same time, as one undoable step.");
        ctx.menu_separator();
        if (ctx.begin_menu("Recalculate Roll")) {
            if (ctx.menu_item("Global +Z Up", "Ctrl N")) rig_edit_recalc_roll_(0);
            if (ctx.menu_item("Global -Z Up")) rig_edit_recalc_roll_(1);
            if (ctx.menu_item("Global +X Up")) rig_edit_recalc_roll_(2);
            if (ctx.menu_item("To 3D Cursor")) rig_edit_recalc_roll_(3);
            if (ctx.menu_item("To Active Bone")) rig_edit_recalc_roll_(4);
            ctx.end_menu();
        }
        if (ctx.menu_item("Align to Active", "Ctrl Alt A")) rig_edit_align_to_active_();
        ctx.menu_separator();
        if (ctx.menu_item("Parent to Active", "Ctrl P")) rig_edit_parent_to_active_();
        if (ctx.menu_item("Clear Parent", "Alt P")) rig_edit_clear_parent_();
        ctx.menu_separator();
        if (ctx.menu_item("Delete Bones", "X", nullptr, true, imm::Icon::Trash)) rig_edit_delete_selected_();
        ctx.end_popup();
    }
    if (ctx.begin_popup("vp_rig_roll_menu", 200)) {
        if (ctx.menu_item("Global +Z Up")) rig_edit_recalc_roll_(0);
        if (ctx.menu_item("Global -Z Up")) rig_edit_recalc_roll_(1);
        if (ctx.menu_item("Global +X Up")) rig_edit_recalc_roll_(2);
        if (ctx.menu_item("To 3D Cursor")) rig_edit_recalc_roll_(3);
        if (ctx.menu_item("To Active Bone")) rig_edit_recalc_roll_(4);
        ctx.end_popup();
    }
    auto mesh_op = [&](const char* label, auto&& fn) { mesh_.edit(label, fn); };
    if (ctx.begin_popup("vp_mesh_ctx", 220)) {
        if (ctx.menu_item("Subdivide")) mesh_tools_panel_->run_subdivide_(1);
        if (ctx.menu_item("Subdivide Smooth")) mesh_tools_panel_->run_catmull_clark_(1);
        if (ctx.menu_item("Loop Cut and Slide", "Ctrl R")) mesh_tools_panel_->begin_loop_cut();
        if (ctx.menu_item("Edge Slide", "G G") && vp) mesh_tools_panel_->begin_edge_slide_from_selection_(*vp, m);
        ctx.menu_separator();
        if (ctx.menu_item("Extrude", "E") && vp) extrude_interactive_(*vp, m);
        if (ctx.menu_item("Inset", "I")) pending_modal_kind_ = ModalKind::Inset;
        if (ctx.menu_item("Bevel", "Ctrl B")) pending_modal_kind_ = ModalKind::Bevel;
        if (ctx.menu_item("Make Face", "F")) mesh_op("Make Face", [](EditMesh& mm, MeshSelection& s) { fill_face(mm, s); });
        if (ctx.menu_item("Merge at Center", "M")) mesh_op("Merge", [](EditMesh& mm, MeshSelection& s) { merge_at_center(mm, s); });
        if (ctx.menu_item("Flip Normals", "Alt N")) mesh_op("Flip Normals", [](EditMesh& mm, MeshSelection& s) { flip_normals(mm, s); });
        if (ctx.menu_item("Shade Smooth")) mesh_op("Shade Smooth", [](EditMesh& mm, MeshSelection& s) { set_smooth(mm, s, true); });
        if (ctx.menu_item("Shade Flat")) mesh_op("Shade Flat", [](EditMesh& mm, MeshSelection& s) { set_smooth(mm, s, false); });
        ctx.menu_separator();
        if (ctx.menu_item("Triangulate Faces", "Ctrl T")) mesh_op("Triangulate", [](EditMesh& mm, MeshSelection& s) { triangulate(mm, s); });
        if (ctx.menu_item("Tris to Quads", "Alt J")) mesh_op("Tris to Quads", [](EditMesh& mm, MeshSelection& s) { tris_to_quads(mm, s); });
        if (ctx.menu_item("Bridge Edge Loops", "Ctrl E")) mesh_tools_panel_->bridge_selected_();
        ctx.menu_separator();
        if (ctx.menu_item("Dissolve Edges")) mesh_tools_panel_->dissolve_selected_edges_();
        if (ctx.menu_item("Delete Faces", "X")) mesh_op("Delete", [](EditMesh& mm, MeshSelection& s) { delete_selection(mm, s); });
        ctx.end_popup();
    }
    if (ctx.begin_popup("vp_mesh_add", 180)) {
        ctx.label_dim("Add Mesh");
        for (const auto& p : primitive_names()) if (ctx.menu_item(p)) mesh_tools_panel_->add_mesh_primitive_(p);
        ctx.end_popup();
    }
    if (ctx.begin_popup("vp_mesh_delete", 170)) {
        auto del = [&](SelectMode as) {
            mesh_op("Delete", [as](EditMesh& mm, MeshSelection& s) { convert_selection(mm, s, as); delete_selection(mm, s); });
        };
        if (ctx.menu_item("Vertices")) del(SelectMode::Vertex);
        if (ctx.menu_item("Edges")) del(SelectMode::Edge);
        if (ctx.menu_item("Faces")) del(SelectMode::Face);
        ctx.menu_separator();
        if (ctx.menu_item("Dissolve Vertices")) mesh_op("Dissolve Vertices", [](EditMesh& mm, MeshSelection& s) { dissolve_verts(mm, s); });
        if (ctx.menu_item("Dissolve Edges")) mesh_tools_panel_->dissolve_selected_edges_();
        if (ctx.menu_item("Dissolve Faces")) mesh_tools_panel_->dissolve_selected_faces_();
        ctx.end_popup();
    }
    if (ctx.begin_popup("vp_mesh_mirror", 170)) {
        viewport_chrome_panel_->draw_mirror_menu_items_(ctx);
        ctx.end_popup();
    }
    if (ctx.begin_popup("vp_mesh_merge", 170)) {
        if (ctx.menu_item("At Center")) mesh_op("Merge", [](EditMesh& mm, MeshSelection& s) { merge_at_center(mm, s); });
        if (ctx.menu_item("By Distance")) {
            size_t n = 0;
            mesh_op("Merge by Distance", [&](EditMesh& mm, MeshSelection& s) { n = merge_by_distance(mm, s, merge_dist_); });
            log_info("Removed " + std::to_string(n) + " vertices");
        }
        ctx.end_popup();
    }
    if (ctx.begin_popup("vp_mesh_uv", 170)) {
        if (ctx.menu_item("Cube Projection")) mesh_op("Box UV", [&](EditMesh& mm, MeshSelection& s) { uv_box_project(mm, s, uv_scale_); });
        if (ctx.menu_item("Project X")) mesh_op("Planar UV", [](EditMesh& mm, MeshSelection& s) { uv_planar_project(mm, s, 0); });
        if (ctx.menu_item("Project Y")) mesh_op("Planar UV", [](EditMesh& mm, MeshSelection& s) { uv_planar_project(mm, s, 1); });
        if (ctx.menu_item("Project Z")) mesh_op("Planar UV", [](EditMesh& mm, MeshSelection& s) { uv_planar_project(mm, s, 2); });
        ctx.end_popup();
    }
    if (ctx.begin_popup("vp_mesh_normals", 170)) {
        if (ctx.menu_item("Flip")) mesh_op("Flip Normals", [](EditMesh& mm, MeshSelection& s) { flip_normals(mm, s); });
        if (ctx.menu_item("Smooth")) mesh_op("Shade Smooth", [](EditMesh& mm, MeshSelection& s) { set_smooth(mm, s, true); });
        if (ctx.menu_item("Flat")) mesh_op("Shade Flat", [](EditMesh& mm, MeshSelection& s) { set_smooth(mm, s, false); });
        ctx.end_popup();
    }
}

void EditorApp::start_modal_(ModalKind kind, const ViewProj& vp, glm::vec2 mouse, bool mesh, std::optional<glm::vec3> axis) {
    if (playing() && !asset_view_()) return;
    glm::vec3 pivot;
    glm::mat3 basis(1.0f);
    if (!gizmo_target_(mesh, pivot, basis)) return;
    if ((kind == ModalKind::Inset || kind == ModalKind::Bevel) && !mesh) return;
    // A second axis press uses the header orientation (Local when it says Global).
    const Orientation second = orient_ == Orientation::Global || (orient_ == Orientation::Normal && !mesh) ? Orientation::Local : orient_;
    const glm::mat3 second_basis = orientation_basis_(mesh, second);
    begin_transform_(mesh);
    modal_mesh_ = mesh;
    modal_base_sel_ = mesh_.selection;
    slide_merge_key_ = "modal";
    modal_.begin(kind, vp, pivot, second_basis, mouse, axis, second == Orientation::Normal ? "normal" : "local",
                 mesh && kind == ModalKind::Grab);
}

bool EditorApp::proportional_live_() const {
    const ModalKind k = modal_.kind();
    return proportional_.enabled && modal_mesh_ && (k == ModalKind::Grab || k == ModalKind::Rotate || k == ModalKind::Scale);
}

void EditorApp::draw_proportional_circle_(imm::Context& ctx, const ViewProj& vp, const glm::vec3& centre) {
    const auto c = vp.project(centre);
    const float r = proportional_radius_px_(vp, centre);
    if (!c || r < 1.0f) return;
    ctx.ring(*c, r, 1.5f, imm::with_alpha(ctx.style.text, 0.85f), 96);
    ctx.ring(*c, r + 1.5f, 1.0f, imm::with_alpha(glm::vec4(0, 0, 0, 1), 0.35f), 96);
}

void EditorApp::run_modal_(imm::Context& ctx, const ViewProj& vp, bool ctrl, bool shift) {
    const auto& in = ctx.input();
    const ModalKind kind = modal_.kind();
    // Proportional editing: the wheel / Page Up / Page Down resize the radius, as in Blender.
    if (proportional_live_()) {
        float factor = 1.0f;
        if (in.scroll.y != 0.0f) factor *= std::exp(in.scroll.y * 0.1f);
        for (const auto& e : in.keys) {
            if (e.action == coopa::input::KeyAction::Release) continue;
            if (e.key == coopa::input::Key::PageUp) factor *= 1.1f;
            if (e.key == coopa::input::Key::PageDown) factor /= 1.1f;
        }
        if (factor != 1.0f) {
            proportional_.set_radius(proportional_.radius * factor);
            update_proportional_();
        }
    }
    modal_.snap_step = snap_adaptive_ ? grid_step_() : gizmo_.translate_snap;
    const auto outcome = modal_.update(vp, ctx.mouse(), in.keys, in.pressed[0], in.pressed[1], ctrl != snap_on_, shift,
                                       in.down[2], in.pressed[2]);
    ctx.consume_keyboard();
    select_pending_ = box_selecting_ = false;
    nav_active_ = false;   // MMB belongs to the operator (auto constraint) while it runs
    if (outcome == ModalTransform::Outcome::SwitchToSlide) {
        // G G: put the grab back and slide the selected edges instead.
        apply_modal_(kind, ModalTransform::Result{});
        mesh_.undo.end_merge();
        mesh_tools_panel_->begin_edge_slide_from_selection_(vp, ctx.mouse());
        return;
    }
    if (outcome == ModalTransform::Outcome::Cancelled) {
        ModalTransform::Result zero;
        apply_modal_(kind, zero);
        if (modal_mesh_) mesh_.undo.end_merge(); else doc_.end_merge();
        mesh_tools_panel_->note_slide_finished_(kind, 0.0f);
        return;
    }
    apply_modal_(kind, modal_.result());
    if (outcome == ModalTransform::Outcome::Confirmed) {
        if (modal_mesh_) mesh_.undo.end_merge(); else doc_.end_merge();
        mesh_tools_panel_->note_slide_finished_(kind, modal_.result().amount);
    }
    if (outcome == ModalTransform::Outcome::Running && proportional_live_()) {
        draw_proportional_circle_(ctx, vp, prop_pivot_ + (kind == ModalKind::Grab ? modal_.result().translate : glm::vec3(0.0f)));
    }
    // Guide lines: the constraint axis, or both axes of a constraint plane (dimmer).
    if (kind == ModalKind::EdgeSlide) return;
    for (const auto& [axis_v, primary] : modal_.guide_axes()) {
        const glm::vec3 p = modal_.pivot();
        auto a = vp.project(p - axis_v * 1000.0f), b = vp.project(p + axis_v * 1000.0f);
        auto c = vp.project(p);
        if (!c) continue;
        if (!a) a = c;
        if (!b) b = c;
        glm::vec4 col = ctx.style.accent;
        const int ax = modal_.axis();
        if (modal_.axis_is_second() || ax < 0) {
            // Local / normal axes: colour by the closest world axis, as Blender does.
            const glm::vec3 av = glm::abs(axis_v);
            col = av.x >= av.y && av.x >= av.z ? ctx.style.axis_x : av.y >= av.z ? ctx.style.axis_y : ctx.style.axis_z;
            if (ax < 0) col = ctx.style.accent;
        } else {
            col = std::abs(axis_v.x) > 0.9f ? ctx.style.axis_x : std::abs(axis_v.y) > 0.9f ? ctx.style.axis_y : ctx.style.axis_z;
        }
        ctx.line(*a, *b, primary ? col : imm::with_alpha(col, 0.55f), primary ? 1.5f : 1.0f);
    }
}

void EditorApp::apply_modal_(ModalKind kind, const ModalTransform::Result& r) {
    if (kind == ModalKind::EdgeSlide) {
        const EditMesh base = mesh_drag_base_;
        mesh_.edit("Edge Slide", [&](EditMesh& mm, MeshSelection&) {
            mm = base;
            apply_edge_slide(mm, slide_rails_, r.amount);
        }, slide_merge_key_);
        return;
    }
    if (kind == ModalKind::Inset || kind == ModalKind::Bevel) {
        const EditMesh base = mesh_drag_base_;
        const MeshSelection base_sel = modal_base_sel_;
        mesh_.edit(kind == ModalKind::Inset ? "Inset" : "Bevel", [&](EditMesh& mm, MeshSelection& s) {
            mm = base;
            s = base_sel;
            if (kind == ModalKind::Inset) inset_faces(mm, s, r.amount);
            else if (r.amount > 1e-6f) bevel_edges(mm, s, r.amount);
        }, "modal");
        return;
    }
    const int k = kind == ModalKind::Grab ? 0 : kind == ModalKind::Rotate ? 1 : 2;
    apply_transform_(modal_mesh_, k, r.translate, r.rotate_axis, r.rotate_deg, r.scale, r.scale_basis);
}

void EditorApp::extrude_interactive_(const ViewProj& vp, glm::vec2 m) {
    auto& md = mesh_;
    if (md.selection.affected_vertices(md.mesh).empty()) return;
    if (md.selection.mode == SelectMode::Edge) {
        md.edit("Extrude Edges", [](EditMesh& mm, MeshSelection& s) { extrude_edges(mm, s, glm::vec3(0.0f)); });
        start_modal_(ModalKind::Grab, vp, m, true);
        return;
    }
    // Region extrude, then move along the (world-space) average normal.
    glm::vec3 n(0.0f);
    for (uint32_t f : md.selection.affected_faces(md.mesh)) n += md.mesh.face_normal(f);
    md.edit("Extrude", [](EditMesh& mm, MeshSelection& s) { extrude_faces(mm, s, 0.0f); });
    std::optional<glm::vec3> axis;
    if (glm::length(n) > 1e-6f) axis = glm::normalize(glm::mat3(mesh_world_()) * glm::normalize(n));
    start_modal_(ModalKind::Grab, vp, m, true, axis);
}

void EditorApp::invert_mesh_selection_() {
    auto& md = mesh_;
    auto& s = md.selection;
    MeshSelection inv;
    inv.mode = s.mode;
    if (s.mode == SelectMode::Vertex) { for (uint32_t v = 0; v < md.mesh.positions.size(); ++v) if (!s.verts.count(v)) inv.verts.insert(v); }
    else if (s.mode == SelectMode::Edge) { for (const auto& e : md.mesh.edges()) if (!s.edges.count(e)) inv.edges.insert(e); }
    else { for (uint32_t f = 0; f < md.mesh.faces.size(); ++f) if (!s.faces.count(f)) inv.faces.insert(f); }
    s = inv;
}

// --- rig pose mode (toy::rig::Rig bones) ---

int EditorApp::pick_bone_(glm::vec2 px) {
    toy::rig::Rig* rig = pose_rig_component_();
    return rig ? pick_bone_of_(*rig, px) : -1;
}

int EditorApp::pick_bone_of_(toy::rig::Rig& rig, glm::vec2 px) {
    const auto vp = view_proj_();
    if (!vp) return -1;
    std::vector<toy::editor::rig_pick::BoneSegment> segs;
    segs.reserve(rig.bone_count());
    for (std::size_t i = 0; i < rig.bone_count(); ++i) {
        const glm::mat4 w = rig.world_matrix(i);
        toy::editor::rig_pick::BoneSegment seg;
        seg.head = glm::vec3(w[3]);
        seg.tail = glm::vec3(w * glm::vec4(0.0f, rig.bone_length(i), 0.0f, 1.0f));
        seg.x_hint = glm::normalize(glm::vec3(w[0]));
        seg.z_hint = glm::normalize(glm::vec3(w[2]));
        segs.push_back(seg);
    }
    return toy::editor::rig_pick::pick_closest_bone(*vp, segs, px);
}

bool EditorApp::pick_weight_group_at(glm::vec2 px) {
    if (!mesh_.open() || !edit_object_) return false;
    toy::rig::Rig* rig = nullptr;
    for (auto* o = sync_.live(edit_object_); o && !rig; o = o->parent()) rig = o->get_component<toy::rig::Rig>();
    if (!rig || !rig->is_loaded()) return false;
    const int bone = pick_bone_of_(*rig, px);
    if (bone < 0) return false;
    const std::string name = rig->bone_name(static_cast<std::size_t>(bone));
    const auto& groups = mesh_.mesh.groups;
    const auto it = std::find(groups.begin(), groups.end(), name);
    if (it != groups.end()) {
        active_group_ = static_cast<uint32_t>(it - groups.begin());
    } else {
        uint32_t added = 0;
        mesh_.edit("Add Vertex Group", [&](EditMesh& m, MeshSelection&) { added = m.group_index(name); });
        active_group_ = added;
    }
    log_info("Weight Paint: painting " + name);
    return true;
}

void EditorApp::rig_pose_click_select_(glm::vec2 px, bool shift) {
    const int bone = pick_bone_(px);
    if (bone < 0) {
        if (!shift) pose_bones_selected_.clear();
        return;
    }
    auto it = std::find(pose_bones_selected_.begin(), pose_bones_selected_.end(), bone);
    if (shift) {
        if (it != pose_bones_selected_.end()) pose_bones_selected_.erase(it);
        else pose_bones_selected_.push_back(bone);
    } else {
        pose_bones_selected_.assign(1, bone);
    }
}

void EditorApp::rig_pose_box_select_(glm::vec2 a, glm::vec2 b, bool additive, bool subtract) {
    toy::rig::Rig* rig = pose_rig_component_();
    const auto vp = view_proj_();
    if (!rig || !vp) return;
    const imm::Box r{std::min(a.x, b.x), std::min(a.y, b.y), std::abs(b.x - a.x), std::abs(b.y - a.y)};
    if (!additive && !subtract) pose_bones_selected_.clear();
    for (std::size_t i = 0; i < rig->bone_count(); ++i) {
        const auto px = vp->project(glm::vec3(rig->world_matrix(i)[3]));
        if (!px || !r.contains(*px)) continue;
        auto it = std::find(pose_bones_selected_.begin(), pose_bones_selected_.end(), static_cast<int>(i));
        if (subtract) {
            if (it != pose_bones_selected_.end()) pose_bones_selected_.erase(it);
        } else if (it == pose_bones_selected_.end()) {
            pose_bones_selected_.push_back(static_cast<int>(i));
        }
    }
}

void EditorApp::rig_pose_keymap_(imm::Context& ctx, const ViewProj& vp, glm::vec2 m) {
    toy::rig::Rig* rig = pose_rig_component_();
    if (!rig) return;
    if (ctx.shortcut(Key::A)) {
        pose_bones_selected_.clear();
        for (std::size_t i = 0; i < rig->bone_count(); ++i) pose_bones_selected_.push_back(static_cast<int>(i));
    }
    if (ctx.shortcut(Key::A, Mods::Alt)) pose_bones_selected_.clear();
    if (ctx.shortcut(Key::C, Mods::Control)) copy_bone_pose_();
    if (ctx.shortcut(Key::V, Mods::Control)) paste_bone_pose_();
    if (pose_bones_selected_.empty()) return;
    if (ctx.shortcut(Key::G)) start_bone_modal_(ModalKind::Grab, vp, m);
    if (ctx.shortcut(Key::R)) start_bone_modal_(ModalKind::Rotate, vp, m);
    if (ctx.shortcut(Key::S)) start_bone_modal_(ModalKind::Scale, vp, m);
    if (ctx.shortcut(Key::G, Mods::Alt)) clear_bone_transform_(0);
    if (ctx.shortcut(Key::R, Mods::Alt)) clear_bone_transform_(1);
    if (ctx.shortcut(Key::S, Mods::Alt)) clear_bone_transform_(2);
    if (ctx.shortcut(Key::M, Mods::Control)) mirror_selected_bones_pose_();
    if (ctx.shortcut(Key::I)) rig_pose_insert_keys_();
    if (ctx.shortcut(Key::W)) ctx.open_popup("vp_pose_ctx", m);
}

EditorApp::PoseSnapshot EditorApp::pose_snapshot_() const {
    PoseSnapshot s;
    if (const toy::rig::Rig* rig = pose_rig_component_()) {
        s.pose.reserve(rig->bone_count());
        for (std::size_t i = 0; i < rig->bone_count(); ++i) s.pose.push_back(rig->pose(i));
    }
    s.has_clip = rig_pose_clip_.open();
    if (s.has_clip) s.clip = rig_pose_clip_.model;
    return s;
}

void EditorApp::pose_restore_(const PoseSnapshot& s) {
    if (toy::rig::Rig* rig = pose_rig_component_()) {
        for (std::size_t i = 0; i < s.pose.size() && i < rig->bone_count(); ++i) rig->pose(i) = s.pose[i];
    }
    if (s.has_clip && rig_pose_clip_.open() && !(rig_pose_clip_.model == s.clip)) {
        rig_pose_clip_.model = s.clip;
        ++rig_pose_clip_.revision;
        rig_pose_clip_dirty_ = true;   // the Timeline's frame step writes the file
    }
}

void EditorApp::pose_push_undo_(const std::string& label, PoseSnapshot before, const std::string& merge_key) {
    PoseSnapshot after = pose_snapshot_();
    auto same_pose = [](const PoseSnapshot& a, const PoseSnapshot& b) {
        if (a.pose.size() != b.pose.size()) return false;
        for (std::size_t i = 0; i < a.pose.size(); ++i) {
            if (a.pose[i].location != b.pose[i].location || a.pose[i].rotation != b.pose[i].rotation ||
                a.pose[i].scale != b.pose[i].scale) return false;
        }
        return true;
    };
    const bool same_clip = before.has_clip == after.has_clip && (!after.has_clip || before.clip == after.clip);
    if (same_pose(before, after) && same_clip) return;
    pose_redo_steps_.clear();
    if (!merge_key.empty() && pose_undo_merging_ && !pose_undo_steps_.empty() &&
        pose_undo_steps_.back().label == label && pose_undo_steps_.back().merge_key == merge_key) {
        pose_undo_steps_.back().after = std::move(after);
        return;
    }
    pose_undo_steps_.push_back({label, merge_key, std::move(before), std::move(after)});
    pose_undo_merging_ = !merge_key.empty();
}

void EditorApp::pose_undo_(bool redo) {
    std::vector<PoseUndoStep>& from = redo ? pose_redo_steps_ : pose_undo_steps_;
    std::vector<PoseUndoStep>& to = redo ? pose_undo_steps_ : pose_redo_steps_;
    if (from.empty()) return;
    PoseUndoStep step = std::move(from.back());
    from.pop_back();
    pose_restore_(redo ? step.after : step.before);
    pose_undo_merging_ = false;
    log_info(std::string(redo ? "Redo: " : "Undo: ") + step.label);
    to.push_back(std::move(step));
}

ObjectId EditorApp::add_ik_to_pose_bone(int bone) {
    toy::rig::Rig* rig = pose_rig_component_();
    if (!rig || playing() || bone < 0 || static_cast<std::size_t>(bone) >= rig->bone_count()) return 0;
    if (doc_.is_inherited(pose_rig_)) {
        log_info("Add IK: this rig comes from an object asset -- open the asset to add IK to it");
        return 0;
    }
    const int mid = rig->bone_parent(static_cast<std::size_t>(bone));
    if (mid < 0) {
        log_info("Add IK: pick a bone with a parent -- IK bends the bones above it to carry it to a target");
        return 0;
    }
    const int top = rig->bone_parent(static_cast<std::size_t>(mid));
    const std::string end_name = rig->bone_name(static_cast<std::size_t>(bone));
    const glm::mat4 to_rig = glm::inverse(world_of_(pose_rig_));
    auto head_of = [&](int i) { return glm::vec3(rig->world_matrix(static_cast<std::size_t>(i))[3]); };
    auto add_empty = [&](const std::string& base, const glm::vec3& world) {
        Node obj = doc_.make_object(doc_.unique_name(base, pose_rig_));
        set_object_position_(obj, glm::vec3(to_rig * glm::vec4(world, 1.0f)));
        const std::string name = get_string(obj, "name");
        doc_.add_object(obj, pose_rig_, -1, "Add IK");
        return name;
    };

    const glm::vec3 end = head_of(bone);
    Node comp = Node::mapping();
    std::string target_name;
    if (top >= 0) {
        const glm::vec3 a = head_of(top), b = head_of(mid);
        // The pole goes where the limb already bends: out from the line hip -> ankle through the
        // knee. A straight limb has no such side, so it bends along the rig's facing instead --
        // forward for a leg, backward for an arm, by the bone's height against the rig's middle.
        glm::vec3 out = b - (a + end) * 0.5f;
        const float reach = glm::length(b - a) + glm::length(end - b);
        if (glm::length(out) < 1e-3f * std::max(reach, 1e-3f)) {
            const glm::vec3 facing = glm::normalize(glm::vec3(world_of_(pose_rig_) * glm::vec4(0.0f, 1.0f, 0.0f, 0.0f)));
            const glm::vec3 up = glm::normalize(glm::vec3(world_of_(pose_rig_) * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f)));
            float lowest = std::numeric_limits<float>::max(), highest = std::numeric_limits<float>::lowest();
            for (std::size_t i = 0; i < rig->bone_count(); ++i) {
                const float h = glm::dot(head_of(static_cast<int>(i)), up);
                lowest = std::min(lowest, h);
                highest = std::max(highest, h);
            }
            out = (glm::dot(b, up) < 0.5f * (lowest + highest)) ? facing : -facing;
        }
        target_name = add_empty(end_name + "_ik_target", end);
        const std::string pole_name = add_empty(end_name + "_ik_pole", b + glm::normalize(out) * std::max(reach * 0.5f, 0.05f));
        comp["type"] = Node(std::string("TwoBoneIK"));
        comp["upper"] = Node(std::string(rig->bone_name(static_cast<std::size_t>(top))));
        comp["lower"] = Node(std::string(rig->bone_name(static_cast<std::size_t>(mid))));
        comp["end"] = Node(end_name);
        comp["target"] = Node(target_name);
        comp["pole"] = Node(pole_name);
    } else {
        target_name = add_empty(end_name + "_ik_target", end);
        comp["type"] = Node(std::string("ChainIK"));
        comp["root"] = Node(std::string(rig->bone_name(static_cast<std::size_t>(mid))));
        comp["tip"] = Node(end_name);
        comp["target"] = Node(target_name);
    }
    // Adding the component rebuilds the live rig object, which would drop the pose being held.
    const PoseSnapshot held = pose_snapshot_();
    apply_(doc_.add_component(pose_rig_, comp));
    pose_restore_(held);
    queue_rebuild_();
    log_info("Add IK: " + end_name + " reaches for " + target_name + " -- leave Pose Mode and move that object to drive the limb");

    ObjectId target = 0;
    doc_.for_each_object([&](const Node& n, int) {
        const ObjectId id = SceneDocument::id_of(n);
        const std::optional<ObjectId> parent = doc_.parent_of(id);
        if (parent && *parent == pose_rig_ && get_string(n, "name") == target_name) target = id;
    });
    return target;
}

int EditorApp::mirror_pose_ik() {
    if (!pose_rig_ || playing() || doc_.is_inherited(pose_rig_)) return 0;
    const Node* obj = doc_.find(pose_rig_);
    if (!obj || !obj->contains("components")) return 0;
    const std::vector<Node> comps(obj->at("components").as_seq().begin(), obj->at("components").as_seq().end());
    auto flip = [](const std::string& name) { return mirrored_bone_name(name).value_or(std::string()); };
    // The rig object's direct children by name: where targets and poles live.
    std::map<std::string, ObjectId> children;
    doc_.for_each_object([&](const Node& n, int) {
        const ObjectId id = SceneDocument::id_of(n);
        const std::optional<ObjectId> parent = doc_.parent_of(id);
        if (parent && *parent == pose_rig_) children[get_string(n, "name")] = id;
    });
    // The other side's empty is named after the other side's bone: `hand_r_ik_target` becomes
    // `hand_l_ik_target`, by swapping the bone name the source is built on.
    auto mirrored_empty = [&](const std::string& source, const Node& solver) -> std::string {
        if (source.empty()) return {};
        std::string name = flip(source);
        for (const char* key : {"end", "tip", "lower", "upper", "root"}) {
            if (!name.empty() || !solver.contains(key)) continue;
            const std::string bone = get_string(solver, key);
            const std::string other = flip(bone);
            const size_t at = bone.empty() ? std::string::npos : source.find(bone);
            if (!other.empty() && at != std::string::npos) name = source.substr(0, at) + other + source.substr(at + bone.size());
        }
        if (name.empty()) name = source + "_mirror";
        if (children.count(name)) return name;   // the other side's empty is already there
        glm::vec3 p(0.0f), r(0.0f), s(1.0f);
        if (const auto it = children.find(source); it != children.end()) doc_.get_transform(it->second, p, r, s);
        p.x = -p.x;
        Node made = doc_.make_object(doc_.unique_name(name, pose_rig_));
        set_object_position_(made, p);
        name = get_string(made, "name");
        children[name] = doc_.add_object(made, pose_rig_, -1, "Mirror IK");
        return name;
    };

    int added = 0;
    std::vector<Node> to_add;
    for (const Node& c : comps) {
        const std::string type = component_type(c);
        const bool two_bone = type == "TwoBoneIK";
        if (!two_bone && type != "ChainIK") continue;
        const char* tip_key = two_bone ? "end" : "tip";
        const std::string far_tip = flip(get_string(c, tip_key));
        if (far_tip.empty()) continue;   // a centre chain has no other side
        bool exists = false;
        for (const Node& o : comps) exists |= component_type(o) == type && get_string(o, tip_key) == far_tip;
        for (const Node& o : to_add) exists |= component_type(o) == type && get_string(o, tip_key) == far_tip;
        if (exists) continue;
        Node m = c;
        for (const char* key : {"upper", "lower", "end", "root", "tip"}) {
            if (!c.contains(key)) continue;
            const std::string flipped = flip(get_string(c, key));
            if (!flipped.empty()) m[key] = Node(flipped);
        }
        const std::string target = mirrored_empty(get_string(c, "target"), c);
        if (!target.empty()) m["target"] = Node(target);
        const std::string pole = mirrored_empty(get_string(c, "pole"), c);
        if (!pole.empty()) m["pole"] = Node(pole);
        to_add.push_back(m);
        ++added;
    }
    if (added == 0) {
        log_info("Mirror IK: no sided IK without its opposite number");
        return 0;
    }
    const PoseSnapshot held = pose_snapshot_();
    for (const Node& m : to_add) apply_(doc_.add_component(pose_rig_, m));
    pose_restore_(held);
    queue_rebuild_();
    log_info("Mirror IK: added " + std::to_string(added) + " solver(s) for the other side");
    return added;
}

int EditorApp::bake_pose_ik_to_clip() { return timeline_panel_->bake_ik_to_clip_(); }

void EditorApp::copy_bone_pose_() {
    toy::rig::Rig* rig = pose_rig_component_();
    if (!rig || pose_bones_selected_.empty()) return;
    std::vector<std::size_t> idx;
    for (int i : pose_bones_selected_) if (i >= 0 && static_cast<std::size_t>(i) < rig->bone_count()) idx.push_back(static_cast<std::size_t>(i));
    bone_pose_clipboard_ = toy::editor::rig_pose_edit::copy_pose(*rig, idx);
    log_info("Copied pose: " + std::to_string(idx.size()) + " bone(s)");
}

void EditorApp::paste_bone_pose_() {
    toy::rig::Rig* rig = pose_rig_component_();
    if (!rig) return;
    PoseUndoScope undo_scope{*this, "Paste Pose", pose_snapshot_(), {}};
    const std::size_t n = toy::editor::rig_pose_edit::paste_pose(*rig, bone_pose_clipboard_);
    if (n) log_info("Pasted pose onto " + std::to_string(n) + " bone(s)");
}

void EditorApp::mirror_selected_bones_pose_() {
    toy::rig::Rig* rig = pose_rig_component_();
    if (!rig) return;
    PoseUndoScope undo_scope{*this, "Mirror Pose", pose_snapshot_(), {}};
    for (int i : pose_bones_selected_) {
        if (i < 0 || static_cast<std::size_t>(i) >= rig->bone_count()) continue;
        const std::string& name = rig->bone_name(static_cast<std::size_t>(i));
        const auto mirrored = mirrored_bone_name(name);   // the shared side-flip (bone_names.h)
        if (!mirrored) continue;
        const int j = rig->find_bone(*mirrored);
        if (j >= 0) toy::editor::rig_pose_edit::mirror_pose(*rig, static_cast<std::size_t>(i), static_cast<std::size_t>(j));
    }
}

const Node* EditorApp::rig_pose_states_node_() const {
    const Node* raw = doc_.find(pose_rig_);
    if (!raw) return nullptr;
    const Node& obj = instances_panel_->effective_(*raw);   // doc_.find() alone misses an inherited (unoverridden) SkeletalAnimator
    if (!obj.contains("components") || !obj.at("components").is_sequence()) return nullptr;
    for (const Node& c : obj.at("components").as_seq()) {
        if (component_type(c) == "SkeletalAnimator" && c.contains("states") && c.at("states").is_sequence()) return &c.at("states");
    }
    return nullptr;
}

std::vector<std::string> EditorApp::rig_pose_states_() const {
    std::vector<std::string> out;
    if (const Node* states = rig_pose_states_node_()) {
        for (const Node& s : states->as_seq()) out.push_back(get_string(s, "name"));
    }
    return out;
}

void EditorApp::rig_pose_open_clip_(const std::string& state) {
    rig_pose_clip_ = BoneClipDocument{};
    const Node* states = rig_pose_states_node_();
    if (!states) return;
    for (const Node& s : states->as_seq()) {
        if (get_string(s, "name") != state) continue;
        const fs::path p = timeline_panel_->anim_resolve_clip_(get_string(s, "clip"));
        rig_pose_clip_.state = state;
        rig_pose_clip_.path = p;
        try {
            if (coopa::yaml::document_exists(p)) rig_pose_clip_.model = BoneClipModel::from_node(coopa::yaml::load_document(p));
            else rig_pose_clip_.model.name = state;
        } catch (const std::exception& e) {
            log_error("Pose Mode: " + std::string(e.what()));
        }
        rig_pose_sel_keys_.clear();
        rig_pose_sel_event_ = -1;
        rig_pose_runtime_rev_ = 0;
        rig_pose_view_ = {};
        return;
    }
}

std::string EditorApp::rig_pose_new_clip_() {
    if (!pose_rig_ || playing()) return {};
    const Node* obj = doc_.find(pose_rig_);
    if (!obj) return {};
    if (doc_.is_inherited(pose_rig_)) {
        log_info("Pose Mode: this rig comes from an object asset -- open the asset to add a clip to it");
        return {};
    }
    const std::vector<std::string> taken = rig_pose_states_();
    std::string state = "clip";
    for (int i = 1; std::find(taken.begin(), taken.end(), state) != taken.end(); ++i) state = "clip_" + std::to_string(i);

    std::string folder = get_string(*obj, "name", "rig");
    for (char& ch : folder) if (ch == ' ' || ch == '/') ch = '_';
    fs::path clip_path = project_.assets() / "animations" / folder / (state + ".yaml");
    for (int i = 1; coopa::yaml::document_exists(clip_path); ++i) {
        clip_path = project_.assets() / "animations" / folder / (state + "_" + std::to_string(i) + ".yaml");
    }
    BoneClipModel model;
    model.name = state;
    try {
        fs::create_directories(clip_path.parent_path());
        coopa::yaml::save_document(clip_path, model.to_node());
        project_.refresh();
    } catch (const std::exception& e) {
        log_error("Pose Mode: could not write " + clip_path.string() + ": " + e.what());
        return {};
    }

    Node entry = Node::mapping();
    entry["name"] = Node(state);
    entry["clip"] = Node(project_.relative(clip_path));
    const int ci = doc_.find_component(pose_rig_, "SkeletalAnimator");
    Node comp = ci >= 0 ? obj->at("components").as_seq()[static_cast<size_t>(ci)] : default_component("SkeletalAnimator");
    if (!comp.contains("states") || !comp.at("states").is_sequence()) comp["states"] = Node::sequence();
    comp["states"].as_seq().push_back(entry);
    // The component edit rebuilds the live rig object, which would drop the pose being held.
    const PoseSnapshot held = pose_snapshot_();
    if (ci >= 0) apply_(doc_.set_component(pose_rig_, ci, comp, "New Clip"));
    else apply_(doc_.add_component(pose_rig_, comp));
    pose_restore_(held);

    rig_pose_open_clip_(state);
    anim_time_ = 0.0f;
    log_info("Pose Mode: new clip '" + state + "' (" + project_.relative(clip_path) + ")");
    return state;
}

void EditorApp::rig_pose_insert_keys_() {
    toy::rig::Rig* rig = pose_rig_component_();
    if (!rig || pose_bones_selected_.empty()) return;
    if (!rig_pose_clip_.open()) {
        auto* live = sync_.live(pose_rig_);
        auto* animator = live ? live->get_component<toy::rig::SkeletalAnimator>() : nullptr;
        std::string state = animator ? animator->current_state() : std::string();
        if (state.empty()) {
            const Node* raw = doc_.find(pose_rig_);
            const Node* obj = raw ? &instances_panel_->effective_(*raw) : nullptr;
            if (obj && obj->contains("components") && obj->at("components").is_sequence()) {
                for (const Node& c : obj->at("components").as_seq()) {
                    if (component_type(c) != "SkeletalAnimator" || !c.contains("states") || !c.at("states").is_sequence() ||
                        c.at("states").as_seq().empty()) {
                        continue;
                    }
                    state = get_string(c.at("states").as_seq().front(), "name");
                    break;
                }
            }
        }
        if (state.empty()) {
            // Nothing to key into yet: the first key makes the clip.
            if (rig_pose_new_clip_().empty()) return;
            rig = pose_rig_component_();   // adding the SkeletalAnimator rebuilt the live object
            if (!rig) return;
        } else {
            rig_pose_open_clip_(state);
        }
        if (!rig_pose_clip_.open()) return;
    }
    // Taken once the clip is open, so the step restores the clip as it was before these keys.
    PoseUndoScope undo_scope{*this, "Insert Keys", pose_snapshot_(), {}};
    const float t = anim_time_;
    for (int i : pose_bones_selected_) {
        if (i < 0 || static_cast<std::size_t>(i) >= rig->bone_count()) continue;
        const auto& pc = rig->pose(static_cast<std::size_t>(i));
        const std::string& name = rig->bone_name(static_cast<std::size_t>(i));
        rig_pose_clip_.model.set_key(name, "location", t, glm::vec4(pc.location, 0.0f));
        rig_pose_clip_.model.set_key(name, "rotation", t, glm::vec4(pc.rotation.x, pc.rotation.y, pc.rotation.z, pc.rotation.w));
        rig_pose_clip_.model.set_key(name, "scale", t, glm::vec4(pc.scale, 0.0f));
    }
    if (t > rig_pose_clip_.model.length) rig_pose_clip_.model.length = t;
    ++rig_pose_clip_.revision;
    try {
        fs::create_directories(rig_pose_clip_.path.parent_path());
        coopa::yaml::save_document(rig_pose_clip_.path, rig_pose_clip_.model.to_node());
        log_info("Pose Mode: keyed " + std::to_string(pose_bones_selected_.size()) + " bone(s) at t=" + std::to_string(t) +
                 " into " + rig_pose_clip_.path.filename().string());
    } catch (const std::exception& e) {
        log_error("Pose Mode: could not save " + rig_pose_clip_.path.string() + ": " + e.what());
    }
}

// --- rig edit mode (authoring a RigModel's rest skeleton) ---

bool EditorApp::enter_rig_edit_mode_(ObjectId id) {
    if (playing()) return false;
    // The object must carry the Rig itself -- a mesh part parented under a character edits its
    // own mesh, not the skeleton. No Rig means there is nothing to edit here, and Add > Armature
    // is how a rig comes into being.
    id = rig_edit_target_of_(id);
    if (!id) return false;
    if (rig_edit_object_ == id) return true;
    exit_mesh_mode_();
    exit_pose_mode_();
    rig_edit_object_ = id;
    rig_edit_ = RigDocument{};
    rig_edit_sel_ = toy::editor::rig_sel::RigSelection{};
    rig_edit_modal_.cancel();
    rig_edit_rename_buf_.clear();
    auto* live = sync_.live(id);
    toy::rig::Rig* rig = live ? live->get_component<toy::rig::Rig>() : nullptr;
    if (rig && !rig->rig_path.empty()) {
        const fs::path dir = (doc_.path().empty() ? sync_.fallback_path : doc_.path()).parent_path();
        const fs::path p = coopa::yaml::resolve_variant(engine_.assets().source().resolve(rig->rig_path, dir.string()));
        // Re-entering the rig we were last editing picks its UNDO HISTORY back up: Tab out and
        // straight back in is a navigation step, not a reason to lose every step before it.
        if (parked_rig_.path == p && !parked_rig_.path.empty()) {
            rig_edit_ = std::move(parked_rig_);
            parked_rig_ = RigDocument{};
        } else {
            try {
                if (coopa::yaml::document_exists(p)) {
                    rig_edit_.model = RigModel::from_node(coopa::yaml::load_document(p));
                    rig_edit_.path = p;
                }
            } catch (const std::exception& e) {
                log_error("Rig Edit: " + std::string(e.what()));
            }
        }
    }
    log_info("Rig Edit: " + timeline_panel_->anim_name_of_(id, "object") +
             (rig_edit_.open() ? " (editing " + rig_edit_.path.filename().string() + ")" : " (new rig)"));
    return true;
}

void EditorApp::exit_rig_edit_mode_() {
    if (!rig_edit_object_) return;
    if (rig_edit_.dirty) rig_edit_save_();
    rig_edit_object_ = 0;
    rig_edit_sel_ = toy::editor::rig_sel::RigSelection{};
    rig_edit_modal_.cancel();
    rig_edit_.undo.end_merge();
    parked_rig_ = std::move(rig_edit_);   // keeps the undo history for a re-entry (see enter_)
    rig_edit_ = RigDocument{};
}

void EditorApp::rig_edit_validate_selection_() {
    toy::editor::rig_sel::validate(rig_edit_sel_, rig_edit_.model);
}

glm::mat4 EditorApp::rig_edit_owner_world_() const {
    auto* live = sync_.live(rig_edit_object_);
    auto* tc = live ? live->get_transform() : nullptr;
    return tc ? tc->get_world_matrix() : glm::mat4(1.0f);
}

std::vector<toy::editor::rig_pick::BoneSegment> EditorApp::rig_edit_segments_() const {
    return toy::editor::rig_sel::bone_segments(rig_edit_.model, rig_edit_owner_world_());
}

toy::editor::rig_pick::BonePickResult EditorApp::rig_edit_pick_(const ViewProj& vp, glm::vec2 px) const {
    return toy::editor::rig_pick::pick_bone_or_endpoint(vp, rig_edit_segments_(), px);
}

void EditorApp::rig_edit_click_select_(const ViewProj& vp, glm::vec2 px, bool shift) {
    toy::editor::rig_sel::validate(rig_edit_sel_, rig_edit_.model);
    toy::editor::rig_sel::click_select(rig_edit_sel_, rig_edit_pick_(vp, px), shift);
}

void EditorApp::rig_edit_box_select_(const ViewProj& vp, glm::vec2 a, glm::vec2 b, bool additive, bool subtract) {
    toy::editor::rig_sel::validate(rig_edit_sel_, rig_edit_.model);
    const auto pts = toy::editor::rig_sel::project_endpoints(vp, rig_edit_segments_());
    toy::editor::rig_sel::box_select(rig_edit_sel_, pts, a, b, additive, subtract);
}

void EditorApp::rig_edit_model_edit_(const std::string& label, const std::function<void(RigModel&)>& fn,
                                     const std::string& merge_key) {
    RigModel before = rig_edit_.model;
    fn(rig_edit_.model);
    if (rig_edit_.model == before) return;
    rig_edit_.undo.push(label, std::move(before), rig_edit_.model, merge_key);
    ++rig_edit_.revision;
    rig_edit_.dirty = true;
    // The one choke point every model change flows through, so clamping here is what keeps the
    // selection in range across add / extrude / delete / subdivide without each op remembering.
    rig_edit_validate_selection_();
}

void EditorApp::start_rig_edit_modal_(ModalKind kind, const ViewProj& vp, glm::vec2 mouse) {
    namespace rs = toy::editor::rig_sel;
    if (playing()) return;
    rig_edit_validate_selection_();
    const bool roll = kind == ModalKind::Rotate && rig_edit_roll_modal_;
    if (roll ? rig_edit_active_bone_() < 0 : rs::empty(rig_edit_sel_)) return;
    rig_edit_drag_base_ = rig_edit_.model;
    rig_edit_mirror_map_ = rig_edit_x_mirror_ ? toy::editor::rig_ops::build_rig_mirror_map(rig_edit_.model, rig_edit_sel_, 0)
                                              : toy::editor::rig_ops::RigMirrorMap{};
    const glm::mat4 world = rig_edit_owner_world_();
    // Blender's Median Point: the mean of the SELECTED ENDPOINTS, not one picked handle -- so
    // rotating two bones swings them about their shared centre rather than about either one.
    rig_edit_pivot_world_ = glm::vec3(world * glm::vec4(rs::selection_median(rig_edit_.model, rig_edit_sel_), 1.0f));
    // The second-axis ("normal") frame is the ACTIVE bone's own rest basis, as in Blender's
    // edit mode -- pressing X twice then means "along this bone", not "along the rig owner".
    const int active = rig_edit_active_bone_();
    const glm::mat4 src = active >= 0 ? world * rig_edit_.model.world_rest_matrix(active) : world;
    glm::mat3 basis(src);
    for (int c = 0; c < 3; ++c) basis[c] = glm::normalize(basis[c]);
    // Roll constrains to the bone's own axis, which is what turns ModalTransform's angle into a
    // signed twist -- and brings its numeric entry, 5-degree snap and precision along for free.
    std::optional<glm::vec3> axis;
    if (roll && active >= 0) axis = glm::normalize(glm::vec3((world * rig_edit_.model.world_rest_matrix(active))[1]));
    rig_edit_modal_.begin(kind, vp, rig_edit_pivot_world_, basis, mouse, axis, active >= 0 ? "normal" : "local", false);
}

void EditorApp::run_rig_edit_modal_(imm::Context& ctx, const ViewProj& vp, bool ctrl, bool shift) {
    const auto& in = ctx.input();
    const ModalKind kind = rig_edit_modal_.kind();
    // The operator owns the mouse while it runs: a click confirms it rather than starting a
    // selection, and MMB is its auto-constraint rather than a camera orbit (run_modal_'s own
    // two lines, for the same reasons).
    select_pending_ = box_selecting_ = false;
    nav_active_ = false;
    rig_edit_modal_.snap_step = snap_adaptive_ ? grid_step_() : gizmo_.translate_snap;
    const auto outcome = rig_edit_modal_.update(vp, ctx.mouse(), in.keys, in.pressed[0], in.pressed[1], ctrl != snap_on_, shift, in.down[2],
                                                in.pressed[2]);
    ctx.consume_keyboard();
    if (outcome == ModalTransform::Outcome::Cancelled) {
        apply_rig_edit_modal_(kind, ModalTransform::Result{});
        return;
    }
    apply_rig_edit_modal_(kind, rig_edit_modal_.result());
}

void EditorApp::apply_rig_edit_modal_(ModalKind kind, const ModalTransform::Result& r) {
    namespace rs = toy::editor::rig_sel;
    // Roll is the one operator that edits a bone's twist rather than its points: Blender's
    // Ctrl+R. Plain R rotates the selected endpoints about the pivot, like any other editor.
    if (kind == ModalKind::Rotate && rig_edit_roll_modal_) {
        const int i = rig_edit_active_bone_();
        if (i < 0 || static_cast<size_t>(i) >= rig_edit_drag_base_.bones.size()) return;
        const float base_roll = rig_edit_drag_base_.bones[static_cast<size_t>(i)].roll;
        const auto sel_bones = rs::selected_bones(rig_edit_sel_);
        rig_edit_model_edit_("Roll Bone", [&](RigModel& m) {
            for (int b : sel_bones) {
                if (static_cast<size_t>(b) >= rig_edit_drag_base_.bones.size()) continue;
                m.set_roll(b, rig_edit_drag_base_.bones[static_cast<size_t>(b)].roll + r.rotate_deg);
            }
            if (sel_bones.empty()) m.set_roll(i, base_roll + r.rotate_deg);
        }, "rig_transform");
        return;
    }
    // One world-space delta, converted into rig space the way the mesh branch does it
    // (inverse(owner) * delta * owner), so rotation and scale are about the pivot rather than
    // only translation being expressible.
    const glm::mat4 w = rig_edit_owner_world_();
    const glm::mat4 world_delta = delta_matrix(kind == ModalKind::Grab ? r.translate : glm::vec3(0.0f),
                                               r.rotate_axis,
                                               kind == ModalKind::Rotate ? r.rotate_deg : 0.0f,
                                               kind == ModalKind::Scale ? r.scale : glm::vec3(1.0f),
                                               rig_edit_pivot_world_, r.scale_basis);
    const glm::mat4 rig_delta = glm::inverse(w) * world_delta * w;
    const char* label = kind == ModalKind::Grab ? "Move Bones" : kind == ModalKind::Rotate ? "Rotate Bones" : "Scale Bones";
    rig_edit_model_edit_(label, [&](RigModel& m) {
        rs::transform_endpoints(m, rig_edit_drag_base_, rig_edit_sel_, rig_delta, glm::mat3(rig_delta));
        rig_edit_apply_x_mirror_(m);
    }, "rig_transform");
}

void EditorApp::rig_edit_add_or_extrude_(bool extrude) {
    namespace rs = toy::editor::rig_sel;
    if (!extrude) {
        // Add: a free-standing root bone at the 3D cursor, Blender's Shift+A.
        const glm::vec3 at = rig_edit_cursor_rig_();
        int new_i = -1;
        rig_edit_model_edit_("Add Bone", [&](RigModel& m) {
            new_i = m.add_bone(toy::editor::rig_ops::unique_bone_name(m, "bone"), -1, at, at + glm::vec3(0.0f, 0.0f, 0.2f));
        });
        select_rig_bone(new_i);
        return;
    }
    // Extrude: from EVERY selected tail, as Blender does -- extruding both arms of a selection in
    // one keystroke is the whole reason to have a multi-selection here.
    std::vector<int> from_bones;
    for (int i : rs::selected_bones(rig_edit_sel_)) {
        if (static_cast<size_t>(i) < rig_edit_sel_.bones.size() && rig_edit_sel_.bones[static_cast<size_t>(i)].tail) from_bones.push_back(i);
    }
    if (from_bones.empty()) {
        const int a = rig_edit_active_bone_();
        if (a < 0) {
            log_info("Rig Edit: select a bone (or its tail) first -- E extrudes a new child FROM it");
            return;
        }
        from_bones.push_back(a);
    }
    std::vector<std::string> created;
    rig_edit_model_edit_("Extrude Bones", [&](RigModel& m) {
        for (int from : from_bones) {
            if (static_cast<size_t>(from) >= m.bones.size()) continue;
            const RigModelBone& fb = m.bones[static_cast<size_t>(from)];
            const glm::vec3 dir_len = fb.tail - fb.head;
            const glm::vec3 dir = glm::length(dir_len) > 1e-6f ? glm::normalize(dir_len) : glm::vec3(0.0f, 0.0f, 1.0f);
            const float len = std::max(m.bone_length(from), 0.2f);
            const std::string name = toy::editor::rig_ops::unique_bone_name(m, "bone");
            const int made = m.extrude_bone(from, name, fb.tail + dir * len);
            if (made >= 0) created.push_back(name);
        }
    });
    // The new tips end up selected, so the Grab that usually follows an extrude moves them.
    rs::validate(rig_edit_sel_, rig_edit_.model);
    rs::select_none(rig_edit_sel_);
    for (const std::string& n : created) {
        const int i = rig_edit_.model.find_bone(n);
        if (i < 0) continue;
        rig_edit_sel_.bones[static_cast<size_t>(i)].head = true;
        rig_edit_sel_.bones[static_cast<size_t>(i)].tail = true;
        rig_edit_sel_.active = i;
    }
}

void EditorApp::rig_edit_delete_selected_() {
    namespace rs = toy::editor::rig_sel;
    auto targets = rs::fully_selected_bones(rig_edit_sel_);
    if (targets.empty()) {
        const int a = rig_edit_active_bone_();
        if (a < 0) return;
        targets.push_back(a);
    }
    rig_edit_model_edit_("Delete Bones", [&](RigModel& m) {
        // DESCENDING: delete_bone shifts every index above the one it removes, so going up the
        // list would delete the wrong bones after the first.
        for (auto it = targets.rbegin(); it != targets.rend(); ++it) m.delete_bone(*it);
    });
    rig_edit_sel_ = rs::RigSelection{};
    rig_edit_validate_selection_();
}

void EditorApp::rig_edit_duplicate_selected_() {
    namespace rs = toy::editor::rig_sel;
    const auto targets = rs::fully_selected_bones(rig_edit_sel_);
    if (targets.empty()) return;
    std::vector<std::string> created;
    rig_edit_model_edit_("Duplicate Bones", [&](RigModel& m) {
        for (int i : targets) {
            if (static_cast<size_t>(i) >= m.bones.size()) continue;
            RigModelBone b = m.bones[static_cast<size_t>(i)];
            b.name = toy::editor::rig_ops::unique_bone_name(m, b.name);
            b.connected = false;   // a copy is free-standing until the user parents it
            m.bones.push_back(b);
            created.push_back(b.name);
        }
        m.sort_parent_first();
    });
    rs::validate(rig_edit_sel_, rig_edit_.model);
    rs::select_none(rig_edit_sel_);
    for (const std::string& n : created) {
        const int i = rig_edit_.model.find_bone(n);
        if (i < 0) continue;
        rig_edit_sel_.bones[static_cast<size_t>(i)].head = true;
        rig_edit_sel_.bones[static_cast<size_t>(i)].tail = true;
        rig_edit_sel_.active = i;
    }
}

void EditorApp::rig_edit_parent_to_active_() {
    namespace rs = toy::editor::rig_sel;
    const int active = rig_edit_active_bone_();
    if (active < 0) return;
    const auto targets = rs::fully_selected_bones(rig_edit_sel_);
    rig_edit_model_edit_("Parent Bones", [&](RigModel& m) {
        for (int i : targets) {
            if (i == active) continue;
            m.reparent_bone(i, active);
        }
        m.sort_parent_first();
    });
    rig_edit_validate_selection_();
}

void EditorApp::rig_edit_clear_parent_() {
    namespace rs = toy::editor::rig_sel;
    const auto targets = rs::fully_selected_bones(rig_edit_sel_);
    if (targets.empty()) return;
    rig_edit_model_edit_("Clear Parent", [&](RigModel& m) {
        for (int i : targets) m.reparent_bone(i, -1);
        m.sort_parent_first();
    });
    rig_edit_validate_selection_();
}

void EditorApp::rig_edit_fill_() {
    int made = -1;
    rig_edit_model_edit_("Fill Between Joints", [&](RigModel& m) {
        made = toy::editor::rig_ops::fill_between_joints(m, rig_edit_sel_, "bone");
    });
    if (made < 0) log_info("Rig Edit: F needs exactly TWO selected endpoints to span");
}

void EditorApp::rig_edit_merge_() {
    int removed = 0;
    rig_edit_model_edit_("Merge Bones", [&](RigModel& m) {
        removed = toy::editor::rig_ops::merge_selected_chains(m, rig_edit_sel_);
    });
    if (removed == 0) log_info("Rig Edit: Alt+M merges a CONNECTED parent/child run -- select the whole chain");
}

void EditorApp::rig_edit_subdivide_(int cuts) {
    rig_edit_model_edit_("Subdivide Bones", [&](RigModel& m) {
        toy::editor::rig_ops::subdivide_selected(m, rig_edit_sel_, cuts);
    });
}

void EditorApp::rig_edit_recalc_roll_(int mode) {
    using toy::editor::rig_ops::RollTarget;
    RollTarget t;
    switch (mode) {
        case 1: t.vector = glm::vec3(0, 0, -1); break;
        case 2: t.vector = glm::vec3(1, 0, 0); break;
        case 3: t.kind = RollTarget::Kind::Point; t.vector = rig_edit_cursor_rig_(); break;
        case 4: t.kind = RollTarget::Kind::ActiveBone; break;
        default: t.vector = glm::vec3(0, 0, 1); break;
    }
    rig_edit_model_edit_("Recalculate Roll", [&](RigModel& m) { toy::editor::rig_ops::recalculate_roll(m, rig_edit_sel_, t); });
}

void EditorApp::rig_edit_align_to_active_() {
    rig_edit_model_edit_("Align Bones", [&](RigModel& m) { toy::editor::rig_ops::align_to_active(m, rig_edit_sel_); });
}

void EditorApp::rig_edit_symmetrize_(bool from_positive) {
    namespace ops = toy::editor::rig_ops;
    std::vector<std::string> skipped;
    std::vector<ops::BoneRename> renames;
    int touched = 0;
    rig_edit_model_edit_("Symmetrize", [&](RigModel& m) {
        // An off-centre bone with no side in its name takes the side it stands on, so it has a
        // partner name to be mirrored onto.
        ops::auto_name_sides(m, rig_edit_sel_, 0, &renames);
        touched = ops::symmetrize(m, rig_edit_sel_, from_positive ? ops::SymmetrizeDirection::PositiveToNegative
                                                                  : ops::SymmetrizeDirection::NegativeToPositive,
                                  0, &skipped);
    });
    for (const ops::BoneRename& r : renames) rig_edit_repoint_bone_(r.from, r.to);
    if (!renames.empty()) log_info("Rig Edit: Symmetrize named " + std::to_string(renames.size()) + " bone(s) by side (e.g. '" + renames.front().to + "')");
    if (!skipped.empty()) {
        log_info("Rig Edit: Symmetrize skipped " + std::to_string(skipped.size()) +
                 " centre bone(s) with no side to mirror (e.g. '" + skipped.front() + "')");
    }
    if (touched == 0 && skipped.empty()) {
        log_info(std::string("Rig Edit: Symmetrize needs fully-selected bones on the ") + (from_positive ? "+X" : "-X") + " side");
    }
}

void EditorApp::rig_edit_auto_name_sides_() {
    namespace ops = toy::editor::rig_ops;
    std::vector<ops::BoneRename> renames;
    rig_edit_model_edit_("Auto-Name Left/Right", [&](RigModel& m) { ops::auto_name_sides(m, rig_edit_sel_, 0, &renames); });
    for (const ops::BoneRename& r : renames) rig_edit_repoint_bone_(r.from, r.to);
    log_info(renames.empty() ? std::string("Rig Edit: no selected off-centre bone lacks a side")
                             : "Rig Edit: named " + std::to_string(renames.size()) + " bone(s) by side");
}

void EditorApp::rig_edit_flip_names_() {
    namespace ops = toy::editor::rig_ops;
    std::vector<ops::BoneRename> renames;
    int changed = 0;
    rig_edit_model_edit_("Flip Names", [&](RigModel& m) { changed = ops::flip_names(m, rig_edit_sel_, &renames); });
    for (const ops::BoneRename& r : renames) rig_edit_repoint_bone_(r.from, r.to);
    log_info(changed == 0 ? std::string("Rig Edit: Flip Names needs selected bones with a side whose opposite name is free or selected")
                          : "Rig Edit: flipped " + std::to_string(changed) + " bone name(s)");
}

void EditorApp::rig_edit_extrude_mirrored_() {
    namespace rs = toy::editor::rig_sel;
    std::vector<int> from_bones;
    for (int i : rs::selected_bones(rig_edit_sel_)) {
        if (static_cast<size_t>(i) < rig_edit_sel_.bones.size() && rig_edit_sel_.bones[static_cast<size_t>(i)].tail) from_bones.push_back(i);
    }
    if (from_bones.empty() && rig_edit_active_bone_() >= 0) from_bones.push_back(rig_edit_active_bone_());
    if (from_bones.empty()) {
        log_info("Rig Edit: select a bone (or its tail) first -- Shift+E extrudes a mirrored pair FROM it");
        return;
    }
    std::vector<std::string> created;
    rig_edit_model_edit_("Extrude Mirrored", [&](RigModel& m) { created = toy::editor::rig_ops::extrude_mirrored(m, from_bones, 0); });
    // The +X tips end up selected and X-Axis Mirror is on, so the grab that follows moves both.
    rs::validate(rig_edit_sel_, rig_edit_.model);
    rs::select_none(rig_edit_sel_);
    for (const std::string& n : created) {
        const int i = rig_edit_.model.find_bone(n);
        if (i < 0) continue;
        const RigModelBone& b = rig_edit_.model.bones[static_cast<size_t>(i)];
        const bool paired = rig_edit_.model.find_bone(mirrored_bone_name(n).value_or(std::string())) >= 0;
        if (paired && b.tail.x < 0.0f) continue;
        rig_edit_sel_.bones[static_cast<size_t>(i)].tail = true;
        rig_edit_sel_.active = i;
    }
    if (!created.empty()) rig_edit_x_mirror_ = true;
}

glm::vec3 EditorApp::rig_edit_cursor_rig_() const {
    return glm::vec3(glm::inverse(rig_edit_owner_world_()) * glm::vec4(cursor3d_, 1.0f));
}

void EditorApp::rig_edit_apply_x_mirror_(RigModel& m) {
    if (!rig_edit_x_mirror_ || rig_edit_mirror_map_.empty()) return;
    toy::editor::rig_ops::apply_rig_mirror_map(m, rig_edit_drag_base_, rig_edit_sel_, rig_edit_mirror_map_, 0);
}

void EditorApp::rig_edit_set_roll_(float degrees) {
    const int i = rig_edit_active_bone_();
    if (i < 0) return;
    rig_edit_model_edit_("Set Roll", [&](RigModel& m) { m.set_roll(i, degrees); });
}

void EditorApp::rig_edit_rename_selected_(const std::string& to) {
    const int i = rig_edit_active_bone_();
    if (i < 0) return;
    const std::string from = rig_edit_.model.bones[static_cast<size_t>(i)].name;
    if (from == to) return;
    bool ok = false;
    rig_edit_model_edit_("Rename Bone", [&](RigModel& m) { ok = m.rename_bone(i, to); });
    if (!ok) {
        log_info("Rig Edit: can't rename '" + from + "' to '" + to + "' -- empty, or already taken by another bone");
        return;
    }
    if (rig_edit_.path.empty()) {
        log_info("Rig Edit: renamed '" + from + "' to '" + to + "' (not yet saved -- nothing could reference it by path yet)");
        return;
    }
    const int changed = rig_edit_repoint_bone_(from, to);
    log_info("Rig Edit: renamed '" + from + "' to '" + to + "'" +
             (changed > 0 ? ", updated " + std::to_string(changed) + " referring file(s)" : std::string()));
}

int EditorApp::rig_edit_repoint_bone_(const std::string& from, const std::string& to) {
    if (rig_edit_.path.empty()) return 0;
    std::vector<fs::path> renamed_meshes;
    const int changed = project_.rename_rig_bone_everywhere(project_.relative(rig_edit_.path), from, to, &renamed_meshes);
    // The open scene's skins under this rig: the file walk above only sees what is saved.
    {
        std::vector<fs::path> open_scene_meshes;
        doc_.for_each_object([&](const Node& n, int) {
            const ObjectId id = SceneDocument::id_of(n);
            if (id != rig_edit_object_ && !doc_.is_ancestor(rig_edit_object_, id)) return;
            if (doc_.find_component(id, "SkinnedMeshRenderer") < 0) return;
            const std::string key = object_mesh_key_(n);
            if (!key.empty()) open_scene_meshes.push_back(resolve_mesh_key_(key));
        });
        for (const fs::path& p : open_scene_meshes) {
            if (std::find(renamed_meshes.begin(), renamed_meshes.end(), p) != renamed_meshes.end()) continue;
            if (Project::rename_mesh_vertex_group(p, from, to)) renamed_meshes.push_back(p);
        }
    }
    // A mesh document held open (or parked) would write the old group name back on its next save.
    auto rename_group = [&](MeshDocument& d) {
        for (std::string& g : d.mesh.groups) if (g == from) g = to;
    };
    for (const fs::path& p : renamed_meshes) {
        if (mesh_.open() && mesh_.path == p) rename_group(mesh_);
        if (auto it = parked_meshes_.find(p); it != parked_meshes_.end()) rename_group(it->second);
    }
    if (!renamed_meshes.empty()) {
        mesh_cache_.clear();
        mesh_resolve_cache_.clear();
        engine_.assets().reload_changed();
    }
    return changed;
}

void EditorApp::rig_edit_reparent_selected_(int new_parent) {
    const int i = rig_edit_active_bone_();
    if (new_parent == -2 || i < 0) return;
    bool ok = false;
    rig_edit_model_edit_("Reparent Bone", [&](RigModel& m) { ok = m.reparent_bone(i, new_parent); });
    if (!ok) log_info("Rig Edit: can't reparent -- the target must be an EARLIER bone in the list, and not create a cycle");
}

void EditorApp::rig_edit_set_connected_(bool on) {
    const int i = rig_edit_active_bone_();
    if (i < 0) return;
    rig_edit_model_edit_("Toggle Connected", [&](RigModel& m) { m.set_connected(i, on); });
}

void EditorApp::rig_edit_save_() {
    rig_edit_.dirty = false;
    if (rig_edit_.path.empty()) {
        const std::string base = timeline_panel_->anim_name_of_(rig_edit_object_, "rig");
        std::string name = base;
        fs::path candidate = project_.assets() / "rigs" / (name + ".yaml");
        for (int i = 1; coopa::yaml::document_exists(candidate); ++i) {
            char buf[16];
            std::snprintf(buf, sizeof(buf), "_%03d", i);
            candidate = project_.assets() / "rigs" / (base + buf + ".yaml");
        }
        rig_edit_.path = candidate;
        if (rig_edit_.model.name.empty() || rig_edit_.model.name == "rig") rig_edit_.model.name = base;
    }
    try {
        fs::create_directories(rig_edit_.path.parent_path());
        coopa::yaml::save_document(rig_edit_.path, rig_edit_.model.to_node());
    } catch (const std::exception& e) {
        log_error("Rig Edit: could not save " + rig_edit_.path.string() + ": " + e.what());
        return;
    }
    ++rig_edit_.revision;
    // The live Rig and every skin bound to it follow the file before the next frame draws.
    engine_.assets().reload_changed();
    const int ci = doc_.find_component(rig_edit_object_, "Rig");
    if (ci < 0) {
        Node comp = Node::mapping();
        comp["type"] = Node(std::string("Rig"));
        comp["rig"] = Node(project_.relative(rig_edit_.path));
        apply_(doc_.add_component(rig_edit_object_, comp));
    } else if (const Node* obj = doc_.find(rig_edit_object_)) {
        // A Rig component added by hand names no file until its first save.
        Node comp = obj->at("components").as_seq()[static_cast<size_t>(ci)];
        if (get_string(comp, "rig").empty()) {
            comp["rig"] = Node(project_.relative(rig_edit_.path));
            apply_(doc_.set_component(rig_edit_object_, ci, comp, "Save Rig"));
        }
    }
}

void EditorApp::rig_edit_frame_(float dt) {
    (void)dt;
    if (!rig_edit_object_) return;
    // Not mid-drag: a modal re-applies its cumulative result every frame, so saving during one
    // would rewrite the YAML once per frame for the whole gesture. The save lands on confirm.
    if (rig_edit_.dirty && !rig_edit_modal_.active()) rig_edit_save_();
    if (!ui().input().down[0]) rig_edit_.undo.end_merge();
}

void EditorApp::rig_edit_keymap_(imm::Context& ctx, const ViewProj& vp, glm::vec2 m) {
    // A running modal is driven from handle_viewport_input_'s shared ownership block, beside
    // modal_ and bone_modal_ -- not from here. Here is only reached when the viewport is hovered
    // and no popup is open, so a modal run from this function could be stranded by any binding
    // that opens a popup (Z, Shift+S, Ctrl+Tab...).
    namespace rs = toy::editor::rig_sel;
    if (playing() || ctx.wants_keyboard()) return;
    // Selection first: these work with nothing selected, so they cannot sit behind the guard.
    if (ctx.shortcut(Key::A)) { rs::select_all(rig_edit_sel_, rig_edit_.model); return; }
    if (ctx.shortcut(Key::A, Mods::Alt)) { rs::select_none(rig_edit_sel_); return; }
    if (ctx.shortcut(Key::I, Mods::Control)) { rs::invert_selection(rig_edit_sel_); return; }
    if (ctx.shortcut(Key::A, Mods::Shift)) { rig_edit_add_or_extrude_(false); return; }
    if (ctx.shortcut(Key::W)) { ctx.open_popup("vp_rig_ctx", m); return; }

    // Ctrl+R is Roll (the bone's twist); plain R rotates the selected endpoints, as everywhere
    // else in the editor. rig_edit_roll_modal_ is what tells apply_ which of the two this is.
    if (ctx.shortcut(Key::R, Mods::Control)) { rig_edit_roll_modal_ = true; start_rig_edit_modal_(ModalKind::Rotate, vp, m); return; }
    if (rs::empty(rig_edit_sel_)) return;   // everything below acts on the selection
    if (ctx.shortcut(Key::G)) { rig_edit_roll_modal_ = false; start_rig_edit_modal_(ModalKind::Grab, vp, m); return; }
    if (ctx.shortcut(Key::R)) { rig_edit_roll_modal_ = false; start_rig_edit_modal_(ModalKind::Rotate, vp, m); return; }
    if (ctx.shortcut(Key::S)) { rig_edit_roll_modal_ = false; start_rig_edit_modal_(ModalKind::Scale, vp, m); return; }
    if (ctx.shortcut(Key::E, Mods::Shift)) { rig_edit_extrude_mirrored_(); return; }
    if (ctx.shortcut(Key::E)) { rig_edit_add_or_extrude_(true); return; }
    if (ctx.shortcut(Key::D, Mods::Shift)) { rig_edit_duplicate_selected_(); return; }
    if (ctx.shortcut(Key::P, Mods::Control)) { rig_edit_parent_to_active_(); return; }
    if (ctx.shortcut(Key::P, Mods::Alt)) { rig_edit_clear_parent_(); return; }
    if (ctx.shortcut(Key::F)) { rig_edit_fill_(); return; }
    if (ctx.shortcut(Key::M, Mods::Alt)) { rig_edit_merge_(); return; }
    if (ctx.shortcut(Key::N, Mods::Control)) { ctx.open_popup("vp_rig_roll_menu", m); return; }
    if (ctx.shortcut(Key::A, Mods::Control | Mods::Alt)) { rig_edit_align_to_active_(); return; }
    if (ctx.shortcut(Key::X) || ctx.shortcut(Key::Delete)) { rig_edit_delete_selected_(); return; }
}

void EditorApp::begin_bone_transform_() {
    bone_drag_starts_.clear();
    toy::rig::Rig* rig = pose_rig_component_();
    if (!rig) return;
    for (int i : pose_bones_selected_) {
        if (i < 0 || static_cast<std::size_t>(i) >= rig->bone_count()) continue;
        const auto& pc = rig->pose(static_cast<std::size_t>(i));
        bone_drag_starts_[i] = BonePoseDragStart{pc.location, pc.rotation, pc.scale};
    }
}

void EditorApp::start_bone_modal_(ModalKind kind, const ViewProj& vp, glm::vec2 mouse) {
    if (playing() || pose_bones_selected_.empty()) return;
    toy::rig::Rig* rig = pose_rig_component_();
    if (!rig) return;
    // Pivot: centroid of the selected bones' world heads. Basis for the "local" second-axis
    // press: a single selected bone's own world rotation (Blender's pose-mode default), or the
    // rig owner's world rotation with several selected -- no one bone's axes would read as
    // "the" local frame then.
    glm::vec3 pivot(0.0f);
    int n = 0;
    for (int i : pose_bones_selected_) {
        if (i < 0 || static_cast<std::size_t>(i) >= rig->bone_count()) continue;
        pivot += glm::vec3(rig->world_matrix(static_cast<std::size_t>(i))[3]);
        ++n;
    }
    if (n == 0) return;
    pivot /= static_cast<float>(n);
    glm::mat3 basis(1.0f);
    const glm::mat4& basis_src = pose_bones_selected_.size() == 1 && static_cast<std::size_t>(pose_bones_selected_[0]) < rig->bone_count()
                                      ? rig->world_matrix(static_cast<std::size_t>(pose_bones_selected_[0]))
                                      : (rig->owner && rig->owner->get_transform() ? rig->owner->get_transform()->get_world_matrix()
                                                                                   : glm::mat4(1.0f));
    basis = glm::mat3(basis_src);
    for (int c = 0; c < 3; ++c) basis[c] = glm::normalize(basis[c]);
    begin_bone_transform_();
    pose_modal_before_ = pose_snapshot_();
    pose_modal_pending_ = true;
    bone_modal_.begin(kind, vp, pivot, basis, mouse, std::nullopt, "local", false);
}

void EditorApp::run_bone_modal_(imm::Context& ctx, const ViewProj& vp, bool ctrl, bool shift) {
    const auto& in = ctx.input();
    const ModalKind kind = bone_modal_.kind();
    bone_modal_.snap_step = snap_adaptive_ ? grid_step_() : gizmo_.translate_snap;
    const auto outcome = bone_modal_.update(vp, ctx.mouse(), in.keys, in.pressed[0], in.pressed[1], ctrl != snap_on_, shift,
                                            in.down[2], in.pressed[2]);
    ctx.consume_keyboard();
    if (outcome == ModalTransform::Outcome::Cancelled) {
        apply_bone_modal_(kind, ModalTransform::Result{});
        return;
    }
    apply_bone_modal_(kind, bone_modal_.result());
    for (const auto& [axis_v, primary] : bone_modal_.guide_axes()) {
        const glm::vec3 p = bone_modal_.pivot();
        auto a = vp.project(p - axis_v * 1000.0f), b = vp.project(p + axis_v * 1000.0f);
        auto c = vp.project(p);
        if (!c) continue;
        if (!a) a = c;
        if (!b) b = c;
        const glm::vec4 col = imm::with_alpha(ctx.style.accent, primary ? 0.9f : 0.4f);
        ctx.line(*a, *b, col, primary ? 1.3f : 1.0f);
    }
}

void EditorApp::apply_bone_modal_(ModalKind kind, const ModalTransform::Result& r) {
    toy::rig::Rig* rig = pose_rig_component_();
    if (!rig) return;
    const int k = kind == ModalKind::Grab ? 0 : kind == ModalKind::Rotate ? 1 : 2;
    for (const auto& [i, start] : bone_drag_starts_) {
        if (static_cast<std::size_t>(i) >= rig->bone_count()) continue;
        auto& pc = rig->pose(static_cast<std::size_t>(i));
        pc.location = start.location;
        pc.rotation = start.rotation;
        pc.scale = start.scale;
        if (k == 0) toy::editor::rig_pose_edit::apply_translate_delta(*rig, static_cast<std::size_t>(i), r.translate);
        else if (k == 1) toy::editor::rig_pose_edit::apply_rotate_delta(*rig, static_cast<std::size_t>(i), r.rotate_axis, r.rotate_deg);
        else toy::editor::rig_pose_edit::apply_scale_delta(*rig, static_cast<std::size_t>(i), r.scale);
    }
}

void EditorApp::clear_bone_transform_(int what) {
    toy::rig::Rig* rig = pose_rig_component_();
    if (!rig) return;
    PoseUndoScope undo_scope{*this, "Clear Pose", pose_snapshot_(), {}};
    for (int i : pose_bones_selected_) {
        if (i < 0 || static_cast<std::size_t>(i) >= rig->bone_count()) continue;
        if (what == 0) toy::editor::rig_pose_edit::clear_location(*rig, static_cast<std::size_t>(i));
        else if (what == 1) toy::editor::rig_pose_edit::clear_rotation(*rig, static_cast<std::size_t>(i));
        else toy::editor::rig_pose_edit::clear_scale(*rig, static_cast<std::size_t>(i));
    }
}

std::vector<ObjectId> EditorApp::visible_ids_() const {
    std::vector<ObjectId> out;
    for (ObjectId id : doc_.all_ids()) if (!hidden_.count(id)) out.push_back(id);
    return out;
}

void EditorApp::hide_(const std::vector<ObjectId>& ids) {
    for (ObjectId id : ids) hidden_.insert(id);
    for (ObjectId id : ids) if (doc_.is_selected(id)) doc_.select(id, true);
    apply_hidden_();
}

void EditorApp::unhide_all_() {
    for (ObjectId id : hidden_) {
        if (auto* live = sync_.live(id)) {
            const Node* n = doc_.find(id);
            live->set_active(n ? get_bool(*n, "active", true) : true);
        }
        doc_.select(id, true);
    }
    hidden_.clear();
}

void EditorApp::apply_hidden_() {
    for (ObjectId id : hidden_) if (auto* live = sync_.live(id)) live->set_active(false);
    for (ObjectId id : isolated_) if (auto* live = sync_.live(id)) live->set_active(false);
}

glm::mat4 EditorApp::world_of_(ObjectId id) {
    if (auto* live = sync_.live(id); live && live->get_transform()) return live->get_transform()->transform().get_world_matrix();
    return glm::mat4(1.0f);
}

void EditorApp::decompose_(const glm::mat4& m, glm::vec3& pos, glm::vec3& rot, glm::vec3& scl) {
    pos = glm::vec3(m[3]);
    scl = glm::vec3(glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2])));
    glm::mat4 r(1.0f);
    for (int i = 0; i < 3; ++i) r[i] = glm::vec4(glm::vec3(m[i]) / std::max(scl[i], 1e-8f), 0.0f);
    rot = matrix_to_euler(r);
}

void EditorApp::set_world_transform_(ObjectId id, const glm::mat4& world, const glm::mat4& parent_world, const std::string& label) {
    glm::vec3 p, r, s;
    decompose_(glm::inverse(parent_world) * world, p, r, s);
    apply_(doc_.set_transform(id, p, r, s, label));   // structural (reparenting): always the document
}

void EditorApp::parent_selection_to_active_() {
    const ObjectId parent = doc_.primary();
    if (!parent || doc_.selection().size() < 2) { log_warn("Select the children, then the parent last (active)"); return; }
    const glm::mat4 pw = world_of_(parent);
    for (ObjectId id : std::vector<ObjectId>(doc_.selection())) {
        if (id == parent || doc_.is_ancestor(id, parent)) continue;
        const glm::mat4 w = world_of_(id);
        if (doc_.reparent(id, parent).scope != ChangeScope::None) set_world_transform_(id, w, pw, "Keep Transform");
    }
    queue_rebuild_();
}

ObjectId EditorApp::bone_parent_rig() const {
    const ObjectId object = doc_.primary();
    if (!object) return 0;
    ObjectId rig = 0;
    if (pose_rig_ && pose_rig_component_()) rig = pose_rig_;
    if (!rig) {
        for (ObjectId id : doc_.selection()) {
            if (id != object && rig_edit_target_of_(id)) { rig = id; break; }
        }
    }
    if (!rig) {
        for (std::optional<ObjectId> cur = doc_.parent_of(object); cur && *cur != 0; cur = doc_.parent_of(*cur)) {
            if (rig_edit_target_of_(*cur)) { rig = *cur; break; }
        }
    }
    return rig == object ? 0 : rig;
}

bool EditorApp::parent_to_bone(ObjectId object, ObjectId rig_object, const std::string& bone) {
    if (playing() || !object || !rig_object || object == rig_object) return false;
    auto* rig_live = sync_.live(rig_object);
    auto* rig = rig_live ? rig_live->get_component<toy::rig::Rig>() : nullptr;
    const int bi = rig ? rig->find_bone(bone) : -1;
    if (bi < 0) {
        log_error("Parent to Bone: the rig has no bone named '" + bone + "'");
        return false;
    }
    if (doc_.is_ancestor(object, rig_object)) {
        log_error("Parent to Bone: the rig is inside that object");
        return false;
    }
    // A BoneAttachment places its object at (bone anchor) * (the object's own Transform), so
    // the Transform that keeps it where it is now is its pose measured from the bone's head.
    const glm::mat4 world = world_of_(object);
    const glm::mat4 anchor = rig->world_matrix(static_cast<size_t>(bi));
    if (!doc_.is_ancestor(rig_object, object)) doc_.reparent(object, rig_object);
    set_world_transform_(object, world, anchor, "Parent to Bone");
    Node comp = default_component("BoneAttachment");
    const int ci = doc_.find_component(object, "BoneAttachment");
    if (ci >= 0) comp = doc_.find(object)->at("components").as_seq()[static_cast<size_t>(ci)];
    comp["bone"] = Node(bone);
    erase_key(comp, "at");   // the head, which is the default
    erase_key(comp, "rig");  // found from the object's ancestors
    if (ci >= 0) apply_(doc_.set_component(object, ci, comp, "Parent to Bone"));
    else apply_(doc_.add_component(object, comp));
    queue_rebuild_();
    log_info("Parent to Bone: " + timeline_panel_->anim_name_of_(object, "object") + " rides " + bone);
    return true;
}

void EditorApp::clear_parent_keep_transform_() {
    for (ObjectId id : std::vector<ObjectId>(doc_.selection())) {
        const glm::mat4 w = world_of_(id);
        if (doc_.reparent(id, 0).scope != ChangeScope::None) set_world_transform_(id, w, glm::mat4(1.0f), "Keep Transform");
    }
    queue_rebuild_();
}

void EditorApp::clear_transform_(int what) {
    for (ObjectId id : doc_.selection()) {
        glm::vec3 p, r, s;
        timeline_panel_->get_object_transform_(id, p, r, s);
        if (what == 0) p = glm::vec3(0.0f);
        if (what == 1) r = glm::vec3(0.0f);
        if (what == 2) s = glm::vec3(1.0f);
        timeline_panel_->set_object_transform_(id, p, r, s, what == 0 ? "Clear Location" : what == 1 ? "Clear Rotation" : "Clear Scale");
    }
}

void EditorApp::selection_to_cursor_() {
    for (ObjectId id : doc_.selection()) {
        glm::mat4 w = world_of_(id);
        w[3] = glm::vec4(cursor3d_, 1.0f);
        const auto parent = doc_.parent_of(id);
        set_world_transform_(id, w, parent && *parent ? world_of_(*parent) : glm::mat4(1.0f), "Selection to Cursor");
    }
}

void EditorApp::view_through_scene_camera_() {
    ObjectId cam_id = 0;
    for (ObjectId id : doc_.all_ids()) {
        const int ci = doc_.find_component(id, "Camera");
        if (ci < 0) continue;
        if (!cam_id || get_bool(doc_.find(id)->at("components").as_seq()[static_cast<size_t>(ci)], "main", false)) cam_id = id;
    }
    if (!cam_id) { log_warn("The scene has no camera"); return; }
    const glm::mat4 w = world_of_(cam_id);
    const glm::vec3 pos(w[3]);
    const glm::vec3 fwd = -glm::normalize(glm::vec3(w[2]));
    const glm::vec3 od = -fwd;
    camera_.pitch_deg = glm::degrees(std::asin(std::clamp(od.z, -1.0f, 1.0f)));
    camera_.yaw_deg = glm::degrees(std::atan2(od.x, -od.y));
    camera_.focus = pos + fwd * camera_.distance;
    const Node& c = doc_.find(cam_id)->at("components").as_seq()[static_cast<size_t>(doc_.find_component(cam_id, "Camera"))];
    camera_.fov = get_float(c, "fov", camera_.fov);
    camera_.apply();
}

void EditorApp::align_scene_camera_to_view_() {
    for (ObjectId id : doc_.all_ids()) {
        if (doc_.find_component(id, "Camera") < 0) continue;
        glm::mat4 w = glm::translate(glm::mat4(1.0f), camera_.position()) *
                      euler_to_matrix(glm::vec3(90.0f - camera_.pitch_deg, 0.0f, camera_.yaw_deg));
        const auto parent = doc_.parent_of(id);
        set_world_transform_(id, w, parent && *parent ? world_of_(*parent) : glm::mat4(1.0f), "Align Camera to View");
        log_info("Camera aligned to view");
        return;
    }
}

void EditorApp::toggle_edit_mode_() {
    if (playing()) return;
    if (active_type_ == AssetType::Mesh) {   // a mesh asset: Object <-> Edit on the asset itself
        set_interaction_mode(mode_ == InteractionMode::Object ? InteractionMode::Edit : InteractionMode::Object);
        return;
    }
    if (asset_view_()) return;
    // Tab cycles Object -> Rig Edit -> Mesh Edit -> Object on an object that has both a rig and
    // a mesh of its own, and is a plain two-way toggle when it has only one of them. A rigged
    // character's parts usually hang off BoneAttachment children, so "both" is the uncommon
    // case (a skinned root) -- but it is the only way to reach the mesh of one without
    // selecting a child, so Tab has to reach it.
    const ObjectId sel = doc_.primary();
    const ObjectId rig = rig_edit_target_of_(sel);
    const Node* obj = sel ? doc_.find(sel) : nullptr;
    // effective_(): a placed prefab's own node carries only its overrides, so an inherited
    // SkinnedMeshRenderer is invisible without the merge (every other object_mesh_key_ caller
    // does the same).
    const bool has_mesh = obj && !object_mesh_key_(instances_panel_->effective_(*obj)).empty();
    if (rig_edit_object_) {                     // Rig Edit -> Mesh Edit, or out
        exit_rig_edit_mode_();
        if (has_mesh) enter_mesh_mode_(InteractionMode::Edit);
        return;
    }
    if (edit_object_) { exit_mesh_mode_(); return; }   // Mesh Edit -> Object
    if (rig) { set_interaction_mode(InteractionMode::RigEdit); return; }   // Object -> Rig Edit
    enter_mesh_mode_(InteractionMode::Edit);                               // Object -> Mesh Edit
}

std::string EditorApp::object_mesh_key_(const Node& obj) {
    if (!obj.contains("components")) return {};
    std::string water;
    for (const auto& c : obj.at("components").as_seq()) {
        const std::string type = component_type(c);
        if (type == "MeshRenderer" || type == "SkinnedMeshRenderer") {
            // A skinned mesh's MeshRenderer has no mesh of its own: the SkinnedMeshRenderer's is it.
            std::string key = get_string(c, "mesh_path");
            if (!key.empty()) return key;
        } else if (type == "WaterBody") {
            water = get_string(c, "mesh_path");
        }
    }
    return water;
}

fs::path EditorApp::resolve_mesh_key_(const std::string& key) {
    const fs::path dir = (doc_.path().empty() ? sync_.fallback_path : doc_.path()).parent_path();
    return coopa::yaml::resolve_variant(engine_.assets().source().resolve("meshes/" + key + ".yaml", dir.string()));
}

std::string EditorApp::water_grid_to_mesh_(ObjectId id, int water_ci) {
    const Node* obj = doc_.find(id);
    if (!obj) return {};
    Node comp = obj->at("components").as_seq()[static_cast<size_t>(water_ci)];
    glm::vec2 size(20.0f);   // WaterBody's defaults
    int res = 48;
    if (comp.contains("size")) {
        const Node& s = comp.at("size");
        if (s.contains("x")) size.x = s.at("x").get_value<float>();
        if (s.contains("y")) size.y = s.at("y").get_value<float>();
    }
    if (comp.contains("resolution")) res = static_cast<int>(comp.at("resolution").get_value<int64_t>());
    res = std::clamp(res, 1, 512);

    // The same grid WaterSystem generates (local XY, centred, one UV tile across).
    EditMesh m;
    for (int y = 0; y <= res; ++y)
        for (int x = 0; x <= res; ++x)
            m.positions.push_back({(x / float(res) - 0.5f) * size.x, (y / float(res) - 0.5f) * size.y, 0.0f});
    auto idx = [&](int x, int y) { return static_cast<uint32_t>(y * (res + 1) + x); };
    auto uv = [&](int x, int y) { return glm::vec2(x / float(res), y / float(res)); };
    for (int y = 0; y < res; ++y)
        for (int x = 0; x < res; ++x) {
            Face f;
            f.corners = {{idx(x, y), uv(x, y)}, {idx(x + 1, y), uv(x + 1, y)},
                         {idx(x + 1, y + 1), uv(x + 1, y + 1)}, {idx(x, y + 1), uv(x, y + 1)}};
            m.faces.push_back(std::move(f));
        }

    std::string base = get_string(*obj, "name");
    if (base.empty()) base = "water";
    for (char& c : base) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') c = '_';
    }
    base += "_surface";
    const fs::path dir = doc_.path().empty() ? project_.assets() / "meshes" : doc_.path().parent_path() / "meshes";
    std::string key = base;
    for (int n = 2; coopa::yaml::document_exists(dir / (key + ".yaml")); ++n) key = base + "_" + std::to_string(n);
    try {
        fs::create_directories(dir);
        coopa::yaml::save_document(dir / (key + ".yaml"), mesh_to_node(m));
        project_.refresh();
    } catch (const std::exception& e) {
        log_error(std::string("Could not write the water mesh: ") + e.what());
        return {};
    }
    comp["mesh_path"] = Node(key);
    apply_(doc_.set_component(id, water_ci, comp, "Water grid to mesh", "water_mesh"));
    mesh_cache_.clear();
    ++mesh_cache_epoch_;
    mesh_resolve_cache_.clear();
    stats_cache_.clear();   // mesh totals may have changed
    log_info("Water grid written to meshes/" + key + ".yaml -- the WaterBody now uses it");
    return key;
}

fs::path EditorApp::active_mesh_path_(ObjectId id) {
    const Node* obj = doc_.find(id);
    std::string key = obj ? object_mesh_key_(instances_panel_->effective_(*obj)) : std::string();
    if (key.empty()) {
        const int water_ci = doc_.find_component(id, "WaterBody");
        if (water_ci >= 0) {
            key = water_grid_to_mesh_(id, water_ci);
        } else if (doc_.find_component(id, "MeshRenderer") < 0) {
            log_warn("This mode needs a mesh object");
        }
        if (key.empty()) return {};
    }
    const fs::path path = resolve_mesh_key_(key);
    if (!coopa::yaml::document_exists(path)) { log_error("Mesh file not found for '" + key + "'"); return {}; }
    if (assets_panel_->refuse_engine_asset_(path)) return {};   // toyengine's mesh: Copy to Project to edit it
    return path;
}

bool EditorApp::enter_mesh_mode_(InteractionMode mode) {
    if (playing() || mode == InteractionMode::Object) return false;
    if (active_type_ == AssetType::Mesh) {
        // The mesh asset is already the document: just switch mode.
        if (mode_ == mode) return true;
        paint_panel_->mode_end_(mode_);
        mode_ = mode;
        paint_panel_->mode_begin_(mode_);
        return true;
    }
    if (asset_view_()) return false;
    const ObjectId id = edit_object_ ? edit_object_ : doc_.primary();
    if (!id) return false;
    if (edit_object_ == id) {
        if (mode_ == mode) return true;
        paint_panel_->mode_end_(mode_);
        mode_ = mode;
        paint_panel_->mode_begin_(mode_);
        return true;
    }
    if (edit_object_) exit_mesh_mode_();
    const fs::path path = active_mesh_path_(id);
    if (path.empty()) return false;
    if (mesh_.path != path || !mesh_.open()) {
        try { switch_mesh_doc_(path); } catch (const std::exception& e) { log_error(e.what()); return false; }
    }
    mesh_.scene_owned = true;
    edit_object_ = id;
    mode_ = mode;
    scene_uploaded_revision_ = 0;
    if (isolate_in_edit_) isolate_(id);
    paint_panel_->mode_begin_(mode_);
    static const char* kModeNames[] = {"Object", "Edit",     "Sculpt", "Vertex Paint", "Weight Paint",
                                       "Pose",   "Pen Mode", "Rig Edit", "Cloth Paint"};
    log_info(std::string(kModeNames[static_cast<int>(mode)]) + " mode: " + project_.relative(path) +
             " (Tab to leave, Ctrl+S saves it)");
    return true;
}

void EditorApp::exit_mesh_mode_() {
    if (active_type_ == AssetType::Mesh && !edit_object_) {
        if (modal_.active()) { apply_modal_(modal_.kind(), ModalTransform::Result{}); modal_.cancel(); mesh_.undo.end_merge(); }
        paint_panel_->mode_end_(mode_);
        loopcut_.active = false;
        mode_ = InteractionMode::Object;
        return;
    }
    if (!edit_object_) return;
    if (modal_.active()) { apply_modal_(modal_.kind(), ModalTransform::Result{}); modal_.cancel(); mesh_.undo.end_merge(); }
    paint_panel_->mode_end_(mode_);
    loopcut_.active = false;
    unisolate_();
    edit_object_ = 0;
    mode_ = InteractionMode::Object;
    tool_settings_restore_();
    // A mesh edited from a scene object is saved on the way out (as Blender's Edit Mode
    // commits to the object): the scene, its colliders and a Play all see the file.
    if (mesh_.scene_owned && mesh_.dirty()) save_mesh();
}

bool EditorApp::isolate_candidate_(const Node& obj) {
    if (!obj.contains("components")) return false;
    bool renders = false, lights = false;
    for (const auto& c : obj.at("components").as_seq()) {
        const std::string t = component_type(c);
        if (t == "MeshRenderer" || t == "SkinnedMeshRenderer" || t == "Terrain" || t == "TileTerrain" || t == "HeightmapTerrain" ||
            t == "SdfRenderer" || t == "Cloth") renders = true;
        if (t.find("Light") != std::string::npos || t == "ReflectionProbe" || t == "GiProbeVolume" || t == "Volume") lights = true;
    }
    return renders && !lights;
}

void EditorApp::isolate_(ObjectId keep) {
    isolated_.clear();
    for (const auto& [id, live] : sync_.live_objects()) {
        if (id == keep || !live || hidden_.count(id)) continue;
        const Node* n = doc_.find(id);
        if (n && isolate_candidate_(*n)) isolated_.insert(id);
    }
    apply_hidden_();
    pre_isolate_pose_ = {camera_.focus, camera_.yaw_deg, camera_.pitch_deg, camera_.distance, camera_.ortho, true};
    if (!mesh_.mesh.positions.empty()) {
        glm::vec3 lo, hi;
        mesh_.mesh.bounds(lo, hi);
        const glm::mat4 w = mesh_world_();
        glm::vec3 wlo(1e30f), whi(-1e30f);
        for (int i = 0; i < 8; ++i) {
            const glm::vec3 c((i & 1) ? hi.x : lo.x, (i & 2) ? hi.y : lo.y, (i & 4) ? hi.z : lo.z);
            const glm::vec3 p = glm::vec3(w * glm::vec4(c, 1.0f));
            wlo = glm::min(wlo, p);
            whi = glm::max(whi, p);
        }
        camera_.frame(wlo, whi);
    }
}

void EditorApp::unisolate_() {
    for (ObjectId id : isolated_) {
        if (hidden_.count(id)) continue;
        if (auto* live = sync_.live(id)) {
            const Node* n = doc_.find(id);
            live->set_active(n ? get_bool(*n, "active", true) : true);
        }
    }
    const bool had = !isolated_.empty() || pre_isolate_pose_.valid;
    isolated_.clear();
    if (had && pre_isolate_pose_.valid) {
        camera_.focus = pre_isolate_pose_.focus;
        camera_.yaw_deg = pre_isolate_pose_.yaw;
        camera_.pitch_deg = pre_isolate_pose_.pitch;
        camera_.distance = pre_isolate_pose_.distance;
        camera_.ortho = pre_isolate_pose_.ortho;
        camera_.auto_ortho = false;
        camera_.apply();
    }
    pre_isolate_pose_.valid = false;
}

void EditorApp::set_isolate_in_edit(bool on) {
    isolate_in_edit_ = on;
    Node prefs = Project::load_prefs();
    prefs["isolate_edit_mode"] = Node(on);
    Project::save_prefs(prefs);
    if (!edit_object_) return;
    if (on && isolated_.empty()) isolate_(edit_object_);
    else if (!on) unisolate_();
}

bool EditorApp::set_interaction_mode(InteractionMode m) {
    // The Pen owns viewport clicks while it runs, so EVERY route out of it has to close it --
    // the mode menu, Tab, and anything else that switches mode. Leaving it open behind another
    // mode means clicks keep drawing curve points with nothing on screen saying why.
    if (m != InteractionMode::Pen && curve_pen_panel_->in_pen_mode_()) curve_pen_panel_->end_pen_();
    // Edit on a rigged object means its SKELETON, the way Edit on a mesh means its vertices --
    // so there is no separate "Rig Edit" entry to pick. Tab cycles on to the mesh when the
    // object has one too (toggle_edit_mode_).
    if (m == InteractionMode::Edit && rig_edit_target_of_(doc_.primary())) m = InteractionMode::RigEdit;
    // Leave BOTH of the non-document modes before entering any other one: each early-returns, so
    // falling into one without exiting the other strands its object (and its unsaved document).
    if (m != InteractionMode::RigEdit) exit_rig_edit_mode_();
    if (m != InteractionMode::Pose) exit_pose_mode_();
    if (m == InteractionMode::Pose) return enter_pose_mode_(pose_target_of_(doc_.primary()));
    if (m == InteractionMode::RigEdit) return enter_rig_edit_mode_(doc_.primary());
    if (m == InteractionMode::Object) { exit_mesh_mode_(); return true; }
    return enter_mesh_mode_(m);
}

bool EditorApp::enter_pose_mode_(ObjectId rig) {
    if (!rig || playing()) return false;
    if (pose_rig_ == rig) return true;
    exit_mesh_mode_();
    pose_rig_ = rig;
    anim_rig_ = rig;
    pose_undo_steps_.clear();
    pose_redo_steps_.clear();
    pose_modal_pending_ = false;
    pose_bones_selected_.clear();
    bone_drag_starts_.clear();
    bone_modal_.cancel();
    rig_pose_clip_ = BoneClipDocument{};
    // The pose starts where the clip leaves it at the playhead; with no clip, at rest. For a
    // toy::rig::Rig, this is a no-op (rig_objects_() walks the document by ancestry, not by
    // Animator, but there is nothing for it to restore without an Animator's own stored tracks)
    // -- the pose already showing is whatever its SkeletalAnimator/IK last wrote, which is
    // exactly the rig's own equivalent of "the clip's pose at the playhead".
    timeline_panel_->anim_restore_rest_pose_();
    anim_posed_ = true;
    anim_pose_time_ = -1.0f;
    log_info("Pose Mode: " + timeline_panel_->anim_name_of_(rig, "rig"));
    return true;
}

void EditorApp::exit_pose_mode_() {
    if (!pose_rig_) return;
    pose_rig_ = 0;
    pose_undo_steps_.clear();
    pose_redo_steps_.clear();
    pose_modal_pending_ = false;
    pose_bones_selected_.clear();
    bone_drag_starts_.clear();
    bone_modal_.cancel();
    rig_pose_clip_ = BoneClipDocument{};
    timeline_panel_->anim_restore_rest_pose_();
    anim_posed_ = false;
    anim_pose_time_ = -1.0f;
}

toy::rig::Rig* EditorApp::pose_rig_component_() const {
    if (!pose_rig_) return nullptr;
    auto* live = sync_.live(pose_rig_);
    return live ? live->get_component<toy::rig::Rig>() : nullptr;
}

ObjectId EditorApp::pose_target_of_(ObjectId id) const {
    if (const ObjectId anim = timeline_panel_->rig_of_(id)) return anim;
    for (auto* o = sync_.live(id); o; o = o->parent()) {
        if (o->get_component<toy::rig::Rig>()) return sync_.id_of_live(o);
    }
    return 0;
}

ObjectId EditorApp::rig_edit_target_of_(ObjectId id) const {
    if (!id) return 0;
    // The DOCUMENT first, for `id` itself: a Rig component added this frame (create_armature()'s
    // first save) is not in the live scene until the next rebuild, and "can I edit this rig"
    // must not depend on that timing.
    if (doc_.find_component(id, "Rig") >= 0) return id;
    // Then the live object, which is where a Rig INHERITED from a prefab instance shows up.
    //
    // Deliberately NOT the ancestors. Edit Mode edits the object you SELECTED, so a skinned mesh
    // parented under a character Tabs into its own mesh, exactly as in Blender -- resolving
    // upward here made every mesh part of a rigged character uneditable, because Edit routed it
    // to the skeleton instead (object_assets/an_object_assets_meshes_pick_and_enter_edit_mode
    // caught it). Pose Mode is the one that resolves upward (pose_target_of_), because posing a
    // part does mean posing the character it belongs to.
    auto* o = sync_.live(id);
    return (o && o->get_component<toy::rig::Rig>()) ? id : 0;
}

void EditorApp::push_mesh_to_scene_() {
    if (sculpt_active_ || paint_active_) return;   // Sculpt / paint modes show their own dynamic mesh
    if (!mesh_.open() || mesh_.path.empty() || scene_uploaded_revision_ == mesh_.geometry_revision) return;
    if (!mesh_.dirty() && !edit_object_ && !force_scene_push_) return;
    force_scene_push_ = false;
    scene_uploaded_revision_ = mesh_.geometry_revision;
    std::shared_ptr<coopa::gfx::engine::data::Mesh> payload;
    try {
        auto cpu = coopa::gfx::engine::data::Mesh::build_cpu(mesh_to_node(mesh_.mesh));
        payload = std::make_shared<coopa::gfx::engine::data::Mesh>(
            coopa::gfx::engine::data::Mesh::from_cpu(engine_.device(), engine_.allocator(), std::move(cpu)));
    } catch (const std::exception& e) {
        log_error(std::string("Mesh upload failed: ") + e.what());
        return;
    }
    auto handle = engine_.assets().create<coopa::gfx::engine::data::Mesh>("editor/edit_mesh", payload);
    // Triangle soup of the edited mesh for water bodies, built only if one uses this file.
    std::vector<glm::vec3> water_pos;
    std::vector<glm::vec2> water_uv;
    std::vector<uint32_t>  water_idx;
    for (const auto& [id, live] : sync_.live_objects()) {
        const Node* obj = doc_.find(id);
        if (!obj || !live) continue;
        const std::string key = object_mesh_key_(instances_panel_->effective_(*obj));
        if (key.empty() || resolve_mesh_key_(key) != mesh_.path) continue;
        bool via_renderer = false;
        const Node& eff = instances_panel_->effective_(*obj);
        if (eff.contains("components")) {
            for (const auto& c : eff.at("components").as_seq()) {
                if (component_type(c) == "MeshRenderer" && !get_string(c, "mesh_path").empty()) via_renderer = true;
            }
        }
        if (via_renderer) {
            if (auto* mr = live->get_component<coopa::gfx::engine::components::MeshRenderer>()) mr->set_mesh(handle);
            continue;
        }
        // A skinned mesh: hand its SkinnedMeshRenderer the edited bind pose; it rebuilds and keeps
        // deforming it with the rig (bound against the rest pose it captured at start).
        if (auto* smr = live->get_component<toy::scene::SkinnedMeshRenderer>()) {
            try {
                auto src = std::make_shared<coopa::gfx::engine::data::SkinnedMeshSource>(
                    coopa::gfx::engine::data::SkinnedMeshSource::from_node(Node::deserialize(coopa::yaml::emit(mesh_to_node(mesh_.mesh)))));
                smr->set_source(engine_.assets().create<coopa::gfx::engine::data::SkinnedMeshSource>(
                    "editor/edit_skin@" + std::to_string(id), src));
                smr->rebuild();
            } catch (const std::exception& e) {
                log_error(std::string("Skinned mesh update failed: ") + e.what());
            }
            continue;
        }
        // A water body: its MeshRenderer shows WaterSystem's bake, not the raw mesh. Hand the
        // edited geometry to the WaterBody instead; WaterSystem re-bakes it (it runs in edit
        // mode) with waves, foam and flow intact.
        auto* water = live->get_component<toy::water::WaterBody>();
        if (!water) continue;
        if (water_idx.empty()) {
            for (const auto& f : mesh_.mesh.faces) {
                for (size_t k = 1; k + 1 < f.corners.size(); ++k) {
                    for (const Corner* c : {&f.corners[0], &f.corners[k], &f.corners[k + 1]}) {
                        water_idx.push_back(static_cast<uint32_t>(water_pos.size()));
                        water_pos.push_back(mesh_.mesh.positions[c->v]);
                        water_uv.push_back(c->uv);
                    }
                }
            }
        }
        if (!water_idx.empty()) water->set_geometry(water_pos, water_uv, water_idx);
    }
    mesh_cache_.clear();
    ++mesh_cache_epoch_;
    mesh_resolve_cache_.clear();
    stats_cache_.clear();   // mesh totals may have changed
}

glm::mat3 EditorApp::orientation_basis_(bool mesh_edit, Orientation o) {
    if (o == Orientation::Global) return glm::mat3(1.0f);
    auto axes = [](const glm::mat4& w) {
        return glm::mat3(glm::normalize(glm::vec3(w[0])), glm::normalize(glm::vec3(w[1])), glm::normalize(glm::vec3(w[2])));
    };
    if (mesh_edit) {
        const glm::mat4 w = mesh_world_();
        if (o == Orientation::Normal) {
            const glm::mat3 nb = normal_basis(mesh_.mesh, mesh_.selection);
            const glm::vec3 z = glm::normalize(glm::inverse(glm::transpose(glm::mat3(w))) * nb[2]);
            glm::vec3 x = glm::mat3(w) * nb[0];
            x -= z * glm::dot(x, z);
            x = glm::length(x) > 1e-9f ? glm::normalize(x) : (std::abs(z.x) < 0.9f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0));
            return glm::mat3(x, glm::cross(z, x), z);
        }
        return axes(w);
    }
    if (auto* live = sync_.live(doc_.primary()); live && live->get_transform()) return axes(live->get_transform()->transform().get_world_matrix());
    return glm::mat3(1.0f);
}

bool EditorApp::gizmo_target_(bool mesh_edit, glm::vec3& pivot, glm::mat3& basis) {
    basis = orientation_basis_(mesh_edit, orient_);
    if (mesh_edit) {
        if (mesh_.selection.affected_vertices(mesh_.mesh).empty()) return false;
        const glm::mat4 w = mesh_world_();
        pivot = glm::vec3(w * glm::vec4(selection_center(mesh_.mesh, mesh_.selection), 1.0f));
        return true;
    }
    if (doc_.selection().empty()) return false;
    glm::vec3 sum(0.0f);
    int n = 0;
    for (ObjectId id : doc_.selection()) {
        auto* live = sync_.live(id);
        if (!live || !live->get_transform()) continue;
        const glm::mat4 w = live->get_transform()->transform().get_world_matrix();
        sum += glm::vec3(w[3]);
        ++n;
    }
    if (n == 0) return false;
    pivot = sum / static_cast<float>(n);
    return true;
}

const Node* EditorApp::inherited_transform_key_(ObjectId id, const char* key) const {
    // Up the parent chain, so setting a rig's root dresses every bone under it.
    for (ObjectId at = id; at;) {
        const Node* obj = doc_.find(at);
        const int ci = doc_.find_component(at, "Transform");
        if (obj && ci >= 0) {
            const Node& t = obj->at("components").as_seq()[static_cast<size_t>(ci)];
            if (t.contains(key)) return &t.at(key);
        }
        const auto parent = doc_.parent_of(at);
        at = parent.value_or(0);
    }
    return nullptr;
}

OriginStyle EditorApp::origin_style_for_(ObjectId id) const {
    const Node* n = inherited_transform_key_(id, "origin_style");
    if (n && n->is_string()) {
        const std::string v = n->get_value<std::string>();
        if (v == "Orb") return OriginStyle::Orb;
        if (v == "Axes") return OriginStyle::Axes;
    }
    return default_origin_style();   // Preferences > Viewport
}

float EditorApp::origin_size_for_(ObjectId id) const {
    const Node* n = inherited_transform_key_(id, "origin_size");
    const float v = n ? as_float(*n, 0.0f) : 0.0f;
    return v > 1e-4f ? std::min(v, 0.5f) : origin_size_;   // Preferences > Viewport
}

void EditorApp::set_selection_transform_key_(const char* key, const Node* value, const std::string& label) {
    const std::vector<ObjectId> targets = doc_.selection();
    if (targets.empty()) return;
    // One merge key across the whole selection, so setting a dozen bones is one undo step.
    for (ObjectId id : targets) {
        Node* obj = doc_.find(id);
        const int ci = doc_.find_component(id, "Transform");
        if (!obj || ci < 0) continue;
        Node comp = obj->at("components").as_seq()[static_cast<size_t>(ci)];
        if (value) comp[key] = *value;
        else if (comp.contains(key)) comp.as_map().erase(key);
        else continue;
        apply_(doc_.set_component(id, ci, std::move(comp), label, std::string("origin_glyph_") + key));
    }
    doc_.end_merge();
}

void EditorApp::set_selection_origin_style(std::optional<OriginStyle> style) {
    if (!style) { set_selection_transform_key_("origin_style", nullptr, "Origin Style"); return; }
    static const char* kNames[] = {"Axes", "Orb"};
    const Node v = Node(std::string(kNames[static_cast<int>(*style)]));   // parens: braces build a sequence
    set_selection_transform_key_("origin_style", &v, "Origin Style");
}

void EditorApp::set_selection_origin_size(float metres) {
    if (metres <= 1e-4f) { set_selection_transform_key_("origin_size", nullptr, "Origin Size"); return; }
    const Node v = make_float(std::min(metres, 0.5f));
    set_selection_transform_key_("origin_size", &v, "Origin Size");
}

std::vector<glm::vec3> EditorApp::bone_tails_(ObjectId id, float fallback_length) {
    std::vector<glm::vec3> out;
    const auto* live = sync_.live(id);
    if (!live || !live->get_transform()) return out;
    const coopa::util::Transform& t = live->get_transform()->transform();
    const glm::mat4 w = t.get_world_matrix();
    const glm::vec3 head(w[3]);

    std::vector<glm::vec3> joints;
    for (const auto& child : live->children()) {
        if (!child || !child->get_transform()) continue;
        const ObjectId cid = sync_.id_of_live(child.get());
        if (!cid || !is_joint_object_(cid)) continue;   // a prop or a light is not a joint
        const glm::vec3 p(child->get_transform()->transform().get_world_matrix()[3]);
        if (glm::distance(p, head) > 1e-4f) joints.push_back(p);
    }
    if (!joints.empty()) return joints;   // the rig itself: one bone to every child joint
    // A leaf: carry on the way the parent points, for half that span, so a chain ends in a
    // bone instead of stopping short.
    glm::vec3 dir(0.0f, 1.0f, 0.0f);
    float len = fallback_length;
    if (const coopa::util::Transform* parent = t.parent()) {
        const glm::vec3 pp(parent->get_world_matrix()[3]);
        const float d = glm::distance(pp, head);
        if (d > 1e-4f) { dir = glm::normalize(head - pp); len = d * 0.5f; }
    }
    out.push_back(head + dir * len);
    return out;
}

bool EditorApp::is_joint_object_(ObjectId id) {
    const Node* node = doc_.find(id);
    if (!node) return false;
    // The same test the glyph loop uses to decide an object draws an origin at all.
    if (!object_mesh_key_(instances_panel_->effective_(*node)).empty() && mesh_for_object_(*node)) return false;
    const Node& eff = instances_panel_->effective_(*node);
    if (!eff.contains("components") || !eff.at("components").is_sequence()) return true;
    for (const auto& c : eff.at("components").as_seq()) {
        const std::string t = component_type(c);
        if (t == "Camera" || t == "DirectionalLight" || t == "PointLight" || t == "SpotLight") return false;
    }
    return true;
}

float EditorApp::proportional_radius_px_(const ViewProj& vp, const glm::vec3& at) const {
    const glm::vec3 right = glm::normalize(glm::vec3(glm::inverse(vp.view)[0]));
    const auto a = vp.project(at), b = vp.project(at + right * proportional_.radius);
    return a && b ? glm::length(*b - *a) : 0.0f;
}

void EditorApp::update_proportional_() {
    const std::set<uint32_t> sel = mesh_.selection.affected_vertices(mesh_drag_base_);
    const glm::mat4 w = mesh_world_();
    prop_pivot_ = glm::vec3(w * glm::vec4(selection_center(mesh_drag_base_, mesh_.selection), 1.0f));
    prop_weights_.clear();
    prop_radius_px_ = 0.0f;
    if (proportional_.enabled) {
        const auto vp = view_proj_();
        std::function<std::optional<glm::vec2>(const glm::vec3&)> project;
        if (vp) {
            prop_radius_px_ = proportional_radius_px_(*vp, prop_pivot_);
            project = [v = *vp](const glm::vec3& p) { return v.project(p); };
        }
        prop_weights_ = proportional_weights(mesh_drag_base_, sel, proportional_, w, project, prop_radius_px_);
    }
    std::set<uint32_t> moved = sel;
    for (const auto& [v, wt] : prop_weights_) moved.insert(v);
    // Symmetry: who mirrors whom, from the positions before anything moves.
    mirror_map_ = build_mirror_map(mesh_drag_base_, moved, edit_symmetry_, w);
}

void EditorApp::begin_transform_(bool mesh_edit) {
    if (mesh_edit) {
        mesh_drag_base_ = mesh_.mesh;
        update_proportional_();
        return;
    }
    drag_starts_.clear();
    for (ObjectId id : doc_.selection()) {
        DragStart s;
        timeline_panel_->get_object_transform_(id, s.pos, s.rot, s.scl);
        auto* live = sync_.live(id);
        if (live && live->parent() && live->parent()->get_transform()) {
            s.parent_world = live->parent()->get_transform()->transform().get_world_matrix();
        }
        s.world_pos = glm::vec3(s.parent_world * glm::vec4(s.pos, 1.0f));
        drag_starts_[id] = s;
    }
}

void EditorApp::apply_transform_(bool mesh_edit, int kind, const glm::vec3& translate, const glm::vec3& rot_axis, float rot_deg,
                      const glm::vec3& scale, const glm::mat3& scale_basis) {
    if (mesh_edit) {
        const glm::mat4 w = mesh_world_();
        const glm::vec3 pivot = glm::vec3(w * glm::vec4(selection_center(mesh_drag_base_, mesh_.selection), 1.0f));
        const glm::mat4 xf_world = delta_matrix(kind == 0 ? translate : glm::vec3(0.0f), rot_axis, kind == 1 ? rot_deg : 0.0f,
                                                kind == 2 ? scale : glm::vec3(1.0f), pivot, scale_basis);
        const glm::mat4 local = glm::inverse(w) * xf_world * w;
        const glm::mat4 inv_w = glm::inverse(w);
        const EditMesh base = mesh_drag_base_;
        mesh_.edit(kind == 0 ? "Move" : kind == 1 ? "Rotate" : "Scale", [&](EditMesh& mm, MeshSelection& sel) {
            mm = base;
            transform_selection(mm, sel, local);
            // Proportional editing: the same transform, every part scaled by the weight.
            for (const auto& [v, wt] : prop_weights_) {
                const glm::mat4 xw = delta_matrix(kind == 0 ? translate * wt : glm::vec3(0.0f), rot_axis, kind == 1 ? rot_deg * wt : 0.0f,
                                                  kind == 2 ? glm::vec3(1.0f) + (scale - glm::vec3(1.0f)) * wt : glm::vec3(1.0f),
                                                  pivot, scale_basis);
                mm.positions[v] = glm::vec3(inv_w * xw * w * glm::vec4(base.positions[v], 1.0f));
            }
            apply_mirror_map(mm, mirror_map_);
        }, "transform");
        return;
    }
    if (playing()) return;
    glm::vec3 pivot(0.0f);
    for (const auto& [id, s] : drag_starts_) pivot += s.world_pos;
    if (!drag_starts_.empty()) pivot /= static_cast<float>(drag_starts_.size());
    const bool multi = drag_starts_.size() > 1;
    for (const auto& [id, s] : drag_starts_) {
        const glm::mat4 inv_parent = glm::inverse(s.parent_world);
        glm::vec3 pos = s.pos, rot = s.rot, scl = s.scl;
        if (kind == 0) {
            pos = glm::vec3(inv_parent * glm::vec4(s.world_pos + translate, 1.0f));
        } else if (kind == 1) {
            const glm::mat4 R = glm::rotate(glm::mat4(1.0f), glm::radians(rot_deg), glm::normalize(rot_axis));
            const glm::mat3 pr(s.parent_world);
            const glm::mat4 parent_rot(glm::mat3(glm::normalize(pr[0]), glm::normalize(pr[1]), glm::normalize(pr[2])));
            rot = matrix_to_euler(glm::inverse(parent_rot) * R * parent_rot * euler_to_matrix(s.rot));
            if (multi) pos = glm::vec3(inv_parent * glm::vec4(pivot + glm::vec3(R * glm::vec4(s.world_pos - pivot, 0.0f)), 1.0f));
        } else {
            scl = s.scl * scale;
            if (multi) pos = glm::vec3(inv_parent * glm::vec4(pivot + (s.world_pos - pivot) * scale, 1.0f));
        }
        timeline_panel_->set_object_transform_(id, pos, rot, scl, kind == 0 ? "Move" : kind == 1 ? "Rotate" : "Scale", "transform");
    }
}

void EditorApp::box_select_(bool mesh_edit, glm::vec2 a, glm::vec2 b, bool additive, bool subtract) {
    auto vp = view_proj_();
    if (!vp) return;
    const imm::Box r{std::min(a.x, b.x), std::min(a.y, b.y), std::abs(b.x - a.x), std::abs(b.y - a.y)};
    auto inside = [&](const glm::vec3& p) { auto q = vp->project(p); return q && r.contains(*q); };
    if (mesh_edit) {
        auto& mm = mesh_.mesh;
        auto& sel = mesh_.selection;
        const glm::mat4 w = mesh_world_();
        auto wp = [&](const glm::vec3& p) { return glm::vec3(w * glm::vec4(p, 1.0f)); };
        if (!additive && !subtract) { sel.verts.clear(); sel.edges.clear(); sel.faces.clear(); }
        auto apply = [&](auto& set, const auto& v) { if (subtract) set.erase(v); else set.insert(v); };
        // As in Blender: only what is in view, unless X-Ray (or Wireframe) sees through.
        const EditVisibility& vis = mesh_tools_panel_->edit_visibility_(*vp);
        if (sel.mode == SelectMode::Vertex) {
            for (uint32_t v = 0; v < mm.positions.size(); ++v) if (vis.verts[v] && inside(wp(mm.positions[v]))) apply(sel.verts, v);
        } else if (sel.mode == SelectMode::Edge) {
            for (const auto& e : mm.edges()) {
                auto it = vis.edges.find(e);
                if (it != vis.edges.end() && it->second && inside(wp((mm.positions[e.first] + mm.positions[e.second]) * 0.5f))) apply(sel.edges, e);
            }
        } else {
            for (uint32_t f = 0; f < mm.faces.size(); ++f) if (vis.faces[f] && inside(wp(mm.face_center(f)))) apply(sel.faces, f);
        }
        return;
    }
    if (!additive && !subtract) doc_.clear_selection();
    std::set<ObjectId> hits;
    for (const auto& [lid, live] : sync_.live_objects()) {
        if (!live || !live->get_transform() || hidden_.count(lid)) continue;
        if (!inside(glm::vec3(live->get_transform()->transform().get_world_matrix()[3]))) continue;
        hits.insert(instances_panel_->box_target_(lid));   // a part of an instance selects the instance
    }
    for (ObjectId id : hits) {
        if (subtract) { if (doc_.is_selected(id)) doc_.select(id, true); }
        else if (!doc_.is_selected(id)) doc_.select(id, true);
    }
}

void EditorApp::draw_viewport_overlay_(imm::Context& ctx, bool mesh_edit) {
    auto vp = view_proj_();
    if (!vp) return;
    ctx.push_clip(vp->rect);   // the scene image, not the letterbox bars around it
    draw_viewport_overlay_body_(ctx, mesh_edit, *vp);
    if (anim_record_ && anim_posed_) {
        // Recording (the Timeline's red dot): Blender's red frame -- moves become keys.
        const imm::Box r = vp->rect;
        ctx.outline({r.x + 1, r.y + 1, r.w - 2, r.h - 2}, glm::vec4(0.9f, 0.18f, 0.18f, 0.9f), 3.0f);
        viewport_chrome_panel_->shadow_text_(ctx, glm::vec2(r.x + 10, r.bottom() - 24), "Recording: moves become keys at frame " +
                     std::to_string(static_cast<int>(std::round(anim_time_ * timeline_panel_->kAnimFps))), glm::vec4(1.0f, 0.45f, 0.45f, 1));
    }
    ctx.pop_clip();
}

void EditorApp::draw_viewport_overlay_body_(imm::Context& ctx, bool mesh_edit, const ViewProj& vp_ref) {
    const ViewProj* vp = &vp_ref;
    selection_outlines_drawn_ = 0;
    scene_curves_drawn_ = 0;
    baked_outlines_drawn_ = 0;
    grid_wanted_ = show_overlays_ && show_grid_ && !(playing() && !mesh_edit) &&
                   active_type_ != AssetType::Material && active_type_ != AssetType::Texture;
    const glm::vec4 accent = ctx.style.object_selected;
    const glm::vec4 active_col = ctx.style.object_active;
    auto draw_mesh_edges = [&](const EditMesh& mm, const std::vector<Edge>& edges, const glm::mat4& world, glm::vec4 col, float t) {
        size_t drawn = 0;
        for (const auto& e : edges) {
            if (++drawn > 30000) break;
            auto a = vp->project(glm::vec3(world * glm::vec4(mm.positions[e.first], 1.0f)));
            auto b = vp->project(glm::vec3(world * glm::vec4(mm.positions[e.second], 1.0f)));
            if (a && b) ctx.line(*a, *b, col, t);
        }
    };
    if (curve_pen_panel_->in_pen_mode_()) {
        // The overlay toggles hide every other object's curve; the one being edited stays, since
        // draw_pen_overlay_ is the tool itself.
        if (show_gizmo_ && show_overlays_) scene_curves_drawn_ += curve_pen_panel_->draw_scene_curves_(ctx, *vp);
        curve_pen_panel_->draw_pen_overlay_(ctx, *vp);
    } else if (paint_panel_->in_brush_mode_()) {
        // No selection outline or wire while sculpting or painting, as in Blender.
        if (terrain_panel_->in_terrain_mode_()) terrain_panel_->draw_terrain_overlay_(ctx, *vp);
        else if (instance_paint_panel_->in_instance_mode_()) instance_paint_panel_->draw_instance_overlay_(ctx, *vp);
        else if (tile_mode_panel_->in_tile_mode_()) tile_mode_panel_->draw_tile_overlay_(ctx, *vp);
        else if (in_sculpt_mode_()) sculpt_panel_->draw_sculpt_overlay_(ctx, *vp);
        else {
            // Weight Paint: the skeleton the mesh follows, with the bone whose group is being
            // painted picked out -- the bones are what Ctrl+Shift+click chooses between.
            if (mode_ == InteractionMode::WeightPaint && show_bones_ && edit_object_) {
                toy::rig::Rig* rig = nullptr;
                for (auto* o = sync_.live(edit_object_); o && !rig; o = o->parent()) rig = o->get_component<toy::rig::Rig>();
                if (rig && rig->is_loaded()) {
                    const int active = active_group_ < mesh_.mesh.groups.size() ? rig->find_bone(mesh_.mesh.groups[active_group_]) : -1;
                    viewport_chrome_panel_->draw_rig_bones_(ctx, *vp, *rig, imm::with_alpha(ctx.style.text, 0.55f), ctx.style.object_active,
                                                            /*pose_selection=*/false, active);
                }
            }
            paint_panel_->draw_paint_overlay_(ctx, *vp);
        }
    } else if (asset_view_() && !mesh_edit) {
        // Asset previews (mesh in Object Mode, material lookdev, texture): no scene overlays.
    } else if (playing() && !mesh_edit) {
        // Play mode shows the game: no selection outlines, origins, glyphs or wires (like the
        // grid and the gizmo). The selection is kept and reappears on Stop. (They would also
        // be wrong: they follow the edit scene's objects, not the running game's.)
    } else if (!mesh_edit) {
        // Wireframe shading: every mesh object's edges. (Not X-Ray: as in Blender, it makes
        // surfaces translucent and draws no wires -- they read as outlines on everything.)
        if (shading_ == Shading::Wireframe) {
            for (const auto& [id, live] : sync_.live_objects()) {
                const Node* node = doc_.find(id);
                if (!node || !live || !live->active() || !live->get_transform() || doc_.is_selected(id)) continue;
                if (const CachedMesh* cm = mesh_for_object_(*node)) {
                    draw_mesh_edges(cm->mesh, cm->edges, live->get_transform()->transform().get_world_matrix(),
                                    et_.viewport.object_wire, 1.0f);
                }
            }
        }
        // Non-mesh objects: Blender's glyphs (camera frustum, light symbols) and, for the rest,
        // the object's origin -- each under its own overlay toggle.
        if (show_overlays_ && (show_glyphs_ || show_origins_ || in_pose_mode_())) {
            for (const auto& [id, live] : sync_.live_objects()) {
                const Node* node = doc_.find(id);
                if (!node || !live || !live->active() || !live->get_transform()) continue;
                // Mesh objects draw no glyph: tell by their mesh key (pure YAML) before
                // paying for the mesh lookup, which only a key-bearing object needs.
                if (!object_mesh_key_(instances_panel_->effective_(*node)).empty() && mesh_for_object_(*node)) continue;
                glm::vec4 col(0.02f, 0.02f, 0.02f, 0.9f);
                if (shading_ == Shading::Wireframe) col = et_.viewport.wire;
                if (doc_.is_selected(id)) col = doc_.primary() == id ? active_col : accent;
                viewport_chrome_panel_->draw_object_glyph_(ctx, *vp, id, *node, live->get_transform()->transform().get_world_matrix(), col);
            }
        }
        // A toy::rig::Rig's bones: Pose mode's own display, not an overlay the user turns
        // off (same convention as the OLD-style joint bones drawn above, inside
        // draw_object_glyph_) -- drawn regardless of show_overlays_/show_glyphs_/show_origins_.
        if (toy::rig::Rig* pose_rig = pose_rig_component_()) {
            viewport_chrome_panel_->draw_rig_bones_(ctx, *vp, *pose_rig, accent, active_col);
        }
        // IK targets and poles: named markers joined to the bones they steer, so the empties
        // that drive a limb can be found and told apart without opening the Hierarchy.
        if (show_overlays_ && show_bones_ && !playing()) {
            doc_.for_each_object([&](const Node& n, int) {
                auto* live = sync_.live(SceneDocument::id_of(n));
                if (!live || !live->active()) return;
                for (const auto& comp : live->components()) {
                    std::string end_bone, mid_bone, target_name, pole_name;
                    toy::rig::Rig* rig = nullptr;
                    if (auto* two = dynamic_cast<toy::rig::TwoBoneIK*>(comp.get())) {
                        end_bone = two->end; mid_bone = two->lower; target_name = two->target; pole_name = two->pole; rig = two->rig();
                    } else if (auto* chain = dynamic_cast<toy::rig::ChainIK*>(comp.get())) {
                        end_bone = chain->tip; target_name = chain->target; rig = chain->rig();
                    } else {
                        continue;
                    }
                    if (!rig || !rig->is_loaded()) continue;
                    auto marker = [&](const std::string& object_name, const std::string& bone, const glm::vec4& col, bool diamond) {
                        if (object_name.empty()) return;
                        auto* obj = live->find_descendant(object_name);
                        const int bi = rig->find_bone(bone);
                        if (!obj || !obj->get_transform()) return;
                        const glm::vec3 at(obj->get_transform()->get_world_matrix()[3]);
                        const auto p = vp->project(at);
                        if (!p) return;
                        if (bi >= 0) {
                            if (const auto b = vp->project(glm::vec3(rig->world_matrix(static_cast<std::size_t>(bi))[3]))) {
                                ctx.line(*b, *p, imm::with_alpha(col, 0.6f), 1.0f);
                            }
                        }
                        if (diamond) {
                            const float r = 6.0f;
                            const glm::vec2 q[4] = {{p->x, p->y - r}, {p->x + r, p->y}, {p->x, p->y + r}, {p->x - r, p->y}};
                            for (int k = 0; k < 4; ++k) ctx.line(q[k], q[(k + 1) % 4], col, 1.6f);
                        } else {
                            ctx.ring(*p, 5.0f, 1.4f, col);
                        }
                        viewport_chrome_panel_->shadow_text_(ctx, {p->x + 10.0f, p->y - 7.0f}, object_name, col);
                    };
                    marker(target_name, end_bone, ctx.style.object_active, true);
                    marker(pole_name, mid_bone, imm::with_alpha(ctx.style.text, 0.8f), false);
                }
            });
        }
        // The cloth preview: garments simulate outside Play, and the colliders they are held off
        // by are drawn, because a collider that does not match the body is the usual reason a
        // garment sinks into it.
        if (auto* cloth = dynamic_cast<toy::cloth::ClothMeshSystem*>(engine_.scene().find_system("ClothMesh"))) {
            const bool running = cloth_preview_ && !playing() && interaction_mode() == InteractionMode::Object;
            cloth->set_edit_preview(running);
            if (running && show_overlays_) {
                const glm::vec4 col = imm::with_alpha(et_.viewport.object_wire, 0.55f);
                auto ring = [&](const glm::vec3& c, const glm::vec3& u, const glm::vec3& v, float r) {
                    std::optional<glm::vec2> prev;
                    for (int i = 0; i <= 16; ++i) {
                        const float a = 6.2831853f * static_cast<float>(i) / 16.0f;
                        const auto p = vp->project(c + (u * std::cos(a) + v * std::sin(a)) * r);
                        if (prev && p) ctx.line(*prev, *p, col, 1.0f);
                        prev = p;
                    }
                };
                doc_.for_each_object([&](const Node& n, int) {
                    auto* live = sync_.live(SceneDocument::id_of(n));
                    auto* cc = live ? live->get_component<toy::cloth::CharacterCloth>() : nullptr;
                    if (!cc) return;
                    for (const auto& collider : cloth->bone_colliders(cc->state_key())) {
                        if (!collider.shape) continue;
                        const auto& shape = *collider.shape;
                        const glm::vec3 centre = collider.position + collider.orientation * shape.local_center;
                        const glm::quat rot = collider.orientation * shape.local_rotation;
                        if (shape.type == coopa::physx::collision::ShapeType::Capsule) {
                            glm::vec3 axis(0.0f), u(0.0f), v(0.0f);
                            axis[shape.capsule_axis % 3] = 1.0f;
                            u[(shape.capsule_axis + 1) % 3] = 1.0f;
                            v[(shape.capsule_axis + 2) % 3] = 1.0f;
                            axis = rot * axis; u = rot * u; v = rot * v;
                            const glm::vec3 a = centre - axis * shape.capsule_half_height, b = centre + axis * shape.capsule_half_height;
                            ring(a, u, v, shape.capsule_radius);
                            ring(b, u, v, shape.capsule_radius);
                            ring(a, u, axis, shape.capsule_radius);
                            ring(b, u, axis, shape.capsule_radius);
                            for (const glm::vec3& side : {u, -u, v, -v}) {
                                const auto pa = vp->project(a + side * shape.capsule_radius), pb = vp->project(b + side * shape.capsule_radius);
                                if (pa && pb) ctx.line(*pa, *pb, col, 1.0f);
                            }
                        } else if (shape.type == coopa::physx::collision::ShapeType::Sphere) {
                            const glm::vec3 x = rot * glm::vec3(1, 0, 0), y = rot * glm::vec3(0, 1, 0), z = rot * glm::vec3(0, 0, 1);
                            ring(centre, x, y, shape.radius);
                            ring(centre, x, z, shape.radius);
                            ring(centre, y, z, shape.radius);
                        }
                    }
                });
            }
        }
        // Every other rig's skeleton, at its current pose, so an armature is visible and can be
        // told apart in Object Mode. An overlay: the Bones toggle hides it.
        if (show_overlays_ && show_bones_ && !playing()) {
            doc_.for_each_object([&](const Node& n, int) {
                const ObjectId id = SceneDocument::id_of(n);
                if (id == pose_rig_ || id == rig_edit_object_) return;
                auto* live = sync_.live(id);
                auto* rig = (live && live->active()) ? live->get_component<toy::rig::Rig>() : nullptr;
                if (!rig || !rig->is_loaded()) return;
                const glm::vec4 col = doc_.is_selected(id) ? (doc_.primary() == id ? active_col : accent)
                                                           : imm::with_alpha(et_.viewport.object_wire, 0.6f);
                viewport_chrome_panel_->draw_rig_bones_(ctx, *vp, *rig, col, col, /*pose_selection=*/false);
            });
        }
        // RigEdit mode's own display: the REST skeleton being authored, straight from
        // rig_edit_.model -- same "not an overlay" convention as Pose mode's bones above.
        if (rig_edit_mode_()) {
            viewport_chrome_panel_->draw_rig_edit_bones_(ctx, *vp, rig_edit_.model, rig_edit_sel_, rig_edit_owner_world_(),
                                                         et_.viewport.object_wire, accent, active_col);
        }
        // Any Curve that is selected or asks to always show, so a path is visible without
        // entering the Pen tool to see it. A curve is an overlay, so the gizmo and overlay
        // toggles hide it with the rest of them.
        if (show_gizmo_ && show_overlays_) scene_curves_drawn_ += curve_pen_panel_->draw_scene_curves_(ctx, *vp);
        // Selection outlines (the active object brighter, as in Blender). A selected instance
        // is one thing: its inherited parts are outlined with it.
        for (ObjectId id : doc_.selection()) {
            auto* live = sync_.live(id);
            const Node* node = doc_.find(id);
            if (!live || !node || !live->get_transform() || !live->active()) continue;
            const glm::vec4 col = doc_.primary() == id ? active_col : accent;
            std::function<void(ObjectId, const Node&)> outline = [&](ObjectId oid, const Node& n) {
                auto* l = sync_.live(oid);
                if (!l || !l->get_transform() || !l->active()) return;
                if (const CachedMesh* cm = mesh_for_object_(n)) draw_mesh_edges(cm->mesh, cm->edges, l->get_transform()->transform().get_world_matrix(), col, 1.5f);
                if (!doc_.is_instance(id) || !n.contains("children")) return;
                for (const auto& c : n.at("children").as_seq()) if (c.contains(kInheritedKey)) outline(SceneDocument::id_of(c), c);
            };
            // Both the viewport's Overlays button and Properties' Gizmos switch hide the
            // selection HIGHLIGHT, not just the transform handles. An outline is what says
            // "this is what you are about to move", so it belongs to the same layer as the
            // grid and the origin dots -- Blender hides selection outlines with Overlays for
            // the same reason. Turning either off to see the model unobstructed, and still
            // having every edge of it drawn, is the toggle not doing what it says.
            if (show_gizmo_ && show_overlays_) {
                outline(id, *node);
                // Geometry a ProceduralGraph baked is a RUNTIME subtree with no document node,
                // so the recursion above never reaches it -- outline it here instead. Selecting
                // the component means selecting everything it made.
                if (live->get_component<toy::procgraph::ProceduralGraph>() != nullptr) {
                    std::size_t budget = 4000;
                    for (const auto& child : live->children()) {
                        const auto* marker = child->get_component<toy::scene::RuntimeObject>();
                        if (marker == nullptr || marker->owner_system != "ProceduralGraph") continue;
                        draw_baked_outline_(ctx, *vp, *child, col, budget);
                    }
                }
                ++selection_outlines_drawn_;
            }
            // Origin dot.
            if (show_overlays_ && show_origins_) {
                if (auto o = vp->project(glm::vec3(live->get_transform()->transform().get_world_matrix()[3]))) {
                    ctx.circle(*o, 3.0f, et_.viewport.origin_outline);
                    ctx.circle(*o, 2.0f, doc_.primary() == id ? active_col : accent);
                }
            }
        }
    } else if (mesh_.open()) {
        const EditMesh& mm = mesh_.mesh;
        const auto& sel = mesh_.selection;
        const glm::mat4 w = mesh_world_();
        auto wp = [&](const glm::vec3& p) { return glm::vec3(w * glm::vec4(p, 1.0f)); };
        // Only what the camera can see (Solid shading), as in Blender; X-ray shows all, what
        // is behind the surface dimmed (EditVisibility::kBehind) so the depth still reads.
        const EditVisibility& vis = mesh_tools_panel_->edit_visibility_(*vp);
        auto dim = [&](char state, glm::vec4 c) { return state == EditVisibility::kBehind ? imm::with_alpha(c, c.a * 0.4f) : c; };
        std::vector<Edge> front, behind;
        front.reserve(vis.edges.size());
        for (const auto& [e, state] : vis.edges) {
            if (state == EditVisibility::kBehind) behind.push_back(e);
            else if (state) front.push_back(e);
        }
        draw_mesh_edges(mm, behind, w, dim(EditVisibility::kBehind, et_.viewport.edit_wire), 1.0f);
        draw_mesh_edges(mm, front, w, et_.viewport.edit_wire, 1.0f);
        auto edge_state = [&](uint32_t x, uint32_t y) -> char {
            auto it = vis.edges.find(make_edge(x, y));
            return it != vis.edges.end() ? it->second : 0;
        };
        auto edge_shown = [&](uint32_t x, uint32_t y) { return edge_state(x, y) != 0; };
        if (sel.mode == SelectMode::Face) {
            for (uint32_t f : sel.faces) {
                if (f >= mm.faces.size()) continue;
                const auto& c = mm.faces[f].corners;
                for (size_t i = 0; i < c.size(); ++i) {
                    const uint32_t x = c[i].v, y = c[(i + 1) % c.size()].v;
                    if (!edge_shown(x, y)) continue;
                    auto a = vp->project(wp(mm.positions[x])), b = vp->project(wp(mm.positions[y]));
                    if (a && b) ctx.line(*a, *b, dim(edge_state(x, y), accent), 2.0f);
                }
            }
            for (uint32_t f = 0; f < mm.faces.size(); ++f) {
                if (!vis.faces[f]) continue;
                if (auto p = vp->project(wp(mm.face_center(f)))) {
                    ctx.fill({p->x - 2, p->y - 2, 4, 4}, dim(vis.faces[f], sel.faces.count(f) ? accent : et_.viewport.face_dot));
                }
            }
        } else if (sel.mode == SelectMode::Edge) {
            for (const auto& e : sel.edges) {
                if (!edge_shown(e.first, e.second)) continue;
                auto a = vp->project(wp(mm.positions[e.first])), b = vp->project(wp(mm.positions[e.second]));
                if (a && b) ctx.line(*a, *b, dim(edge_state(e.first, e.second), accent), 2.5f);
            }
        } else {
            for (uint32_t v = 0; v < mm.positions.size(); ++v) {
                if (!vis.verts[v]) continue;
                auto p = vp->project(wp(mm.positions[v]));
                if (!p) continue;
                ctx.fill({p->x - 3, p->y - 3, 6, 6}, dim(vis.verts[v], sel.verts.count(v) ? accent : et_.viewport.vertex));
            }
        }
        mesh_tools_panel_->draw_mesh_tool_overlay_(ctx, *vp);
    }
    // 3D cursor (scene).
    if (!asset_view_() && show_overlays_ && show_cursor3d_) {
        if (auto c = vp->project(cursor3d_)) {
            for (int i = 0; i < 8; ++i) {
                const float a0 = 6.2831853f * i / 8.0f, a1 = 6.2831853f * (i + 1) / 8.0f;
                ctx.line(*c + glm::vec2(std::cos(a0), std::sin(a0)) * 9.0f, *c + glm::vec2(std::cos(a1), std::sin(a1)) * 9.0f,
                         i % 2 ? et_.viewport.cursor_ring_a : et_.viewport.cursor_ring_b, 1.5f);
            }
            ctx.line(*c - glm::vec2(14, 0), *c - glm::vec2(5, 0), et_.viewport.cursor_cross, 1.0f);
            ctx.line(*c + glm::vec2(5, 0), *c + glm::vec2(14, 0), et_.viewport.cursor_cross, 1.0f);
            ctx.line(*c - glm::vec2(0, 14), *c - glm::vec2(0, 5), et_.viewport.cursor_cross, 1.0f);
            ctx.line(*c + glm::vec2(0, 5), *c + glm::vec2(0, 14), et_.viewport.cursor_cross, 1.0f);
        }
    }
    // Gizmo (transform tools only, hidden while a modal operator runs).
    if (tool_ != Tool::Select && show_gizmo_ && !modal_.active() && !(playing() && !mesh_edit)) {
        glm::vec3 pivot;
        glm::mat3 basis;
        gizmo_.free_color = et_.viewport.gizmo_free;
        if (gizmo_target_(mesh_edit, pivot, basis)) gizmo_.draw(ctx, *vp, pivot, basis);
    }
    viewport_chrome_panel_->draw_overlay_text_(ctx, *vp);
    // Mode banner.
    if (mesh_edit && !asset_view_()) {
        const std::string t = "Edit Mode  -  " + mesh_.name + (mesh_.dirty() ? " *" : "");
        ctx.text_in({vp->rect.x + 8, vp->rect.bottom() - 26, 400, 20}, t, ctx.style.text_dim);
    }
}

void EditorApp::draw_modals_(imm::Context& ctx) {
    file_dialog_.draw(ctx);
    build_panel_->draw_build_modal_(ctx);
    build_panel_->draw_build_settings_modal_(ctx);
    timeline_panel_->draw_clip_share_modal_(ctx);

    if (ctx.begin_modal("Unsaved Changes", {370, 0})) {   // height fits the content
        ctx.paragraph("There are unsaved changes. Save them first?");
        ctx.spacing(4);
        if (ctx.button("Save All", 110)) {
            save_all_();
            ctx.close_modal();
            if (auto fn = std::move(pending_after_confirm_)) { pending_after_confirm_ = {}; fn(); }
        }
        ctx.same_line();
        if (ctx.button("Discard", 110)) {
            ctx.close_modal();
            discard_all_changes_();
            if (auto fn = std::move(pending_after_confirm_)) { pending_after_confirm_ = {}; fn(); }
        }
        ctx.same_line();
        if (ctx.button("Cancel", 110)) { ctx.close_modal(); pending_after_confirm_ = {}; }
        ctx.end_modal();
    }

    if (ctx.begin_modal("New Project", {520, 190})) {
        ctx.paragraph("Creates a project folder with an assets/ tree, a config.yaml and a starter scene.");
        ctx.input_text("Folder", &new_project_path_);
        if (ctx.button("Browse...", 100)) {
            ctx.close_modal();
            file_dialog_.open(ctx, FileDialog::Mode::PickFolder, "Choose Parent Folder", fs::path(new_project_path_).parent_path(), {},
                              [this](const fs::path& p) { new_project_path_ = (p / "my_project").string(); pending_modal_ = "New Project"; });
        }
        ctx.same_line();
        if (ctx.button("Create", 100)) {
            ctx.close_modal();
            try {
                Project::create(new_project_path_);
                const fs::path p = new_project_path_;
                guarded_([this, p] { switch_project_ = p; });
            } catch (const std::exception& e) {
                log_error(std::string("Create project failed: ") + e.what());
            }
        }
        ctx.same_line();
        if (ctx.button("Cancel", 100)) ctx.close_modal();
        ctx.end_modal();
    }

    if (ctx.begin_modal("Package Project", {520, 210})) {
        ctx.paragraph("Copies assets/ to the output folder with every YAML file encoded as .caml. The packaged game "
                      "loads them unchanged (set TOY_CAML_KEY if you use a custom key).");
        ctx.input_text("Output folder", &package_dir_);
        ctx.property_bool("Keep .yaml copies", &package_keep_yaml_);
        if (ctx.button("Package", 110)) {
            ctx.close_modal();
            package(package_dir_, package_keep_yaml_);
        }
        ctx.same_line();
        if (ctx.button("Cancel", 100)) ctx.close_modal();
        ctx.end_modal();
    }

    const glm::vec2 controls_size{std::min(640.0f, ctx.canvas_size().x - 40.0f), std::min(640.0f, ctx.canvas_size().y - 40.0f)};
    if (ctx.begin_modal("Controls", controls_size)) {
        const glm::vec2 top = ctx.cursor();
        const float box_bottom = std::floor((ctx.canvas_size().y - controls_size.y) * 0.5f) + controls_size.y;   // begin_modal() centres the box
        const float body_h = std::max(100.0f, box_bottom - ctx.style.padding - ctx.style.row_height - 8 - top.y);
        ctx.begin_region("controls_body", {top.x, top.y, ctx.available_width(), body_h}, true);
        preferences_panel_->draw_keymap_table_(ctx, preferences_panel_->prefs_keymap_filter_);   // ui/preferences.h
        ctx.end_region();
        ctx.set_cursor_y(top.y + body_h + 6);
        if (ctx.button("Preferences...", 130, true, imm::Icon::Gear)) { ctx.close_modal(); preferences_panel_->open_preferences("Navigation"); }
        ctx.tooltip("Preferences\nOrbit / zoom speeds, trackpad and snapping");
        ctx.same_line();
        if (ctx.button("Close", 100)) ctx.close_modal();
        ctx.end_modal();
    }
    preferences_panel_->draw_preferences_modal_(ctx);
    topbar_panel_->draw_about_modal_(ctx);
    project_settings_panel_->draw_project_settings_modal_(ctx);
    world_generator_panel_->draw_world_generator_modal_(ctx);
    if (!pending_modal_.empty()) { ctx.open_modal(pending_modal_); pending_modal_.clear(); }
}

void EditorApp::confirm_unsaved_(std::function<void()> then) {
    pending_after_confirm_ = std::move(then);
    pending_modal_ = "Unsaved Changes";
}

void EditorApp::guarded_(std::function<void()> fn) {
    if (!has_unsaved()) { deferred_.push_back(std::move(fn)); return; }
    confirm_unsaved_([this, fn = std::move(fn)] { deferred_.push_back(fn); });
}

void EditorApp::discard_all_changes_() {
    // Mark everything clean; the action that follows replaces or reloads what it needs.
    if (doc_.dirty()) { doc_.undo_stack().clear(); }
    mesh_.saved_revision = mesh_.undo.revision();
    material_.saved_revision = material_.undo.revision();
    game_theme_.saved_revision = game_theme_.undo.revision();
    graph_doc_.saved_revision = graph_doc_.undo.revision();
    config_.saved_revision = config_.undo.revision();
    force_quit_ = true;
}

void EditorApp::save_all_() {
    if (doc_.dirty()) save_scene();
    else {
        terrain_panel_->save_terrains_();
        tile_mode_panel_->save_tile_maps_();
        instance_paint_panel_->save_instances_();
    }
    if (mesh_.open() && mesh_.dirty()) save_mesh();
    if (material_.open() && material_.dirty()) save_material();
    if (game_theme_.open() && game_theme_.dirty()) theme_editor_panel_->save_theme();
    if (graph_doc_.open() && graph_doc_.dirty()) node_graph_panel_->save();
    if (config_.dirty()) save_config();
}

void EditorApp::import_audio_dialog_(std::vector<std::string> tags) {
    const char* home = std::getenv("HOME");
    file_dialog_.open(ui(), FileDialog::Mode::OpenFile, "Import Sound", home ? fs::path(home) : project_.root(), {".wav", ".mp3"},
                      [this, tags](const fs::path& p) {
                          deferred_.push_back([this, p, tags] {
                              fs::path dir;
                              int n = 0;
                              assets_panel_->with_tags_(tags, [&] { dir = project_.assets() / assets_panel_->new_asset_dir_("audio"); n = assets_panel_->import_audio({p}); });
                              if (n > 0) assets_panel_->open_asset(AssetType::Audio, project_.relative(dir / p.filename()));
                          });
                      });
}

void EditorApp::open_scene_dialog_() {
    file_dialog_.open(ui(), FileDialog::Mode::OpenFile, "Open Scene", project_.assets() / "scenes", {".yaml", ".caml"},
                      [this](const fs::path& p) { deferred_.push_back([this, p] { open_scene(p); }); });
}

void EditorApp::save_scene_as_dialog_() {
    std::string name = doc_.scene_name();
    for (char& ch : name) if (!std::isalnum(static_cast<unsigned char>(ch))) ch = '_';
    std::transform(name.begin(), name.end(), name.begin(), ::tolower);
    const fs::path start = doc_.path().empty() ? project_.assets() / "scenes" : doc_.path().parent_path();
    file_dialog_.open(ui(), FileDialog::Mode::SaveFile, "Save Scene As", start, {".yaml"},
                      [this](const fs::path& p) { save_scene_as(p); }, doc_.path().empty() ? name + ".yaml" : doc_.path().filename().string());
}

void EditorApp::open_project_dialog_() {
    file_dialog_.open(ui(), FileDialog::Mode::PickFolder, "Open Project (folder with a .toy or assets/)", project_.root().parent_path(), {},
                      [this](const fs::path& p) {
                          Project candidate(p);
                          if (!candidate.valid()) { log_error(p.string() + " has no .toy file or assets/ folder"); return; }
                          guarded_([this, p] { switch_project_ = p; });
                      });
}

void EditorApp::new_project_dialog_() {
    if (new_project_path_.empty()) new_project_path_ = (project_.root().parent_path() / "my_project").string();
    pending_modal_ = "New Project";
}

void EditorApp::open_package_dialog_() {
    if (package_dir_.empty()) package_dir_ = (project_.root() / "build" / "package").string();
    pending_modal_ = "Package Project";
}

std::string EditorApp::current_undo_label_(bool undo) {
    auto pick = [&](const std::string& u, const std::string& r) { return undo ? u : r; };
    switch (undo_target_()) {
        case UndoTarget::Scene: return pick(doc_.undo_stack().undo_label(), doc_.undo_stack().redo_label());
        case UndoTarget::Mesh: return pick(mesh_.undo.undo_label(), mesh_.undo.redo_label());
        case UndoTarget::Material: return pick(material_.undo.undo_label(), material_.undo.redo_label());
        case UndoTarget::Theme: return pick(game_theme_.undo.undo_label(), game_theme_.undo.redo_label());
        case UndoTarget::Config: return pick(config_.undo.undo_label(), config_.undo.redo_label());
        case UndoTarget::NodeGraph: return pick(graph_doc_.undo.undo_label(), graph_doc_.undo.redo_label());
        case UndoTarget::Pose:
            return pick(pose_undo_steps_.empty() ? std::string() : pose_undo_steps_.back().label,
                        pose_redo_steps_.empty() ? std::string() : pose_redo_steps_.back().label);
        case UndoTarget::Clip: return pick(anim_clip_.undo.undo_label(), anim_clip_.undo.redo_label());
        case UndoTarget::RigEdit: return pick(rig_edit_.undo.undo_label(), rig_edit_.undo.redo_label());
    }
    return {};
}

void EditorApp::handle_shortcuts_(imm::Context& ctx) {
    const Mods cmd = Mods::Super;   // shortcut() also accepts Control for Super
    if (ctx.shortcut(Key::S, cmd)) save_all_();
    if (ctx.shortcut(Key::S, cmd | Mods::Shift)) save_scene_as_dialog_();
    if (ctx.shortcut(Key::Z, cmd)) undo();
    if (ctx.shortcut(Key::Z, cmd | Mods::Shift) || ctx.shortcut(Key::Y, cmd)) redo();
    if (ctx.shortcut(Key::N, cmd)) guarded_([this] { new_scene(); });
    if (ctx.shortcut(Key::O, cmd)) guarded_([this] { open_scene_dialog_(); });
    if (ctx.shortcut(Key::B, cmd | Mods::Shift)) build_panel_->build_refresh();
    if (ctx.shortcut(Key::Q, cmd)) { if (request_close()) quit_ = true; }
    if (ctx.shortcut(Key::F5)) {
        if (active_type_ == AssetType::UI) ui_canvas_panel_->ui_set_interact_(!ui_canvas_panel_->ui_interact_);
        else playing() ? stop() : play();
    }
    // Esc gives the mouse back to the editor; the game keeps running (F5 / Stop ends it).
    if (game_focused_ && ctx.shortcut(Key::Escape)) set_game_focus_(false);
    if (ctx.any_popup_open()) return;
    // Outliner keymap (mouse over the outliner).
    if (hierarchy_hovered_ && !asset_view_() && active_type_ != AssetType::NodeGraph && !playing()) {
        if (ctx.shortcut(Key::X) || ctx.shortcut(Key::Delete)) delete_selected();
        if (ctx.shortcut(Key::F2) && doc_.primary() && !doc_.is_inherited(doc_.primary())) { rename_id_ = doc_.primary(); rename_frames_ = 0; }
        if (ctx.shortcut(Key::A)) { doc_.clear_selection(); for (ObjectId id : visible_ids_()) doc_.select(id, true); }
        if (ctx.shortcut(Key::A, Mods::Alt)) doc_.clear_selection();
        if (ctx.shortcut(Key::H)) hide_(doc_.selection());
        if (ctx.shortcut(Key::H, Mods::Alt)) unhide_all_();
        if (ctx.shortcut(Key::KpDecimal) || ctx.shortcut(Key::Period) || ctx.shortcut(Key::F)) frame_selected();
    }
    if (ctx.shortcut(Key::F2) && !asset_view_() && active_type_ != AssetType::NodeGraph && doc_.primary() && !playing() && !doc_.is_inherited(doc_.primary())) { rename_id_ = doc_.primary(); rename_frames_ = 0; }
}

void EditorApp::set_game_focus_(bool focused) {
    game_focused_ = focused;
    engine_.set_game_input_focus(focused);
}

} // namespace editor
} // namespace toy
