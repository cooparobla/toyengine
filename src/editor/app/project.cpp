#include "editor/app/project.h"

namespace toy {
namespace editor {

std::string strip_yaml_ext(const std::string& rel) {
    const std::string e = fs::path(rel).extension().string();
    return (e == ".yaml" || e == ".caml") ? rel.substr(0, rel.size() - e.size()) : rel;
}

std::string asset_type_dir(const std::string& rel) {
    const std::string g = fs::path(rel).generic_string();
    if (g.rfind("ui/themes/", 0) == 0) return "ui/themes";
    const size_t slash = g.find('/');
    return slash == std::string::npos ? std::string() : g.substr(0, slash);
}

bool is_scene_folder_file(const std::string& rel) {
    const fs::path p(rel);
    const std::string g = p.generic_string();
    return g.rfind("scenes/", 0) == 0 && p.filename().string().rfind("scene", 0) == 0 &&
           p.parent_path().generic_string() != "scenes" && p.parent_path().filename() != "meshes";
}

bool is_scene_local_file(const std::string& rel) {
    const std::string g = fs::path(rel).generic_string();
    return g.rfind("scenes/", 0) == 0 && g.find("/meshes/") != std::string::npos;
}

std::vector<std::string> asset_tags(const std::string& rel) {
    std::vector<std::string> out;
    if (is_scene_local_file(rel)) return out;
    const std::string type = asset_type_dir(rel);
    if (type.empty()) return out;
    fs::path dir = fs::path(fs::path(rel).generic_string().substr(type.size() + 1)).parent_path();
    if (is_scene_folder_file(rel)) dir = dir.parent_path();
    for (const auto& part : dir) {
        const std::string s = part.generic_string();
        if (!s.empty() && s != ".") out.push_back(s);
    }
    return out;
}

std::string with_asset_tags(const std::string& rel, const std::vector<std::string>& tags) {
    const std::string type = asset_type_dir(rel);
    if (type.empty() || is_scene_local_file(rel)) return rel;
    const fs::path p(rel);
    fs::path out(type);
    for (const auto& t : tags) out /= t;
    if (is_scene_folder_file(rel)) out /= p.parent_path().filename();
    return (out / p.filename()).generic_string();
}

std::string short_ref(const std::string& rel) {
    const std::string type = asset_type_dir(rel);
    if (type.empty() || is_scene_local_file(rel)) return fs::path(rel).generic_string();
    const fs::path p(rel);
    if (is_scene_folder_file(rel)) return "scenes/" + p.parent_path().filename().generic_string() + "/" + p.filename().generic_string();
    return type + "/" + p.filename().generic_string();
}

RefRename RefRename::between(const std::string& from, const std::string& to) {
    RefRename r;
    const std::string f = fs::path(from).generic_string(), t = fs::path(to).generic_string();
    // First rule for a value wins -- even a no-op one: the short form goes first, so moving an
    // untagged asset (whose full path IS its short form) leaves its short references alone.
    std::vector<std::string> seen;
    auto add = [&seen](std::vector<std::pair<std::string, std::string>>& v, const std::string& a, const std::string& b) {
        if (std::find(seen.begin(), seen.end(), a) != seen.end()) return;
        seen.push_back(a);
        if (a != b) v.push_back({a, b});
    };
    if (f.find("meshes/") != std::string::npos) {
        r.mesh_keys = {"mesh_path", "mesh"};
        auto under_meshes = [](const std::string& g) {
            const std::string s = strip_yaml_ext(g);
            if (s.rfind("meshes/", 0) == 0) return s.substr(7);
            const size_t at = s.find("/meshes/");
            return at == std::string::npos ? fs::path(s).filename().string() : s.substr(at + 8);
        };
        add(r.meshes, mesh_ref(f), mesh_ref(t));
        add(r.meshes, under_meshes(f), under_meshes(t));
        return r;
    }
    for (const auto& [a, b] : {std::pair{short_ref(f), short_ref(t)}, std::pair{f, t}}) {
        add(r.paths, a, b);
        add(r.paths, "assets/" + a, "assets/" + b);   // config.yaml's root-relative refs
        add(r.paths, strip_yaml_ext(a), strip_yaml_ext(b));
    }
    return r;
}

std::vector<std::string> RefRename::needles() const {
    std::vector<std::string> out;
    for (const auto& p : paths) out.push_back(p.first);
    for (const auto& m : meshes) out.push_back(m.first);
    return out;
}

int RefRename::apply_(Node& n, const std::string* key) const {
    int changed = 0;
    if (n.is_string()) {
        const std::string v = n.get_value<std::string>();
        for (const auto& p : paths) {
            if (v == p.first) { n = Node(p.second); return 1; }
        }
        if (key && std::find(mesh_keys.begin(), mesh_keys.end(), *key) != mesh_keys.end()) {
            for (const auto& m : meshes) {
                if (v == m.first) { n = Node(m.second); return 1; }
            }
        }
    } else if (n.is_mapping()) {
        for (auto& kv : n.as_map()) {
            const std::string k = kv.first.is_string() ? kv.first.get_value<std::string>() : std::string();
            changed += apply_(kv.second, &k);
        }
    } else if (n.is_sequence()) {
        for (auto& item : n.as_seq()) changed += apply_(item, key);
    }
    return changed;
}

bool Project::valid() const { std::error_code ec; return fs::is_directory(assets(), ec) || !project_file().empty(); }

bool Project::has_assets() const { std::error_code ec; return fs::is_directory(assets(), ec); }

std::string Project::name() const {
    const fs::path r = root_.has_filename() ? root_ : root_.parent_path();   // "/x/y/" -> "y"
    return r.filename().string();
}

fs::path Project::find_project_file(const fs::path& root) {
    std::error_code ec;
    std::vector<fs::path> found;
    for (auto it = fs::directory_iterator(root, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        if (it->is_regular_file(ec) && it->path().extension() == ".toy") found.push_back(it->path());
    }
    std::sort(found.begin(), found.end());
    return found.empty() ? fs::path() : found.front();
}

Node Project::load_toy(const fs::path& path) {
    try { if (auto n = coopa::yaml::try_load_document(path)) return *n; } catch (...) {}
    return Node::mapping();
}

Node Project::default_toy() {
    Node toy = Node::mapping();
    toy["format"] = Node(std::string("toyproject"));
    toy["version"] = Node(int64_t(1));
    return toy;
}

std::string Project::relative(const fs::path& p) const {
    auto under = [&](const fs::path& base) -> std::string {
        std::error_code ec;
        const std::string s = fs::relative(p, base, ec).generic_string();
        return ec || s.empty() || s.rfind("..", 0) == 0 ? std::string() : s;
    };
    if (std::string s = under(assets()); !s.empty()) return s;
    if (!is_engine()) if (std::string s = under(engine_assets()); !s.empty()) return s;
    return p.generic_string();
}

fs::path Project::absolute(const std::string& rel) const {
    const fs::path p(rel);
    if (p.is_absolute()) return p;
    const fs::path mine = assets() / p;
    if (exists_(mine)) return mine;
    const fs::path theirs = engine_assets() / p;
    if (!is_engine() && exists_(theirs)) return theirs;
    // By name, wherever its tag folders put it (`materials/brick` -> materials/metal/brick.yaml).
    if (auto found = coopa::asset::AssetIndex::find(assets(), rel)) return *found;
    if (!is_engine()) if (auto found = coopa::asset::AssetIndex::find(engine_assets(), rel)) return *found;
    return mine;
}

bool Project::is_engine() const {
    std::error_code ec;
    return fs::equivalent(root_, fs::path(ROOT_DIR), ec);
}

bool Project::is_engine_path(const fs::path& abs) const {
    if (is_engine() || abs.empty()) return false;
    const std::string s = fs::path(abs).lexically_normal().generic_string();
    const std::string base = engine_assets().lexically_normal().generic_string() + "/";
    return s.rfind(base, 0) == 0;
}

const std::vector<std::string>& Project::list_engine(const std::string& dir, const std::string& ext) {
    static const std::vector<std::string> none;
    if (is_engine()) return none;
    const std::string key = "engine|" + dir + "|" + ext;
    auto it = cache_.find(key);
    if (it != cache_.end()) return it->second;
    // Shadowed by NAME, not path: the project's materials/brick.yaml is what `materials/brick`
    // resolves to even when toyengine's sits in a tag folder (materials/building/brick.yaml).
    std::vector<std::string> mine;
    for (const auto& rel : list(dir, ext)) mine.push_back(short_ref(rel));
    std::sort(mine.begin(), mine.end());
    std::vector<std::string> out;
    for (const auto& rel : scan_(engine_assets(), dir, ext)) {
        if (!std::binary_search(mine.begin(), mine.end(), short_ref(rel))) out.push_back(rel);
    }
    return cache_[key] = out;
}

const std::vector<std::string>& Project::list(const std::string& dir, const std::string& ext) {
    const std::string key = dir + "|" + ext;
    auto it = cache_.find(key);
    if (it != cache_.end()) return it->second;
    return cache_[key] = scan_(assets(), dir, ext);
}

void Project::refresh() {
    cache_.clear();
    clip_referrers_.clear();
    clip_referrers_built_ = false;
    coopa::asset::AssetIndex::invalidate();
}

fs::path Project::resolve_clip_ref(const fs::path& declaring_doc, const std::string& ref) const {
    // The same two-step AssetSource::resolve() does: the declaring document's own folder first
    // (so a scene can keep a private copy of a clip the project otherwise shares), then the
    // project's assets/. resolve_variant() collapses the spellings that name one file —
    // `animations/x/y.yaml`, `.caml`, and the extension-stripped `animations/x/y` — onto it.
    std::error_code ec;
    const fs::path local = declaring_doc.parent_path() / ref;
    if (coopa::yaml::document_exists(local)) return fs::weakly_canonical(coopa::yaml::resolve_variant(local), ec);
    const fs::path shared = assets() / ref;
    if (coopa::yaml::document_exists(shared)) return fs::weakly_canonical(coopa::yaml::resolve_variant(shared), ec);
    // Last, as AssetSource does: by name under the asset root, which is what makes an
    // extension-less `animations/hero/walk` (or one whose folder has since been re-tagged)
    // name the same file as the path spelt in full. Under-reporting a referrer is the one
    // failure this index must not have.
    if (auto found = coopa::asset::AssetIndex::find_in({assets().string()}, ref)) {
        return fs::weakly_canonical(*found, ec);
    }
    return fs::weakly_canonical(shared, ec);
}

namespace {

/** @brief Every `states[].clip` of every Animator anywhere in `n`. */
void collect_animator_clips(const Node& n, std::vector<std::string>& out) {
    if (n.is_mapping()) {
        if (component_type(n) == "Animator" && n.contains("states") && n.at("states").is_sequence()) {
            for (const Node& st : n.at("states").as_seq()) {
                if (!st.is_mapping() || !st.contains("clip") || !st.at("clip").is_string()) continue;
                out.push_back(st.at("clip").get_value<std::string>());
            }
        }
        for (const auto& kv : n.as_map()) collect_animator_clips(kv.second, out);
    } else if (n.is_sequence()) {
        for (const Node& item : n.as_seq()) collect_animator_clips(item, out);
    }
}

} // namespace

void Project::build_clip_referrers_() {
    clip_referrers_.clear();
    clip_referrers_built_ = true;
    std::error_code ec;
    for (auto e = fs::recursive_directory_iterator(assets(), ec); e != fs::recursive_directory_iterator(); e.increment(ec)) {
        if (ec) break;
        if (!e->is_regular_file() || e->path().extension() != ".yaml") continue;   // .caml is a packaged copy
        std::string text;
        {
            std::ifstream in(e->path(), std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        // Only a document mentioning an Animator can name a clip; this skips the asset tree—s
        // bulk (meshes above all) without parsing it.
        if (text.find("Animator") == std::string::npos) continue;
        std::vector<std::string> refs;
        try {
            collect_animator_clips(coopa::yaml::load_document(e->path()), refs);
        } catch (...) {
            continue;   // An unparsable file is left alone; the engine can't load it either.
        }
        const std::string who = relative(e->path());
        for (const std::string& ref : refs) {
            std::vector<std::string>& list = clip_referrers_[resolve_clip_ref(e->path(), ref).string()];
            if (std::find(list.begin(), list.end(), who) == list.end()) list.push_back(who);
        }
    }
    for (auto& [key, list] : clip_referrers_) {
        (void)key;
        std::sort(list.begin(), list.end());
    }
}

namespace {

bool component_has_rig(const Node& c, const std::string& rig_rel) {
    return c.contains("rig") && c.at("rig").is_string() && c.at("rig").get_value<std::string>() == rig_rel;
}

/** @brief Does `obj`'s OWN components include a Rig pointing at `rig_rel`? */
bool object_has_matching_rig(const Node& obj, const std::string& rig_rel) {
    if (!obj.contains("components") || !obj.at("components").is_sequence()) return false;
    for (const Node& c : obj.at("components").as_seq()) {
        if (component_type(c) == "Rig" && component_has_rig(c, rig_rel)) return true;
    }
    return false;
}

bool rename_str_field(Node& c, const char* key, const std::string& from, const std::string& to) {
    if (!c.contains(key) || !c.at(key).is_string() || c.at(key).get_value<std::string>() != from) return false;
    c[key] = Node(to);
    return true;
}

/** @brief FootIK's Leg: [thigh, shin, foot] or {thigh, shin, foot, pole, front}. */
int rename_leg(Node& n, const std::string& from, const std::string& to) {
    int changed = 0;
    if (n.is_sequence()) {
        for (size_t i = 0; i < n.size() && i < 3; ++i) {
            if (n[i].is_string() && n[i].get_value<std::string>() == from) { n[i] = Node(to); ++changed; }
        }
    } else if (n.is_mapping()) {
        for (const char* k : {"thigh", "shin", "foot"}) changed += rename_str_field(n, k, from, to) ? 1 : 0;
    }
    return changed;
}

/**
 * @brief Rewrites one component's bone-name field(s) for the six rig-aware types. Each may
 * carry its OWN `rig:` field (TwoBoneIK/ChainIK/LookAtIK/BoneAttachment can live on a different
 * object than the Rig they drive) -- honoured exactly when present; when absent, resolved like
 * the runtime resolves it, via the nearest ANCESTOR Rig (`ancestor_rig_matches`, true exactly
 * when some ancestor -- or this object itself -- carries a matching Rig component). FootIK and
 * Ragdoll have no `rig:` field at all today, so they are always ancestor-resolved.
 */
int rename_in_component(Node& c, const std::string& rig_rel, const std::string& from, const std::string& to, bool ancestor_rig_matches) {
    const std::string type = component_type(c);
    const bool has_own_rig = c.contains("rig") && c.at("rig").is_string();
    const bool rig_matches = has_own_rig ? component_has_rig(c, rig_rel) : ancestor_rig_matches;
    if (!rig_matches) return 0;
    if (type == "TwoBoneIK") {
        return rename_str_field(c, "upper", from, to) + rename_str_field(c, "lower", from, to) + rename_str_field(c, "end", from, to);
    }
    if (type == "ChainIK") return rename_str_field(c, "root", from, to) + rename_str_field(c, "tip", from, to);
    if (type == "LookAtIK" || type == "BoneAttachment") return rename_str_field(c, "bone", from, to) ? 1 : 0;
    if (type == "FootIK") {
        int changed = rename_str_field(c, "pelvis", from, to) ? 1 : 0;
        for (const char* key : {"left", "right"}) if (c.contains(key)) changed += rename_leg(c[key], from, to);
        if (c.contains("legs") && c.at("legs").is_sequence()) for (Node& leg : c["legs"].as_seq()) changed += rename_leg(leg, from, to);
        return changed;
    }
    if (type == "Ragdoll") {
        if (!c.contains("bones") || !c.at("bones").is_sequence()) return 0;
        int changed = 0;
        for (Node& bn : c["bones"].as_seq()) changed += rename_str_field(bn, "bone", from, to) ? 1 : 0;
        return changed;
    }
    return 0;
}

/**
 * @brief Walks one object node (and its children), rewriting every bone-name field that
 * addresses `rig_rel`, and collecting every SkeletalAnimator state's clip path on an object
 * whose Rig matches (rewritten separately, one clip file at a time -- see the caller).
 */
void walk_object(Node& obj, const std::string& rig_rel, const std::string& from, const std::string& to, int& changed,
                 std::vector<std::string>& clip_refs, std::vector<std::string>& mesh_refs, bool ancestor_rig_matches) {
    if (!obj.is_mapping()) return;
    const bool rig_here = ancestor_rig_matches || object_has_matching_rig(obj, rig_rel);
    if (obj.contains("components") && obj.at("components").is_sequence()) {
        for (Node& c : obj["components"].as_seq()) {
            changed += rename_in_component(c, rig_rel, from, to, rig_here);
            // A skin under the rig: its `bones:` list names bones, and so do the vertex groups
            // of the mesh file it draws (rewritten separately -- see the caller).
            if (rig_here && component_type(c) == "SkinnedMeshRenderer") {
                if (c.contains("bones") && c.at("bones").is_sequence()) {
                    for (Node& b : c["bones"].as_seq()) {
                        if (b.is_string() && b.get_value<std::string>() == from) { b = Node(to); ++changed; }
                    }
                }
                if (c.contains("mesh_path") && c.at("mesh_path").is_string()) {
                    mesh_refs.push_back(c.at("mesh_path").get_value<std::string>());
                }
            }
            if (rig_here && component_type(c) == "SkeletalAnimator" && c.contains("states") && c.at("states").is_sequence()) {
                for (const Node& st : c.at("states").as_seq()) {
                    if (st.contains("clip") && st.at("clip").is_string()) clip_refs.push_back(st.at("clip").get_value<std::string>());
                }
            }
        }
    }
    if (obj.contains("children") && obj.at("children").is_sequence()) {
        for (Node& ch : obj["children"].as_seq()) walk_object(ch, rig_rel, from, to, changed, clip_refs, mesh_refs, rig_here);
    }
}

/**
 * @brief Renames vertex group `from` to `to` in a mesh document's per-vertex `weights:` maps.
 *
 * A mesh that already has a group named `to` is left alone: merging two groups is a weight
 * edit, not a rename.
 *
 * @return How many vertices' maps changed.
 */
int rename_group_in_mesh(Node& root, const std::string& from, const std::string& to) {
    if (!root.is_mapping() || !root.contains("weights") || !root.at("weights").is_sequence()) return 0;
    for (const Node& per_vertex : root.at("weights").as_seq()) {
        if (per_vertex.is_mapping() && per_vertex.contains(to)) return 0;
    }
    int changed = 0;
    for (Node& per_vertex : root["weights"].as_seq()) {
        if (!per_vertex.is_mapping() || !per_vertex.contains(from)) continue;
        Node renamed = Node::mapping();
        for (const auto& kv : per_vertex.as_map()) {
            const std::string key = kv.first.get_value<std::string>();
            renamed[key == from ? to : key] = kv.second;
        }
        per_vertex = std::move(renamed);
        ++changed;
    }
    return changed;
}

/** @brief Every bone track named `from` in a SkeletalClip-shaped YAML document, renamed to `to`. */
int rename_bone_in_clip(Node& root, const std::string& from, const std::string& to) {
    if (!root.contains("clip") || !root.at("clip").contains("bones") || !root.at("clip").at("bones").is_sequence()) return 0;
    int changed = 0;
    for (Node& bn : root["clip"]["bones"].as_seq()) {
        if (bn.contains("bone") && bn.at("bone").is_string() && bn.at("bone").get_value<std::string>() == from) {
            bn["bone"] = Node(to);
            ++changed;
        }
    }
    const Node& rm = root.contains("clip") ? root.at("clip") : root;
    if (rm.contains("root_motion") && rm.at("root_motion").contains("bone") && rm.at("root_motion").at("bone").is_string() &&
        rm.at("root_motion").at("bone").get_value<std::string>() == from) {
        root["clip"]["root_motion"]["bone"] = Node(to);
        ++changed;
    }
    return changed;
}

} // namespace

int Project::rename_rig_bone_everywhere(const std::string& rig_rel_path, const std::string& from, const std::string& to,
                                        std::vector<fs::path>* renamed_meshes) {
    int files_changed = 0;
    std::set<std::string> clip_refs_rel;   // deduped: several states/rigs can share one clip file
    std::set<std::string> mesh_files;      // deduped: several skins can draw one mesh file
    std::error_code ec;
    for (auto e = fs::recursive_directory_iterator(assets(), ec); e != fs::recursive_directory_iterator(); e.increment(ec)) {
        if (ec) break;
        if (!e->is_regular_file() || e->path().extension() != ".yaml") continue;
        std::string text;
        {
            std::ifstream in(e->path(), std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        // Only a document mentioning the bone name, OR the rig's own path, could possibly
        // reference it -- skips the asset tree's bulk (meshes, textures, materials) without
        // parsing it. The rig-path half matters because a scene/object file's ONLY connection
        // to the bone can be indirect: it names the RIG (so its SkeletalAnimator's clip paths
        // get collected below), while the bone name itself lives only in the separate clip file.
        if (text.find(from) == std::string::npos && text.find(rig_rel_path) == std::string::npos) continue;
        Node doc;
        try {
            doc = coopa::yaml::load_document(e->path());
        } catch (...) {
            continue;   // an unparsable file is left alone; the engine can't load it either
        }
        int changed = 0;
        std::vector<std::string> refs;
        std::vector<std::string> meshes;
        if (doc.contains("scene") && doc.at("scene").contains("root_objects") && doc.at("scene").at("root_objects").is_sequence()) {
            for (Node& obj : doc["scene"]["root_objects"].as_seq()) walk_object(obj, rig_rel_path, from, to, changed, refs, meshes, false);
        } else if (doc.contains("object")) {
            walk_object(doc["object"], rig_rel_path, from, to, changed, refs, meshes, false);
        }
        for (const std::string& r : refs) clip_refs_rel.insert(resolve_clip_ref(e->path(), r).string());
        // A mesh key resolves beside the declaring document first, then against the project.
        for (const std::string& key : meshes) {
            const fs::path local = e->path().parent_path() / "meshes" / (key + ".yaml");
            const fs::path shared = assets() / "meshes" / (key + ".yaml");
            if (coopa::yaml::document_exists(local)) mesh_files.insert(local.string());
            else if (coopa::yaml::document_exists(shared)) mesh_files.insert(shared.string());
        }
        if (changed > 0) {
            try {
                coopa::yaml::save_document(e->path(), doc);
                ++files_changed;
            } catch (...) {
                // Leave the in-memory rewrite unsaved rather than risk a half-written file.
            }
        }
    }
    for (const std::string& clip_path_str : clip_refs_rel) {
        const fs::path clip_path(clip_path_str);
        if (!coopa::yaml::document_exists(clip_path)) continue;
        try {
            Node clip_doc = coopa::yaml::load_document(clip_path);
            if (rename_bone_in_clip(clip_doc, from, to) > 0) {
                coopa::yaml::save_document(clip_path, clip_doc);
                ++files_changed;
            }
        } catch (...) {
            // Same: an unparsable or unwritable clip is left alone.
        }
    }
    for (const std::string& mesh_path_str : mesh_files) {
        const fs::path mesh_path(mesh_path_str);
        if (rename_mesh_vertex_group(mesh_path, from, to)) {
            ++files_changed;
            if (renamed_meshes) renamed_meshes->push_back(mesh_path);
        }
    }
    refresh();
    return files_changed;
}

bool Project::rename_mesh_vertex_group(const fs::path& mesh_path, const std::string& from, const std::string& to) {
    try {
        if (!coopa::yaml::document_exists(mesh_path)) return false;
        Node mesh_doc = coopa::yaml::load_document(mesh_path);
        if (rename_group_in_mesh(mesh_doc, from, to) == 0) return false;
        coopa::yaml::save_document(mesh_path, mesh_doc);
        return true;
    } catch (...) {
        return false;   // an unparsable or unwritable mesh is left alone
    }
}

std::vector<std::string> Project::repoint_clip_refs(const std::vector<std::string>& docs,
                                                    const std::string& from, const std::string& to) {
    std::vector<std::string> changed;
    const RefRename rename = RefRename::between(from, to);
    if (rename.empty()) return changed;
    for (const std::string& rel : docs) {
        const fs::path path = assets() / rel;
        try {
            Node doc = coopa::yaml::load_document(path);
            if (rename.apply(doc) == 0) continue;
            coopa::yaml::save_document(path, doc);
            changed.push_back(rel);
        } catch (...) {
            // An unparsable file is left alone; the engine can't load it either.
        }
    }
    refresh();
    return changed;
}

const std::vector<std::string>& Project::clip_referrers(const fs::path& clip_path) {
    if (!clip_referrers_built_) build_clip_referrers_();
    static const std::vector<std::string> none;
    std::error_code ec;
    auto it = clip_referrers_.find(fs::weakly_canonical(coopa::yaml::resolve_variant(clip_path), ec).string());
    return it == clip_referrers_.end() ? none : it->second;
}

std::vector<std::string> Project::rename_asset(const std::string& from, const std::string& to) {
    const fs::path src = absolute(from), dst = assets() / to;
    std::error_code ec;
    std::vector<RefRename> renames;
    const bool scene_dir = is_scene_folder_file(from) && is_scene_folder_file(to) &&
                           fs::path(from).parent_path() != fs::path(to).parent_path();
    if (scene_dir) {
        // The folder is the scene: move it, then (if the file name changed too) the file.
        const fs::path sdir = src.parent_path(), ddir = dst.parent_path();
        if (fs::exists(ddir, ec)) throw std::runtime_error(relative(ddir) + " already exists");
        fs::create_directories(ddir.parent_path());
        fs::rename(sdir, ddir);
        if (src.filename() != dst.filename()) fs::rename(ddir / src.filename(), dst);
        const std::string fdir = fs::path(from).parent_path().generic_string(), tdir = fs::path(to).parent_path().generic_string();
        for (auto e = fs::recursive_directory_iterator(ddir, ec); !ec && e != fs::recursive_directory_iterator(); e.increment(ec)) {
            if (!e->is_regular_file()) continue;
            const std::string inner = fs::relative(e->path(), ddir, ec).generic_string();
            if (inner.find("meshes/") != std::string::npos) continue;   // scene-local: found from the scene's folder
            const std::string was = fdir + "/" + (e->path().filename() == dst.filename() ? src.filename().generic_string() : inner);
            renames.push_back(RefRename::between(was, tdir + "/" + inner));
        }
    } else {
        if (fs::exists(dst, ec) && !fs::equivalent(src, dst, ec)) throw std::runtime_error(to + " already exists");
        fs::create_directories(dst.parent_path());
        fs::rename(src, dst);
        if (from.find("meshes/") != std::string::npos) {
            const fs::path lod_src = src.parent_path() / (src.stem().string() + ".lod" + src.extension().string());
            if (fs::exists(lod_src, ec)) {
                fs::rename(lod_src, dst.parent_path() / (dst.stem().string() + ".lod" + dst.extension().string()), ec);
            }
        }
        renames.push_back(RefRename::between(from, to));
    }
    coopa::asset::AssetIndex::invalidate();
    renames.erase(std::remove_if(renames.begin(), renames.end(), [](const RefRename& r) { return r.empty(); }), renames.end());
    std::vector<std::string> rewritten;
    if (renames.empty()) { refresh(); return rewritten; }
    std::vector<std::string> needles;
    bool mesh = false;
    for (const auto& r : renames) {
        for (const auto& n : r.needles()) needles.push_back(n);
        mesh |= !r.meshes.empty();
    }
    // A scene-local mesh (scenes/<s>/meshes/x.yaml) is only visible to its own scene's files;
    // a global one is shadowed in any directory that has its own meshes/<name>.yaml.
    const std::string g = fs::path(from).generic_string();
    const bool local_mesh = mesh && g.rfind("meshes/", 0) != 0;
    const fs::path scan_root = local_mesh ? assets() / g.substr(0, g.find("/meshes/")) : assets();
    const std::string mesh_name = mesh ? mesh_ref(from) : std::string();
    for (auto e = fs::recursive_directory_iterator(scan_root, ec); e != fs::recursive_directory_iterator(); e.increment(ec)) {
        if (ec) break;
        if (!e->is_regular_file() || e->path().extension() != ".yaml") continue;   // .caml is a packaged copy
        if (mesh && !local_mesh && e->path().parent_path() != assets() &&
            fs::exists(e->path().parent_path() / "meshes" / (mesh_name + ".yaml"), ec)) continue;
        // Mesh files are large and only refer to other meshes in `lods:`.
        const bool in_meshes = fs::path(relative(e->path())).generic_string().rfind("meshes/", 0) == 0 ||
                               e->path().parent_path().filename() == "meshes";
        if (in_meshes && !mesh) continue;
        std::string text;
        {
            std::ifstream in(e->path(), std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        if (in_meshes && text.find("lods:") == std::string::npos) continue;
        if (std::none_of(needles.begin(), needles.end(), [&](const std::string& n) { return text.find(n) != std::string::npos; })) continue;
        try {
            Node doc = coopa::yaml::load_document(e->path());
            int changed = 0;
            for (const auto& r : renames) changed += r.apply(doc);
            if (changed == 0) continue;
            coopa::yaml::save_document(e->path(), doc);
            rewritten.push_back(relative(e->path()));
        } catch (...) {
            // An unparsable file is left alone; the engine can't load it either.
        }
    }
    refresh();
    return rewritten;
}

fs::path Project::prefs_path() {
    const char* home = std::getenv("HOME");
    return fs::path(home ? home : ".") / ".toyengine_editor.yaml";
}

Node Project::load_prefs() {
    try { if (auto n = coopa::yaml::try_load_document(prefs_path())) return *n; } catch (...) {}
    return Node::mapping();
}

std::vector<std::string> Project::recent_projects() {
    std::vector<std::string> out;
    const Node prefs = load_prefs();
    if (prefs.contains("recent_projects")) {
        for (const auto& r : prefs.at("recent_projects").as_seq()) if (r.is_string()) out.push_back(r.get_value<std::string>());
    }
    return out;
}

void Project::remember(const fs::path& root) {
    Node prefs = load_prefs();
    std::vector<std::string> recent = recent_projects();
    const std::string s = fs::absolute(root).lexically_normal().string();
    recent.erase(std::remove(recent.begin(), recent.end(), s), recent.end());
    recent.insert(recent.begin(), s);
    if (recent.size() > 8) recent.resize(8);
    Node seq = Node::sequence();
    for (const auto& r : recent) seq.as_seq().push_back(Node(r));
    prefs["recent_projects"] = seq;
    save_prefs(prefs);
}

Project Project::create(const fs::path& root) {
    Project p(root);
    std::error_code ec;
    fs::create_directories(root, ec);
    if (p.project_file().empty()) {
        const std::string n = p.name().empty() ? std::string("project") : p.name();
        coopa::yaml::save_document(root / (n + ".toy"), default_toy());
    }
    for (const char* d : {"scenes/main", "objects", "meshes", "materials", "physics_materials", "textures", "ui"}) {
        fs::create_directories(p.assets() / d, ec);
    }
    auto write_if_missing = [&](const fs::path& path, const Node& node) {
        if (!fs::exists(path, ec)) coopa::yaml::save_document(path, node);
    };
    // config.yaml: the engine's own (ROOT_DIR/assets/config.yaml) -- only the window title and
    // the default scene are this project's. Paths it names that the project lacks (the palette)
    // resolve to the engine's assets/.
    if (!fs::exists(p.config_path(), ec)) {
        coopa::yaml::save_document(p.config_path(), default_config(p.name().empty() ? std::string("toyengine") : p.name()));
    }

    write_if_missing(p.assets() / "meshes" / "cube.yaml", mesh_to_node(make_cube()));
    write_if_missing(p.assets() / "meshes" / "plane.yaml", mesh_to_node(make_plane(1.0f)));
    write_if_missing(p.assets() / "meshes" / "sphere.yaml", mesh_to_node(make_uv_sphere()));

    Node mat = Node::mapping();
    mat["albedo"] = make_color(glm::vec3(0.8f));
    mat["metallic"] = make_float(0.0);
    mat["roughness"] = make_float(0.6);
    write_if_missing(p.assets() / "materials" / "default.yaml", mat);

    Node phys = Node::mapping();
    phys["dynamic_friction"] = make_float(0.6);
    phys["static_friction"] = make_float(0.7);
    phys["restitution"] = make_float(0.1);
    write_if_missing(p.assets() / "physics_materials" / "default.yaml", phys);

    write_if_missing(p.assets() / "scenes" / "main" / "scene.yaml", default_scene_node("main"));
    return Project(root);
}

Node Project::default_config(const std::string& title) {
    Node cfg = Node::mapping();
    try {
        if (auto n = coopa::yaml::try_load_document(fs::path(ROOT_DIR) / "assets" / "config.yaml"); n && n->is_mapping()) cfg = *n;
    } catch (...) {}
    auto section = [&](const char* name) -> Node& {
        if (!cfg.contains(name) || !cfg[name].is_mapping()) cfg[name] = Node::mapping();
        return cfg[name];
    };
    section("window")["title"] = Node(title);
    section("scene")["default_scene"] = Node(std::string("assets/scenes/main/scene.yaml"));
    // A game should not write a screenshot every time it quits (the engine repo's own config
    // keeps it on: its tests and capture workflow rely on it).
    section("output")["save_on_exit"] = Node(false);
    return cfg;
}

Node Project::default_scene_node(const std::string& name) {
    auto obj = [](const std::string& n, glm::vec3 pos, glm::vec3 rot, glm::vec3 scl) {
        Node o = Node::mapping();
        o["name"] = Node(n);
        o["active"] = Node(true);
        Node comps = Node::sequence();
        Node t = Node::mapping();
        t["type"] = Node(std::string("Transform"));
        t["position"] = make_vec3(pos);
        t["rotation"] = make_vec3(rot);
        t["scale"] = make_vec3(scl);
        comps.as_seq().push_back(t);
        o["components"] = comps;
        o["children"] = Node::sequence();
        return o;
    };
    Node roots = Node::sequence();
    Node cam = obj("camera", {6.0f, -6.0f, 4.5f}, {63.0f, 0.0f, 45.0f}, glm::vec3(1.0f));
    Node c = Node::mapping();
    c["type"] = Node(std::string("Camera"));
    c["main"] = Node(true);
    c["projection"] = Node(std::string("Perspective"));
    c["fov"] = make_float(50.0);
    cam["components"].as_seq().push_back(c);
    roots.as_seq().push_back(cam);

    Node sun = obj("sun", glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f));
    Node l = Node::mapping();
    l["type"] = Node(std::string("DirectionalLight"));
    l["direction"] = make_vec3({-0.35f, -0.45f, -0.82f});
    l["color"] = make_color({1.0f, 0.97f, 0.9f});
    l["intensity"] = make_float(1.0);
    l["cast_shadows"] = Node(true);
    sun["components"].as_seq().push_back(l);
    roots.as_seq().push_back(sun);

    Node ground = obj("ground", glm::vec3(0.0f), glm::vec3(0.0f), {8.0f, 8.0f, 1.0f});
    Node gm = Node::mapping();
    gm["type"] = Node(std::string("MeshRenderer"));
    gm["mesh_path"] = Node(std::string("plane"));
    gm["material"] = Node(std::string("materials/default"));
    ground["components"].as_seq().push_back(gm);
    roots.as_seq().push_back(ground);

    Node cube = obj("cube", {0.0f, 0.0f, 0.5f}, glm::vec3(0.0f), glm::vec3(1.0f));
    Node cm = Node::mapping();
    cm["type"] = Node(std::string("MeshRenderer"));
    cm["mesh_path"] = Node(std::string("cube"));
    Node inline_mat = Node::mapping();
    inline_mat["albedo"] = make_color({0.85f, 0.45f, 0.25f});
    inline_mat["roughness"] = make_float(0.5);
    cm["material"] = inline_mat;
    cube["components"].as_seq().push_back(cm);
    roots.as_seq().push_back(cube);

    Node scene = Node::mapping();
    scene["scene_name"] = Node(name);
    scene["root_objects"] = roots;
    Node doc = Node::mapping();
    doc["scene"] = scene;
    return doc;
}

std::vector<std::string> Project::scan_(const fs::path& root, const std::string& dir, const std::string& ext) {
    std::vector<std::string> out;
    std::error_code ec;
    const fs::path base = dir.empty() ? root : root / dir;
    if (fs::is_directory(base, ec)) {
        for (auto e = fs::recursive_directory_iterator(base, ec); e != fs::recursive_directory_iterator(); e.increment(ec)) {
            if (ec) break;
            if (!e->is_regular_file()) continue;
            const std::string fe = e->path().extension().string();
            const std::string fname = e->path().filename().string();
            if (fname.find(".lod.") != std::string::npos) continue;   // sidecars aren't meshes
            if (!ext.empty() && fe != ext && !(ext == ".yaml" && fe == ".caml")) continue;
            out.push_back(fs::relative(e->path(), root, ec).generic_string());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::string> Project::scene_files_(const std::vector<std::string>& files) {
    std::vector<std::string> out;
    for (const auto& p : files) {
        const std::string f = fs::path(p).filename().string();
        if (fs::path(p).parent_path().filename() == "meshes") continue;
        if (f.rfind("scene", 0) == 0 || fs::path(p).parent_path() == "scenes") out.push_back(p);
    }
    return out;
}

bool Project::exists_(const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec) || coopa::yaml::document_exists(p);
}

} // namespace editor
} // namespace toy
