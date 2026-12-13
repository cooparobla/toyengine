#include <toyengine/instance/instance_painter_system.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <set>

#include <coopa/scene/scene.h>
#include <coopa/yaml/document.h>
#include <gfxcoopa/engine/components/camera_component.h>
#include <gfxcoopa/engine/data/mesh.h>
#include <physxcoopa/components/box_collider.h>
#include <physxcoopa/components/capsule_collider.h>
#include <physxcoopa/components/mesh_collider.h>
#include <physxcoopa/components/sphere_collider.h>
#include <physxcoopa/system/physics_system.h>

#include <toyengine/instance/impostor.h>
#include <toyengine/particles/terrain_scatter.h>
#include <toyengine/scene/runtime_object.h>

namespace toy {
namespace instance {

namespace {

using coopa::scene::SceneObject;
using coopa::scene::TransformComponent;

/// Lines already logged, so a broken prototype warns once rather than once a frame.
std::set<std::string>& logged_lines() {
    static std::set<std::string> lines;
    return lines;
}

/** @brief A painter's batch-key seed, from its SET (stable across component rebuilds). */
std::uint64_t painter_key_of(const InstancePainter& p) {
    const std::uint64_t uid = p.data ? p.data->uid() : 1ull;
    return (uid * 0x9E3779B97F4A7C15ull) | 1ull;
}

std::uint64_t batch_key(std::uint64_t painter, ChunkCoord c, std::uint16_t proto, std::uint32_t part) {
    const std::uint64_t coord = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.x)) << 32) |
                                static_cast<std::uint32_t>(c.y);
    std::uint64_t k = painter ^ (coord * 0xC2B2AE3D27D4EB4Full) ^
                      ((static_cast<std::uint64_t>(proto) << 40) + (static_cast<std::uint64_t>(part) << 24) + 1ull);
    return k == 0 ? 1ull : k;
}

/** @brief A prototype's impostor batch key: its own, apart from every mesh part's. */
std::uint64_t impostor_batch_key(std::uint64_t painter, ChunkCoord c, std::uint16_t proto) {
    const std::uint64_t k = batch_key(painter, c, proto, 0) ^ 0xA24BAED4963EE407ull;
    return k == 0 ? 1ull : k;
}

/** @brief FNV-1a over `bytes`, continuing from `hash`. */
std::uint64_t fnv1a(const void* bytes, std::size_t count, std::uint64_t hash = 0xcbf29ce484222325ull) {
    const auto* p = static_cast<const unsigned char*>(bytes);
    for (std::size_t i = 0; i < count; ++i) {
        hash ^= p[i];
        hash *= 0x100000001b3ull;
    }
    return hash;
}

/**
 * @brief Reads one part's geometry back off disk for the baker.
 *
 * A loaded mesh keeps nothing on the CPU, so the file its handle names is parsed again, through
 * the same `Mesh::build_cpu()` the renderer's copy came from.
 *
 * @param part The prototype part.
 * @param out  Receives positions, normals and the full-detail triangles.
 * @return False when the mesh has no file behind it (a mesh made at runtime) or it cannot be read.
 */
bool read_part_geometry(const InstancePrototype::Part& part, ImpostorPart& out) {
    using coopa::gfx::engine::data::Mesh;
    using coopa::gfx::engine::data::MeshCpuData;
    if (part.proxy == nullptr || !part.proxy->get_mesh().is_valid()) return false;
    try {
        const auto node = coopa::yaml::try_load_document(part.proxy->get_mesh().id().path());
        if (!node) return false;
        const MeshCpuData cpu = Mesh::build_cpu(*node);
        out.positions.reserve(cpu.vertices.size());
        out.normals.reserve(cpu.vertices.size());
        for (const auto& v : cpu.vertices) {
            out.positions.push_back(v.position);
            out.normals.push_back(v.normal);
        }
        // Level 0 only: the index buffer carries every level of detail after it.
        std::size_t first = 0, count = cpu.indices.size();
        std::int64_t offset = 0;
        if (!cpu.lods.empty()) {
            first = cpu.lods[0].first_index;
            count = cpu.lods[0].index_count;
            offset = cpu.lods[0].vertex_offset;
        }
        if (first + count > cpu.indices.size()) return false;
        out.indices.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            out.indices.push_back(static_cast<std::uint32_t>(static_cast<std::int64_t>(cpu.indices[first + i]) + offset));
        }
    } catch (const std::exception&) {
        return false;
    }
    return !out.indices.empty();
}

} // namespace

void InstancePainterSystem::log_once_(const std::string& line) {
    if (!logged_lines().insert(line).second) return;
    std::cerr << line << "\n";
}

void InstancePainterSystem::execute(coopa::scene::Scene& scene, const coopa::scene::FrameContext&) {
    const auto painters = scene.get_components<InstancePainter>();
    physics_dirty_ = false;

    // Painters that went away take their caches with them. Identity is the instance set's uid,
    // never the component pointer: the editor rebuilds the component on every keystroke and
    // reuses its address. Nothing dereferences a key -- a painter disappears when its object is
    // destroyed, and the collider children hanging off that object go with it.
    std::set<std::uint64_t> live;
    for (const InstancePainter* p : painters) {
        if (p != nullptr && p->data) live.insert(p->data->uid());
    }
    for (auto it = painted_.begin(); it != painted_.end();) {
        if (live.find(it->first) == live.end()) {
            if (!it->second.collision.empty()) physics_dirty_ = true;
            it = painted_.erase(it);
        } else {
            ++it;
        }
    }

    for (InstancePainter* painter : painters) {
        Painted* p = painted_for_(*painter);
        if (p == nullptr) continue;
        // Resolved per painter, not once for the whole scene: a painter may name a camera of
        // its own, and what streams in is measured from whichever camera that is.
        const auto* cam = toy::scene::resolve_view_camera(painter->camera_ref, scene, view_camera_);
        const glm::vec3 camera = cam != nullptr ? cam->get_world_position() : glm::vec3(0.0f);
        update_painter_(scene, *painter, *p, camera);
    }
    if (physics_dirty_) {
        if (auto* physics = dynamic_cast<coopa::physx::system::PhysicsSystem*>(scene.find_system("Physics"))) {
            physics->refresh();
        }
    }
}

InstancePainterSystem::Painted* InstancePainterSystem::painted_for_(InstancePainter& painter) {
    if (!painter.data) return nullptr;
    Painted& p = painted_[painter.data->uid()];
    // Derived from the SET, so the renderer's persistent buffers survive a component rebuild
    // instead of being retired and re-uploaded on every inspector keystroke.
    if (p.key == 0) p.key = painter_key_of(painter);
    return &p;
}

void InstancePainterSystem::update_painter_(coopa::scene::Scene& scene, InstancePainter& painter, Painted& p,
                                            const glm::vec3& camera) {
    if (!painter.enabled) {
        p.cache.clear();
        drop_collision_(painter, p);
        return;
    }
    // The painter's chunk size is authored on the component; the data is the thing that routes
    // by it, so keep the two in step even when the inspector changed it after the parse.
    if (painter.data->chunk_size() != painter.chunk_size) painter.data->set_chunk_size(painter.chunk_size);

    float max_distance = 0.0f;
    bool all_bounds = true;
    for (InstancePrototype& proto : painter.prototypes) {
        resolve_prototype(proto, [this](const std::string& line) { log_once_(line); });
        if (!proto.ready()) {
            all_bounds = false;
            continue;
        }
        // Bounds need the meshes, which load asynchronously: fill them in on the frame they land.
        if (proto.bounds_min == proto.bounds_max) refresh_prototype_bounds(proto);
        // And so does the impostor, which is a picture of them.
        if (proto.impostor_start > 0.0f && !proto.impostor_resolved) build_impostor_(proto);
        const float d = proto.draw_distance > 0.0f ? proto.draw_distance
                                                   : std::clamp(150.0f * proto.nominal_height(), 40.0f, 2000.0f);
        max_distance = std::max(max_distance, d);
    }
    p.bounds_ready = all_bounds;

    p.cache.update(*painter.data, painter.prototypes, camera, max_distance, painter.chunk_build_budget);
    update_collision_(scene, painter, p, camera);
}

// --- impostors ---

coopa::asset::AssetHandle<coopa::gfx::engine::data::Mesh> InstancePainterSystem::impostor_quad_() {
    using coopa::gfx::engine::data::Mesh;
    using coopa::gfx::engine::data::MeshCpuData;
    using coopa::gfx::engine::data::Vertex;
    if (impostor_quad_mesh_.is_loaded()) return impostor_quad_mesh_;
    const char* id = "runtime/instance/impostor_quad";
    if (auto existing = assets_->get<Mesh>(id); existing.is_loaded()) {
        impostor_quad_mesh_ = existing;
        return impostor_quad_mesh_;
    }
    // One unit across and one unit tall, standing on its bottom edge in the XZ plane. The
    // `impostor` shader reads only where on the quad a corner is (its uv) and places it from the
    // instance's matrix, so the tangent frame here is the billboard's: tangent right, normal
    // toward the viewer, and uv.y 0 at the top, where the atlas's first row is.
    MeshCpuData quad;
    const glm::vec3 normal(0.0f, -1.0f, 0.0f);
    const glm::vec4 tangent(1.0f, 0.0f, 0.0f, 1.0f);
    quad.vertices = {
        Vertex{{-0.5f, 0.0f, 0.0f}, normal, {0.0f, 1.0f}, tangent},
        Vertex{{0.5f, 0.0f, 0.0f}, normal, {1.0f, 1.0f}, tangent},
        Vertex{{0.5f, 0.0f, 1.0f}, normal, {1.0f, 0.0f}, tangent},
        Vertex{{-0.5f, 0.0f, 1.0f}, normal, {0.0f, 0.0f}, tangent},
    };
    quad.indices = {0, 1, 2, 0, 2, 3};
    quad.bounds_min = glm::vec3(-0.5f, 0.0f, 0.0f);
    quad.bounds_max = glm::vec3(0.5f, 0.0f, 1.0f);
    quad.lods.push_back({0u, 6u, 0, 0.0f, {}});
    impostor_quad_mesh_ = assets_->create<Mesh>(id, std::make_shared<Mesh>(Mesh::from_cpu(*device_, *allocator_, std::move(quad))));
    return impostor_quad_mesh_;
}

void InstancePainterSystem::build_impostor_(InstancePrototype& proto) {
    using coopa::gfx::engine::components::AlphaMode;
    using coopa::gfx::engine::components::MeshRenderer;
    using coopa::gfx::engine::components::PBRMaterial;
    using coopa::gfx::engine::data::Texture;
    proto.impostor_resolved = true;
    if (assets_ == nullptr || device_ == nullptr || allocator_ == nullptr || cmd_pool_ == nullptr) return;

    // What the bake is a function of, as a key: a rebuilt component, or a second painter with
    // the same palette, finds the atlas already made.
    const ImpostorParams params;
    std::uint64_t hash = fnv1a(&params.views, sizeof(params.views));
    hash = fnv1a(&params.tile, sizeof(params.tile), hash);
    std::string signature;
    for (const InstancePrototype::Part& part : proto.parts) {
        const PBRMaterial& m = part.proxy->material;
        const glm::vec4 emissive = m.gpu_emissive();
        const std::string& path = part.proxy->get_mesh().id().path();
        signature += path + "|";
        hash = fnv1a(path.data(), path.size(), hash);
        hash = fnv1a(&part.local, sizeof(part.local), hash);
        hash = fnv1a(&m.albedo, sizeof(m.albedo), hash);
        hash = fnv1a(&emissive, sizeof(emissive), hash);
        hash = fnv1a(&m.roughness, sizeof(m.roughness), hash);
    }
    char tail[24];
    std::snprintf(tail, sizeof(tail), "%016llx", static_cast<unsigned long long>(hash));
    signature += tail;

    auto found = impostors_.find(signature);
    if (found == impostors_.end()) {
        BakedImpostor baked;
        std::vector<ImpostorPart> parts;
        parts.reserve(proto.parts.size());
        float roughness = 0.0f;
        bool read = true;
        for (const InstancePrototype::Part& part : proto.parts) {
            ImpostorPart ip;
            if (!read_part_geometry(part, ip)) {
                read = false;
                break;
            }
            const PBRMaterial& m = part.proxy->material;
            ip.local = part.local;
            ip.albedo = m.albedo;
            ip.emissive = glm::vec3(m.gpu_emissive());
            roughness += m.roughness;
            parts.push_back(std::move(ip));
        }
        const ImpostorAtlas atlas = read ? bake_impostor(parts, params) : ImpostorAtlas{};
        if (atlas.empty()) {
            log_once_("[InstancePainter] '" + proto.label() +
                      "' sets impostor_start, but its meshes cannot be read back from a file to bake one; "
                      "it is drawn as meshes at every distance");
        } else {
            // Clamped, so a sample at a picture's edge never reaches round to the row's far end;
            // mip-mapped, so a quad a few pixels tall is the picture's average and not its noise.
            coopa::gfx::SamplerDesc sampler = coopa::gfx::SamplerDesc::trilinear_repeat();
            sampler.address = coopa::gfx::AddressMode::ClampToEdge;
            const auto upload = [&](const std::vector<std::uint8_t>& pixels, coopa::gfx::Format format, const char* what) {
                // The id is the bake's own key, so a texture already under it holds these very
                // pixels: another scene's painter system made it, and the asset manager kept it.
                const std::string id = std::string("runtime/instance/impostor/") + tail + "/" + what;
                if (auto existing = assets_->get<Texture>(id); existing.is_loaded()) return existing;
                auto texture = std::make_shared<Texture>(Texture::upload(*device_, *allocator_, *cmd_pool_, pixels.data(),
                                                                         static_cast<std::uint32_t>(atlas.width),
                                                                         static_cast<std::uint32_t>(atlas.height), format, sampler));
                return assets_->create<Texture>(id, std::move(texture));
            };
            baked.albedo = upload(atlas.albedo, coopa::gfx::Format::RGBA8_Srgb, "albedo");
            baked.normals = upload(atlas.normals, coopa::gfx::Format::RGBA8_Unorm, "normals");
            baked.params = glm::vec4(atlas.half_width, atlas.quad_height, atlas.pivot, static_cast<float>(atlas.views));
            baked.emissive = atlas.emissive;
            baked.roughness = roughness / static_cast<float>(parts.size());
            baked.usable = true;
        }
        found = impostors_.emplace(signature, std::move(baked)).first;
    }
    const BakedImpostor& baked = found->second;
    if (!baked.usable) return;

    auto proxy = std::make_shared<MeshRenderer>();
    proxy->set_mesh_path("impostor_quad");
    proxy->set_mesh(impostor_quad_());
    // A flat picture of something that casts: its shadow would be a card's.
    proxy->cast_shadows = false;
    // Probe and GI bakes draw with stock shaders, which would see the bare unit quad.
    proxy->affects_reflection_probes = false;
    PBRMaterial& m = proxy->material;
    m.albedo = glm::vec3(1.0f);
    m.metallic = 0.0f;
    m.roughness = baked.roughness;
    m.alpha_mode = AlphaMode::Mask;
    m.alpha_cutoff = 0.5f;
    m.shader = "impostor";
    m.shader_params = baked.params;
    m.albedo_handle = baked.albedo;
    m.normal_handle = baked.normals;
    if (baked.emissive != glm::vec3(0.0f)) {
        m.emissive = baked.emissive;
        m.emissive_strength = 1.0f;
    }
    proto.impostor_proxy = std::move(proxy);
}

// --- collision ---

coopa::scene::SceneObject* InstancePainterSystem::build_collision_chunk_(InstancePainter& painter, ChunkCoord coord) {
    using namespace coopa::physx::components;
    const std::vector<InstanceRecord>* records = painter.data->records(coord);
    if (records == nullptr || records->empty()) return nullptr;

    std::unique_ptr<SceneObject> parent;
    for (const InstanceRecord& r : *records) {
        if (r.hidden() || r.prototype >= painter.prototypes.size()) continue;
        const InstancePrototype& proto = painter.prototypes[r.prototype];
        if (proto.collision == InstanceCollision::None || !proto.ready()) continue;

        const glm::vec3 size = proto.collision_size != glm::vec3(0.0f) ? proto.collision_size
                                                                       : proto.bounds_max - proto.bounds_min;
        const glm::vec3 centre = 0.5f * (proto.bounds_min + proto.bounds_max);
        const float width = std::max(size.x, size.y);
        InstanceCollision shape = proto.collision;
        if (shape == InstanceCollision::Auto) {
            // Taller than it is wide: a capsule stands a trunk up. Otherwise a box, which rests
            // a boulder or a crate on its face instead of balancing it on a sphere.
            shape = size.z > 1.5f * width ? InstanceCollision::Capsule : InstanceCollision::Box;
        }

        if (parent == nullptr) {
            parent = std::make_unique<SceneObject>("instance_collision_" + std::to_string(coord.x) + "_" +
                                                   std::to_string(coord.y));
            parent->add_component<toy::scene::RuntimeObject>(
                "InstancePainter", "painted-instance colliders -- paint in Instance Paint mode");
            parent->add_component<TransformComponent>();
        }

        auto obj = std::make_unique<SceneObject>("instance");
        auto* tc = obj->add_component<TransformComponent>();
        tc->transform().set_position(r.position);
        tc->transform().set_rotation_quat(r.rotation);
        tc->transform().set_scale(r.scale);

        Collider* col = nullptr;
        switch (shape) {
            case InstanceCollision::Box: {
                auto* c = obj->add_component<BoxCollider>();
                c->set_size(size);
                col = c;
                break;
            }
            case InstanceCollision::Sphere: {
                auto* c = obj->add_component<SphereCollider>();
                c->set_radius(proto.collision_radius > 0.0f ? proto.collision_radius
                                                            : 0.5f * std::max(width, size.z));
                col = c;
                break;
            }
            case InstanceCollision::Capsule: {
                auto* c = obj->add_component<CapsuleCollider>();
                c->set_radius(proto.collision_radius > 0.0f ? proto.collision_radius : 0.5f * width);
                c->set_height(size.z);
                c->set_direction(2);   // Z, the world's up
                col = c;
                break;
            }
            case InstanceCollision::Mesh: {
                auto* c = obj->add_component<MeshCollider>();
                const std::string base = !proto.collision_mesh.empty()
                                             ? proto.collision_mesh
                                             : (proto.parts.empty() ? std::string()
                                                                    : proto.parts.front().proxy->mesh_path());
                if (assets_ != nullptr && !base.empty()) {
                    c->set_mesh(assets_->load<coopa::physx::geometry::TriangleMesh>("meshes/" + base + ".yaml"));
                } else {
                    log_once_("[InstancePainter] '" + proto.label() +
                              "' asks for collision: mesh, but the system has no AssetManager");
                }
                col = c;
                break;
            }
            case InstanceCollision::Auto:
            case InstanceCollision::None:
                break;
        }
        if (col != nullptr) {
            // The shape is fitted in the prototype's own space, so its offset rides with it.
            if (shape != InstanceCollision::Mesh) col->set_center(centre);
            if (!proto.physics_material.empty() && assets_ != nullptr) {
                col->set_material_asset(assets_->load<coopa::physx::dynamics::PhysicsMaterial>(
                    "physics_materials/" + proto.physics_material + ".yaml"));
            }
        }
        parent->add_child(std::move(obj));
    }
    if (parent == nullptr) return nullptr;
    SceneObject* raw = parent.get();
    painter.owner->add_child(std::move(parent));
    return raw;
}

void InstancePainterSystem::update_collision_(coopa::scene::Scene& scene, InstancePainter& painter, Painted& p,
                                              const glm::vec3& camera) {
    if (painter.collision_radius <= 0.0f || painter.owner == nullptr) {
        drop_collision_(painter, p);
        return;
    }
    bool any_collidable = false;
    for (const InstancePrototype& proto : painter.prototypes) {
        any_collidable = any_collidable || proto.collision != InstanceCollision::None;
    }
    if (!any_collidable) {
        drop_collision_(painter, p);
        return;
    }

    // The editor rebuilds an edited object, which destroys the runtime children hanging off it
    // along with it. The bookkeeping is dropped (never used to detach from the dead object) so
    // the chunks are simply built again under the new one.
    if (p.collision_owner != painter.owner) {
        if (!p.collision.empty()) physics_dirty_ = true;
        p.collision.clear();
        p.collision_revision.clear();
        p.collision_owner = painter.owner;
    }

    const float cs = painter.data->chunk_size();
    auto distance = [&](ChunkCoord c) {
        const glm::vec2 lo = painter.data->chunk_origin(c);
        const glm::vec2 d = glm::max(glm::max(lo - glm::vec2(camera), glm::vec2(camera) - (lo + glm::vec2(cs))),
                                     glm::vec2(0.0f));
        return glm::length(d);
    };
    const float keep = painter.collision_radius * 1.2f + cs;

    // Out of range, or the records under it changed: drop it (a changed one is rebuilt below).
    for (auto it = p.collision.begin(); it != p.collision.end();) {
        const ChunkCoord c(it->first.first, it->first.second);
        const bool stale = p.collision_revision[it->first] != painter.data->chunk_revision(c);
        if (distance(c) > keep || stale) {
            if (it->second != nullptr) painter.owner->detach_child(it->second);
            p.collision_revision.erase(it->first);
            it = p.collision.erase(it);
            physics_dirty_ = true;
        } else {
            ++it;
        }
    }

    for (ChunkCoord c : painter.data->chunks()) {
        const auto key = std::make_pair(c.x, c.y);
        if (p.collision.find(key) != p.collision.end()) continue;
        if (distance(c) > painter.collision_radius) continue;
        SceneObject* built = build_collision_chunk_(painter, c);
        // Recorded even when nothing was built: a chunk of grass has no colliders, and asking
        // again every frame would walk its records every frame.
        p.collision[key] = built;
        p.collision_revision[key] = painter.data->chunk_revision(c);
        if (built != nullptr) {
            scene.adopt(*built);
            physics_dirty_ = true;
        }
    }
}

void InstancePainterSystem::drop_collision_(InstancePainter& painter, Painted& p) {
    if (p.collision.empty()) return;
    // Only detach from the object the children were actually added to. A rebuilt painter has a
    // different owner, and the old one -- with its children -- is already gone.
    const bool same_owner = p.collision_owner == painter.owner && painter.owner != nullptr;
    for (auto& [key, obj] : p.collision) {
        if (obj != nullptr && same_owner) painter.owner->detach_child(obj);
    }
    p.collision.clear();
    p.collision_revision.clear();
    p.collision_owner = painter.owner;
    physics_dirty_ = true;
}

// --- render ---

void InstancePainterSystem::collect_render(coopa::scene::Scene& scene, const glm::vec3& camera,
                                           const std::function<bool(const glm::vec3&, const glm::vec3&, bool)>& cull,
                                           render::ParticleFrameState& out) {
    // The scene is re-queried here rather than reusing anything remembered from execute():
    // see the declaration for why a painter pointer does not survive that gap in the editor.
    for (InstancePainter* painter : scene.get_components<InstancePainter>()) {
        if (painter == nullptr || !painter->enabled || !painter->data) continue;
        const auto it = painted_.find(painter->data->uid());
        if (it == painted_.end()) continue;   // rebuilt since the update: drawn again next frame
        const Painted& p = it->second;
        std::vector<std::uint8_t> as_impostor(painter->prototypes.size(), 0);
        for (const auto& [coord, chunk] : p.cache.chunks()) {
            // First which of this chunk's prototypes are far enough to be their impostors. Every
            // batch of a prototype in a chunk has the same bounds, so one answer serves them all.
            bool any_impostor = false;
            for (const InstanceRenderCache::PartBatch& b : chunk.parts) {
                if (!b.impostor || b.prototype >= painter->prototypes.size()) continue;
                const InstancePrototype& proto = painter->prototypes[b.prototype];
                if (!any_impostor) std::fill(as_impostor.begin(), as_impostor.end(), std::uint8_t{0});
                any_impostor = true;
                const glm::vec3 d = glm::max(glm::max(b.bounds_min - camera, camera - b.bounds_max), glm::vec3(0.0f));
                b.impostor_shown = proto.has_impostor() && impostor_wanted(glm::length(d), proto.impostor_start, b.impostor_shown);
                as_impostor[b.prototype] = b.impostor_shown ? 1u : 0u;
            }
            for (const InstanceRenderCache::PartBatch& b : chunk.parts) {
                if (b.matrices.empty() || b.prototype >= painter->prototypes.size()) continue;
                const InstancePrototype& proto = painter->prototypes[b.prototype];
                const bool swapped = any_impostor && as_impostor[b.prototype] != 0;
                // One or the other: the impostor batch when the chunk has swapped, the mesh
                // parts when it has not.
                if (b.impostor != swapped) continue;
                coopa::gfx::engine::components::MeshRenderer* proxy = nullptr;
                if (b.impostor) {
                    proxy = proto.impostor_proxy.get();
                } else {
                    if (b.part >= proto.parts.size()) continue;
                    proxy = proto.parts[b.part].proxy;
                }
                if (proxy == nullptr || !proxy->is_ready()) continue;
                if (!b.impostor) proxy->cast_shadows = painter->cast_shadows && proto.cast_shadows;

                const glm::vec3 d = glm::max(glm::max(b.bounds_min - camera, camera - b.bounds_max), glm::vec3(0.0f));
                const std::uint32_t drawn = particles::TerrainScatterCache::thinned_count(
                    static_cast<std::uint32_t>(b.matrices.size()), glm::length(d), b.draw_distance, b.fade_start);
                if (drawn == 0) continue;
                if (cull && !cull(b.bounds_min, b.bounds_max, proxy->cast_shadows)) continue;

                render::MeshInstanceBatch mb;
                mb.proxy = proxy;
                mb.matrices = b.matrices.data();
                // Null unless this prototype named a parent plant, which switches the shader's
                // parent-sway term off for every ordinary painted instance.
                mb.foliage = b.foliage.empty() ? nullptr : b.foliage.data();
                mb.foliage1 = b.foliage1.empty() ? nullptr : b.foliage1.data();
                mb.count = drawn;
                mb.bounds_min = b.bounds_min;
                mb.bounds_max = b.bounds_max;
                // Static: the renderer keeps the chunk in its own GPU buffer, uploaded once per
                // build, and (because the version does not move) treats it as not having moved.
                mb.static_key = b.impostor ? impostor_batch_key(p.key, coord, b.prototype)
                                           : batch_key(p.key, coord, b.prototype, b.part);
                mb.static_version = b.build_id;
                mb.static_total = static_cast<std::uint32_t>(b.matrices.size());
                out.meshes.push_back(mb);
            }
        }
    }
}

std::size_t InstancePainterSystem::instance_count() const {
    std::size_t n = 0;
    for (const auto& [uid, p] : painted_) n += p.cache.instance_count();
    return n;
}

// --- install ---

InstancePainterSystem* find_instance_painter_system(coopa::scene::Scene& scene) {
    return dynamic_cast<InstancePainterSystem*>(scene.find_system("InstancePainter"));
}

InstancePainterSystem* install_instance_painter_system(coopa::scene::Scene& scene,
                                                       coopa::asset::AssetManager* assets, int order) {
    if (auto* existing = find_instance_painter_system(scene)) return existing;
    auto sys = std::make_unique<InstancePainterSystem>(assets);
    InstancePainterSystem* raw = sys.get();
    scene.add_system(std::move(sys), order);
    return raw;
}

} // namespace instance
} // namespace toy
