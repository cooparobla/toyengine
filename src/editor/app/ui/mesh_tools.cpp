#include "editor/app/ui/mesh_tools.h"

#include "editor/app/editor_app.h"

namespace toy {
namespace editor {

bool MeshToolsPanel::see_through_() const {
    return app_.xray_ || app_.shading_ == Shading::Wireframe;
}

bool MeshToolsPanel::loop_cut_active() const {
    return app_.loopcut_.active;
}

int MeshToolsPanel::loop_cut_cuts() const {
    return app_.loopcut_.cuts;
}

const TriangleBVH& MeshToolsPanel::mesh_bvh_() {
    if (app_.bvh_revision_ != app_.mesh_.geometry_revision || !app_.bvh_.built()) {
        app_.bvh_.build(app_.mesh_.mesh);
        app_.bvh_revision_ = app_.mesh_.geometry_revision;
    }
    return app_.bvh_;
}

void MeshToolsPanel::mesh_local_ray_(const ViewProj& vp, glm::vec2 px, glm::vec3& o, glm::vec3& d) {
    glm::vec3 ow, dw;
    vp.ray(px, ow, dw);
    const glm::mat4 inv = glm::inverse(app_.mesh_world_());
    o = glm::vec3(inv * glm::vec4(ow, 1.0f));
    d = glm::normalize(glm::vec3(inv * glm::vec4(dw, 0.0f)));
}

bool MeshToolsPanel::mesh_point_visible_(const ViewProj& vp, const glm::vec3& local_p) {
    if (app_.xray_ || app_.shading_ == Shading::Wireframe) return true;
    return mesh_point_unoccluded_(vp, local_p);
}

bool MeshToolsPanel::mesh_point_unoccluded_(const ViewProj& vp, const glm::vec3& local_p) {
    const glm::mat4 w = app_.mesh_world_();
    const glm::vec3 pw = glm::vec3(w * glm::vec4(local_p, 1.0f));
    glm::vec3 eye_w;
    if (vp.ortho) eye_w = pw - vp.camera_forward() * 1e4f;
    else eye_w = glm::vec3(glm::inverse(vp.view)[3]);
    const glm::vec3 eye = glm::vec3(glm::inverse(w) * glm::vec4(eye_w, 1.0f));
    return !mesh_bvh_().occluded(app_.mesh_.mesh, eye, local_p, 2e-3f);
}

const EditVisibility& MeshToolsPanel::edit_visibility_(const ViewProj& vp) {
    const bool big = app_.mesh_.mesh.positions.size() > 60000;
    const bool see_all = app_.shading_ == Shading::Wireframe || big;
    const bool xray = app_.xray_ && !see_all;   // test occlusion, but only to dim what is behind
    EditVisibility& v = app_.edit_vis_;
    const int key = see_all ? 1 : xray ? 2 : 0;
    if (v.revision == app_.mesh_.geometry_revision && v.view == vp.view && v.proj == vp.proj && v.xray == key) return v;
    v.revision = app_.mesh_.geometry_revision;
    v.view = vp.view;
    v.proj = vp.proj;
    v.xray = key;
    const auto& mm = app_.mesh_.mesh;
    v.verts.assign(mm.positions.size(), EditVisibility::kFront);
    v.faces.assign(mm.faces.size(), EditVisibility::kFront);
    v.edges.clear();
    if (see_all) {
        for (const auto& e : mm.edges()) v.edges[e] = EditVisibility::kFront;
        return v;
    }
    const char hidden = xray ? EditVisibility::kBehind : 0;
    auto state = [&](const glm::vec3& p) { return mesh_point_unoccluded_(vp, p) ? EditVisibility::kFront : hidden; };
    for (uint32_t i = 0; i < mm.positions.size(); ++i) v.verts[i] = state(mm.positions[i]);
    for (uint32_t f = 0; f < mm.faces.size(); ++f) v.faces[f] = state(mm.face_center(f));
    for (const auto& e : mm.edges()) {
        const bool ends = v.verts[e.first] == EditVisibility::kFront && v.verts[e.second] == EditVisibility::kFront;
        v.edges[e] = ends ? EditVisibility::kFront : state((mm.positions[e.first] + mm.positions[e.second]) * 0.5f);
    }
    return v;
}

std::optional<Edge> MeshToolsPanel::pick_edge_(const ViewProj& vp, glm::vec2 px) {
    const auto& mm = app_.mesh_.mesh;
    if (mm.faces.empty()) return std::nullopt;
    const glm::mat4 w = app_.mesh_world_();
    auto scr = [&](uint32_t v) { return vp.project(glm::vec3(w * glm::vec4(mm.positions[v], 1.0f))); };
    glm::vec3 o, d;
    mesh_local_ray_(vp, px, o, d);
    if (auto hit = see_through_() ? std::nullopt : mesh_bvh_().raycast(mm, o, d)) {
        const auto& c = mm.faces[hit->face].corners;
        std::optional<Edge> best;
        float bd = 1e30f;
        for (size_t i = 0; i < c.size(); ++i) {
            auto a = scr(c[i].v), b = scr(c[(i + 1) % c.size()].v);
            if (!a || !b) continue;
            const float dist = point_segment_distance(px, *a, *b);
            if (dist < bd) { bd = dist; best = make_edge(c[i].v, c[(i + 1) % c.size()].v); }
        }
        if (best) return best;
    }
    const EditVisibility& vis = edit_visibility_(vp);
    std::optional<Edge> best;
    float bd = 12.0f;
    for (const auto& [e, visible] : vis.edges) {
        if (!visible) continue;
        auto a = scr(e.first), b = scr(e.second);
        if (!a || !b) continue;
        const float dist = point_segment_distance(px, *a, *b);
        if (dist < bd) { bd = dist; best = e; }
    }
    return best;
}

void MeshToolsPanel::pick_mesh_element_(glm::vec2 px, bool additive) {
    auto vp = app_.view_proj_();
    if (!vp) return;
    auto& mm = app_.mesh_.mesh;
    auto& sel = app_.mesh_.selection;
    const glm::mat4 w = app_.mesh_world_();
    auto wp = [&](uint32_t v) { return glm::vec3(w * glm::vec4(mm.positions[v], 1.0f)); };
    if (!additive) { sel.verts.clear(); sel.edges.clear(); sel.faces.clear(); }
    auto toggle = [&](auto& set, const auto& v) { if (!set.insert(v).second && additive) set.erase(v); };
    if (sel.mode == SelectMode::Vertex) {
        const EditVisibility& vis = edit_visibility_(*vp);
        int best = -1;
        float bd = 12.0f;
        for (uint32_t v = 0; v < mm.positions.size(); ++v) {
            if (!vis.verts[v]) continue;
            auto p = vp->project(wp(v));
            if (p && glm::distance(*p, px) < bd) { bd = glm::distance(*p, px); best = static_cast<int>(v); }
        }
        if (best >= 0) toggle(sel.verts, static_cast<uint32_t>(best));
    } else if (sel.mode == SelectMode::Edge) {
        // Nearest visible edge on screen (not the face-side rule: a click near an edge
        // should get that edge even if the cursor is just off the mesh).
        const EditVisibility& vis = edit_visibility_(*vp);
        std::optional<Edge> best;
        float bd = 10.0f;
        for (const auto& [e, visible] : vis.edges) {
            if (!visible) continue;
            auto a = vp->project(wp(e.first)), b = vp->project(wp(e.second));
            if (!a || !b) continue;
            const float d = point_segment_distance(px, *a, *b);
            if (d < bd) { bd = d; best = e; }
        }
        if (best) toggle(sel.edges, *best);
    } else if (see_through_()) {
        if (auto f = pick_face_screen_(*vp, px)) toggle(sel.faces, *f);
    } else {
        glm::vec3 o, d;
        mesh_local_ray_(*vp, px, o, d);
        if (auto hit = mesh_bvh_().raycast(mm, o, d)) toggle(sel.faces, hit->face);
    }
}

std::optional<uint32_t> MeshToolsPanel::pick_face_screen_(const ViewProj& vp, glm::vec2 px) {
    const auto& mm = app_.mesh_.mesh;
    const glm::mat4 w = app_.mesh_world_();
    const glm::vec3 eye = glm::vec3(glm::inverse(vp.view)[3]);
    auto scr = [&](const glm::vec3& p) { return vp.project(glm::vec3(w * glm::vec4(p, 1.0f))); };
    auto contains = [&](uint32_t f) {
        const auto& c = mm.faces[f].corners;
        bool in = false;
        for (size_t i = 0, j = c.size() - 1; i < c.size(); j = i++) {
            auto a = scr(mm.positions[c[i].v]), b = scr(mm.positions[c[j].v]);
            if (!a || !b) return false;
            if ((a->y > px.y) != (b->y > px.y) && px.x < (b->x - a->x) * (px.y - a->y) / (b->y - a->y) + a->x) in = !in;
        }
        return in;
    };
    std::optional<uint32_t> best;
    bool best_inside = false;
    float bd = 40.0f, bdepth = 1e30f;
    for (uint32_t f = 0; f < mm.faces.size(); ++f) {
        const glm::vec3 c = mm.face_center(f);
        auto q = scr(c);
        if (!q) continue;
        const bool inside = contains(f);
        if (best_inside && !inside) continue;
        const float dist = glm::distance(*q, px);
        const float depth = glm::distance(glm::vec3(w * glm::vec4(c, 1.0f)), eye);
        const bool better = (inside && !best_inside) || dist < bd - 0.5f || (dist < bd + 0.5f && depth < bdepth);
        if (!better || (!inside && dist >= 40.0f)) continue;
        best = f; best_inside = inside; bd = dist; bdepth = depth;
    }
    return best;
}

void MeshToolsPanel::loop_select_at_(glm::vec2 px, bool ring, bool additive) {
    auto vp = app_.view_proj_();
    if (!vp) return;
    const auto e = pick_edge_(*vp, px);
    if (!e) return;
    if (ring) select_edge_ring(app_.mesh_.mesh, app_.mesh_.selection, *e, additive);
    else select_edge_loop(app_.mesh_.mesh, app_.mesh_.selection, *e, additive);
}

void MeshToolsPanel::begin_loop_cut() {
    if (!app_.mesh_edit_view_() || app_.playing()) return;
    app_.loopcut_ = LoopCutTool{};
    app_.loopcut_.active = true;
}

void MeshToolsPanel::run_loop_cut_(imm::Context& ctx, const ViewProj& vp, bool hovered) {
    using coopa::input::KeyAction;
    const auto& in = ctx.input();
    const glm::vec2 m = ctx.mouse();
    for (const auto& e : in.keys) {
        if (e.action == KeyAction::Release) continue;
        const int k = static_cast<int>(e.key);
        if (e.key == Key::Escape) { app_.loopcut_.active = false; ctx.consume_keyboard(); return; }
        if (k >= static_cast<int>(Key::Num1) && k <= static_cast<int>(Key::Num9)) app_.loopcut_.cuts = k - static_cast<int>(Key::Num0);
        if (k >= static_cast<int>(Key::Kp1) && k <= static_cast<int>(Key::Kp9)) app_.loopcut_.cuts = k - static_cast<int>(Key::Kp0);
        if (e.key == Key::Equal || e.key == Key::KpAdd || e.key == Key::PageUp) ++app_.loopcut_.cuts;
        if (e.key == Key::Minus || e.key == Key::KpSubtract || e.key == Key::PageDown) --app_.loopcut_.cuts;
    }
    ctx.consume_keyboard();
    app_.select_pending_ = app_.box_selecting_ = false;
    if (in.pressed[1]) { app_.loopcut_.active = false; return; }
    if (hovered && in.scroll.y != 0.0f) app_.loopcut_.cuts += in.scroll.y > 0 ? 1 : -1;
    app_.loopcut_.cuts = std::clamp(app_.loopcut_.cuts, 1, 100);
    if (hovered) app_.loopcut_.seed = pick_edge_(vp, m);
    if (app_.loopcut_.seed && (app_.loopcut_.revision != app_.mesh_.geometry_revision || app_.loopcut_.preview_cuts != app_.loopcut_.cuts ||
                          app_.loopcut_.lines.empty() || app_.preview_seed_ != *app_.loopcut_.seed)) {
        const MeshTopology t(app_.mesh_.mesh);
        app_.loopcut_.lines = loop_cut_preview(app_.mesh_.mesh, t, t.find_edge(*app_.loopcut_.seed), app_.loopcut_.cuts);
        app_.loopcut_.revision = app_.mesh_.geometry_revision;
        app_.loopcut_.preview_cuts = app_.loopcut_.cuts;
        app_.preview_seed_ = *app_.loopcut_.seed;
    }
    if (!app_.loopcut_.seed) app_.loopcut_.lines.clear();
    if (hovered && in.pressed[0] && app_.loopcut_.seed && !app_.loopcut_.lines.empty()) {
        EditMesh trial = app_.mesh_.mesh;
        MeshSelection trial_sel = app_.mesh_.selection;
        const LoopCutResult res = loop_cut(trial, trial_sel, *app_.loopcut_.seed, app_.loopcut_.cuts);
        app_.loopcut_.active = false;
        if (!res.ok) { app_.log_warn("Loop Cut: " + res.error); return; }
        LastOp op;
        op.kind = LastOp::Kind::LoopCut;
        op.base = app_.mesh_.mesh;
        op.base_sel = app_.mesh_.selection;
        op.seed = *app_.loopcut_.seed;
        op.cuts = app_.loopcut_.cuts;
        app_.mesh_.edit("Loop Cut and Slide", [&](EditMesh& mm, MeshSelection& s) { mm = std::move(trial); s = trial_sel; }, "loopcut");
        op.revision_after = app_.mesh_.geometry_revision;
        app_.last_op_ = op;
        if (app_.loopcut_.cuts == 1 && !res.rails.empty()) start_edge_slide_(vp, m, res.rails, "loopcut");
        else app_.mesh_.undo.end_merge();
    }
}

void MeshToolsPanel::start_edge_slide_(const ViewProj& vp, glm::vec2 m, const std::vector<SlideRail>& rails, const std::string& merge_key) {
    if (rails.empty()) return;
    const glm::mat4 w = app_.mesh_world_();
    auto W = [&](const glm::vec3& p) { return glm::vec3(w * glm::vec4(p, 1.0f)); };
    // The rail nearest the mouse (that can move both ways) defines the slide direction.
    size_t best = 0;
    float bd = 1e30f;
    for (size_t i = 0; i < rails.size(); ++i) {
        if (glm::distance(rails[i].a, rails[i].b) < 1e-7f) continue;
        if (auto p = vp.project(W(rails[i].origin))) {
            const float d = glm::distance(*p, m);
            if (d < bd) { bd = d; best = i; }
        }
    }
    const SlideRail& r = rails[best];
    glm::vec3 dir = W(r.a) - W(r.b);
    if (glm::length(dir) < 1e-7f) dir = glm::vec3(1, 0, 0);
    app_.begin_transform_(true);
    app_.modal_mesh_ = true;
    app_.modal_base_sel_ = app_.mesh_.selection;
    app_.slide_rails_ = rails;
    app_.slide_merge_key_ = merge_key;
    app_.modal_.begin(ModalKind::EdgeSlide, vp, W(r.origin), glm::mat3(1.0f), m, dir);
}

void MeshToolsPanel::begin_edge_slide_from_selection_(const ViewProj& vp, glm::vec2 m) {
    std::set<Edge> es = app_.mesh_.selection.edges;
    if (app_.mesh_.selection.mode != SelectMode::Edge) {
        es.clear();
        const auto vs = app_.mesh_.selection.affected_vertices(app_.mesh_.mesh);
        for (const auto& e : app_.mesh_.mesh.edges()) if (vs.count(e.first) && vs.count(e.second)) es.insert(e);
    }
    std::string err;
    const auto rails = edge_slide_rails(app_.mesh_.mesh, es, &err);
    if (!rails) { app_.log_warn("Edge Slide: " + err); return; }
    start_edge_slide_(vp, m, *rails, "modal");
}

void MeshToolsPanel::draw_mesh_tool_overlay_(imm::Context& ctx, const ViewProj& vp) {
    if (!app_.loopcut_.active) return;
    const glm::mat4 w = app_.mesh_world_();
    const glm::vec4 col(1.0f, 0.83f, 0.0f, 1.0f);
    for (const auto& line : app_.loopcut_.lines) {
        for (size_t i = 0; i + 1 < line.size(); ++i) {
            auto a = vp.project(glm::vec3(w * glm::vec4(line[i], 1.0f)));
            auto b = vp.project(glm::vec3(w * glm::vec4(line[i + 1], 1.0f)));
            if (a && b) ctx.line(*a, *b, col, 2.0f);
        }
    }
    const float x = app_.viewport_box_.x + (app_.show_toolbar_ ? ui::k_tool_size + 22 : 10);
    app_.viewport_chrome_panel_->shadow_text_(ctx, {x, app_.viewport_box_.y + 56}, "Loop Cut and Slide  -  " + std::to_string(app_.loopcut_.cuts) +
                                                   (app_.loopcut_.cuts == 1 ? " cut" : " cuts"), ctx.style.object_active);
}

void MeshToolsPanel::record_mesh_op_(LastOp op) {
    op.revision_after = app_.mesh_.geometry_revision;
    app_.last_op_ = std::move(op);
}

bool MeshToolsPanel::last_op_valid_() const {
    switch (app_.last_op_.kind) {
        case LastOp::Kind::None: return false;
        case LastOp::Kind::AddCharacter:
            // The size panel belongs to Object Mode: in the skeleton's Edit Mode or a paint mode
            // it would rebuild the mesh and rig out from under the edit.
            return app_.interaction_mode() == InteractionMode::Object && app_.doc_.find(app_.last_op_.object) &&
                   app_.doc_.undo_revision() == app_.last_op_.doc_revision_after;
        case LastOp::Kind::AddObjectPrimitive:
            return !app_.mesh_edit_view_() && app_.doc_.find(app_.last_op_.object) && app_.doc_.undo_revision() == app_.last_op_.doc_revision_after;
        default: return app_.mesh_edit_view_() && app_.mesh_.geometry_revision == app_.last_op_.revision_after;
    }
}

void MeshToolsPanel::run_subdivide_(int cuts) {
    LastOp op;
    op.kind = LastOp::Kind::Subdivide;
    op.base = app_.mesh_.mesh;
    op.base_sel = app_.mesh_.selection;
    op.cuts = cuts;
    if (app_.mesh_.selection.affected_faces(app_.mesh_.mesh).empty()) { app_.log_warn("Subdivide: select faces (or all edges of faces)"); return; }
    app_.mesh_.edit("Subdivide", [&](EditMesh& mm, MeshSelection& s) { subdivide(mm, s, cuts); });
    record_mesh_op_(op);
}

void MeshToolsPanel::run_catmull_clark_(int levels) {
    LastOp op;
    op.kind = LastOp::Kind::CatmullClark;
    op.base = app_.mesh_.mesh;
    op.base_sel = app_.mesh_.selection;
    op.levels = levels;
    app_.mesh_.edit("Subdivide Smooth", [&](EditMesh& mm, MeshSelection& s) { catmull_clark(mm, s, levels); });
    record_mesh_op_(op);
}

void MeshToolsPanel::add_mesh_primitive_(const std::string& kind) {
    LastOp op;
    op.kind = LastOp::Kind::AddMeshPrimitive;
    op.base = app_.mesh_.mesh;
    op.base_sel = app_.mesh_.selection;
    op.prim = PrimitiveParams::defaults(kind);
    op.prim_xf = glm::inverse(app_.mesh_world_()) * glm::translate(glm::mat4(1.0f), app_.cursor3d_);
    app_.mesh_.edit("Add " + kind, [&](EditMesh& mm, MeshSelection& s) {
        s.mode = SelectMode::Face;
        append_mesh(mm, make_primitive(op.prim), op.prim_xf, s);
    });
    record_mesh_op_(op);
}

void MeshToolsPanel::rerun_last_op_() {
    LastOp& op = app_.last_op_;
    if (op.kind == LastOp::Kind::AddObjectPrimitive) { rerun_object_primitive_(); return; }
    if (op.kind == LastOp::Kind::AddCharacter) { rerun_character_(); return; }
    app_.mesh_.do_undo();   // back to op.base (the op was one undo step)
    app_.mesh_.mesh = op.base;
    const MeshSelection base_sel = op.base_sel;
    switch (op.kind) {
        case LastOp::Kind::LoopCut:
            app_.mesh_.edit("Loop Cut and Slide", [&](EditMesh& mm, MeshSelection& s) {
                s = base_sel;
                loop_cut(mm, s, op.seed, op.cuts, op.cuts == 1 ? -op.factor : 0.0f);
            });
            break;
        case LastOp::Kind::Subdivide:
            app_.mesh_.edit("Subdivide", [&](EditMesh& mm, MeshSelection& s) { s = base_sel; subdivide(mm, s, op.cuts); });
            break;
        case LastOp::Kind::CatmullClark:
            app_.mesh_.edit("Subdivide Smooth", [&](EditMesh& mm, MeshSelection& s) { s = base_sel; catmull_clark(mm, s, op.levels); });
            break;
        case LastOp::Kind::AddMeshPrimitive:
            app_.mesh_.edit("Add " + op.prim.kind, [&](EditMesh& mm, MeshSelection& s) {
                s = base_sel;
                s.mode = SelectMode::Face;
                append_mesh(mm, make_primitive(op.prim), op.prim_xf, s);
            });
            break;
        default: break;
    }
    op.revision_after = app_.mesh_.geometry_revision;
}

void MeshToolsPanel::rerun_object_primitive_() {
    LastOp& op = app_.last_op_;
    const Node* obj = app_.doc_.find(op.object);
    if (!obj) return;
    // The object's mesh file is its own (create_primitive), so the adjusted shape replaces it.
    const std::string key = app_.object_mesh_key_(*obj);
    if (key.empty()) return;
    try {
        coopa::yaml::save_document(app_.resolve_mesh_key_(key), mesh_to_node(make_primitive(op.prim)));
    } catch (const std::exception& e) {
        app_.log_error(std::string("Could not write mesh: ") + e.what());
        return;
    }
    app_.mesh_cache_.clear();
    app_.mesh_resolve_cache_.clear();
    app_.engine_.assets().reload_changed();
    app_.queue_rebuild_();
}

void MeshToolsPanel::rerun_character_() {
    LastOp& op = app_.last_op_;
    if (op.character_mesh.empty() || op.character_rig.empty()) return;
    const CharacterBase base = build_character_base(op.character);
    try {
        coopa::yaml::save_document(op.character_mesh, mesh_to_node(base.mesh));
        RigModel rig = base.rig;
        rig.name = op.character_rig.stem().string();
        coopa::yaml::save_document(op.character_rig, rig.to_node());
    } catch (const std::exception& e) {
        app_.log_error(std::string("Could not write the character: ") + e.what());
        return;
    }
    app_.mesh_cache_.clear();
    app_.mesh_resolve_cache_.clear();
    app_.engine_.assets().reload_changed();
    app_.queue_rebuild_();
}

void MeshToolsPanel::draw_last_op_panel_(imm::Context& ctx, const imm::Box& view) {
    app_.last_op_rect_ = {};
    if (!last_op_valid_()) return;
    LastOp& op = app_.last_op_;
    const char* title = op.kind == LastOp::Kind::LoopCut ? "Loop Cut and Slide"
                      : op.kind == LastOp::Kind::Subdivide ? "Subdivide"
                      : op.kind == LastOp::Kind::CatmullClark ? "Subdivide Smooth"
                      : op.kind == LastOp::Kind::AddCharacter ? "Add Character" : "Add Mesh";
    int rows = 1;
    if (app_.last_op_open_) {
        switch (op.kind) {
            case LastOp::Kind::LoopCut: rows += op.cuts == 1 ? 2 : 1; break;
            case LastOp::Kind::Subdivide: case LastOp::Kind::CatmullClark: rows += 1; break;
            case LastOp::Kind::AddCharacter: rows += 3; break;
            default: {
                const std::string& k = op.prim.kind;
                rows += k == "Grid" ? 3 : k == "Cylinder" ? 4 : k == "Sphere" ? 3 : 1;
            }
        }
    }
    const float rh = ctx.style.row_height + ctx.style.spacing;
    const float h = rows * rh + ctx.style.padding * 2 + 4;
    const imm::Box r{view.x + 10, view.bottom() - h - 10, 250, h};
    app_.last_op_rect_ = r;
    ctx.shadow(r, 6);
    ctx.fill_rounded(r, imm::with_alpha(ctx.style.panel_bg, 0.96f), 6);
    ctx.begin_region("last_op_panel", r, false);
    const bool open = ctx.collapsing_header(title, true);
    app_.last_op_open_ = open;
    bool changed = false;
    if (open) {
        auto drag_i = [&](const char* label, int* v, int lo, int hi) {
            if (ctx.drag_int(label, v, 0.1f, lo, hi)) changed = true;
        };
        auto drag_f = [&](const char* label, float* v, float lo, float hi, float speed) {
            if (ctx.drag_float(label, v, speed, lo, hi)) changed = true;
        };
        switch (op.kind) {
            case LastOp::Kind::LoopCut:
                drag_i("Number of Cuts", &op.cuts, 1, 100);
                if (op.cuts == 1) drag_f("Factor", &op.factor, -1.0f, 1.0f, 0.01f);
                break;
            case LastOp::Kind::Subdivide: drag_i("Number of Cuts", &op.cuts, 1, 32); break;
            case LastOp::Kind::CatmullClark: drag_i("Levels", &op.levels, 1, 4); break;
            case LastOp::Kind::AddCharacter:
                drag_f("Height", &op.character.height, 0.1f, 100.0f, 0.01f);
                drag_f("Width", &op.character.width, 0.3f, 3.0f, 0.01f);
                drag_f("Depth", &op.character.depth, 0.3f, 3.0f, 0.01f);
                break;
            default: {
                PrimitiveParams& p = op.prim;
                if (p.kind == "Grid") {
                    drag_i("X Subdivisions", &p.x_subdivisions, 1, 500);
                    drag_i("Y Subdivisions", &p.y_subdivisions, 1, 500);
                    drag_f("Size", &p.size, 0.001f, 1e4f, 0.01f);
                } else if (p.kind == "Cylinder") {
                    drag_i("Vertices", &p.segments, 3, 500);
                    drag_f("Radius", &p.radius, 0.001f, 1e4f, 0.01f);
                    drag_f("Depth", &p.depth, 0.001f, 1e4f, 0.01f);
                    if (ctx.checkbox("Cap Fill", &p.caps)) changed = true;
                } else if (p.kind == "Sphere") {
                    drag_i("Segments", &p.segments, 3, 500);
                    drag_i("Rings", &p.rings, 2, 500);
                    drag_f("Radius", &p.radius, 0.001f, 1e4f, 0.01f);
                } else {
                    drag_f("Size", &p.size, 0.001f, 1e4f, 0.01f);
                }
            }
        }
    }
    ctx.end_region();
    // Re-run once the drag settles (each frame while dragging is fine for small meshes).
    if (changed) rerun_last_op_();
}

void MeshToolsPanel::note_slide_finished_(ModalKind kind, float factor) {
    if (kind != ModalKind::EdgeSlide || app_.slide_merge_key_ != "loopcut" || app_.last_op_.kind != LastOp::Kind::LoopCut) return;
    app_.last_op_.factor = factor;
    app_.last_op_.revision_after = app_.mesh_.geometry_revision;
}

void MeshToolsPanel::mirror_mesh_selection_(int a, bool global) {
    auto& md = app_.mesh_;
    if (md.selection.affected_vertices(md.mesh).empty()) { app_.log_warn("Mirror: nothing selected"); return; }
    const glm::vec3 pivot = selection_center(md.mesh, md.selection);
    const glm::mat4 reflect = mirror_plane_matrix(a, global, pivot, app_.mesh_world_());
    static const char* kAxes[] = {"X", "Y", "Z"};
    md.edit(std::string("Mirror ") + kAxes[a], [&](EditMesh& mm, MeshSelection& s) { mirror_selection(mm, s, reflect); });
}

void MeshToolsPanel::bridge_selected_() {
    std::string err;
    bool ok = false;
    EditMesh trial = app_.mesh_.mesh;
    MeshSelection s = app_.mesh_.selection;
    ok = bridge_edge_loops(trial, s, &err);
    if (!ok) { app_.log_warn("Bridge Edge Loops: " + err); return; }
    app_.mesh_.edit("Bridge Edge Loops", [&](EditMesh& mm, MeshSelection& sel) { mm = std::move(trial); sel = s; });
}

void MeshToolsPanel::dissolve_selected_edges_() {
    std::set<Edge> es = app_.mesh_.selection.edges;
    if (app_.mesh_.selection.mode != SelectMode::Edge) {
        const auto vs = app_.mesh_.selection.affected_vertices(app_.mesh_.mesh);
        for (const auto& e : app_.mesh_.mesh.edges()) if (vs.count(e.first) && vs.count(e.second)) es.insert(e);
    }
    size_t skipped = 0;
    app_.mesh_.edit("Dissolve Edges", [&](EditMesh& mm, MeshSelection& s) { dissolve_edges(mm, s, es, true, &skipped); });
    if (skipped) app_.log_warn("Dissolve: skipped " + std::to_string(skipped) + " region(s) that would leave a hole");
}

void MeshToolsPanel::dissolve_selected_faces_() {
    const auto fs = app_.mesh_.selection.affected_faces(app_.mesh_.mesh);
    const MeshTopology t(app_.mesh_.mesh);
    std::set<Edge> interior;
    for (uint32_t e = 0; e < t.edges.size(); ++e) {
        const auto adj = t.faces_of(e);
        if (adj.size() == 2 && fs.count(adj[0]) && fs.count(adj[1])) interior.insert(t.edges[e]);
    }
    size_t skipped = 0;
    app_.mesh_.edit("Dissolve Faces", [&](EditMesh& mm, MeshSelection& s) { dissolve_edges(mm, s, interior, true, &skipped); });
    if (skipped) app_.log_warn("Dissolve: skipped " + std::to_string(skipped) + " region(s) that would leave a hole");
}

} // namespace editor
} // namespace toy
