module;

#include <rstd/macro.hpp>

module wescene.scene;
import wescene.spec_names;
import eigen;
import rstd;
import rstd.log;
import rstd.cppstd;

using namespace rstd::prelude;
using rstd::sync::atomic::Atomic;
using rstd::sync::atomic::Ordering;
using namespace rstd::literals;
using rstd::collections::BTreeSet;
using rstd::collections::HashMap;
using rstd::collections::HashSet;
using rstd::sync::Arc;
using rstd::sync::Mutex;
using rstd::sync::Weak;

namespace owe
{

struct AudioResponseDemand::State {
    struct Fields {
        usize            leases {};
        usize            reconciliation_depth {};
        bool             reconciliation_start_active { false };
        bool             reconciliation_callback_changed { false };
        bool             enabled { true };
        Option<Callback> callback;
    };

    mutable Mutex<Fields> fields { Fields {} };
};

struct AudioResponseDemand::Lease {
    Weak<State> state;

    explicit Lease(Weak<State> value): state(rstd::move(value)) {}
    Lease(const Lease&)                = delete;
    Lease& operator=(const Lease&)     = delete;
    Lease(Lease&&) noexcept            = default;
    Lease& operator=(Lease&&) noexcept = default;
    ~Lease() {
        auto owner = state.upgrade();
        if (owner) AudioResponseDemand::Update(*owner, i32(-1));
    }

    void KeepAlive() const {}
};

void AudioResponseDemand::Update(const State& state, i32 delta) {
    Option<Callback> callback;
    bool             active = false;
    {
        auto       fields = state.fields.lock().unwrap_unchecked();
        const bool before = fields->enabled && fields->leases != usize();
        if (delta > i32())
            fields->leases += usize(delta.to_primitive());
        else if (fields->leases != usize())
            fields->leases -= usize((-delta).to_primitive());
        active = fields->enabled && fields->leases != usize();
        if (active != before && fields->reconciliation_depth == usize() &&
            fields->callback.is_some())
            callback = Some((*fields->callback).clone());
    }
    if (callback.is_some()) (*callback)->operator()(active);
}

AudioResponseDemand::AudioResponseDemand(): m_state(Arc<State>::make()) {}
AudioResponseDemand::~AudioResponseDemand() = default;

AudioResponseDemand::ReconciliationScope::ReconciliationScope(Arc<State> state)
    : m_state(Some(rstd::move(state))) {
    AudioResponseDemand::BeginReconciliation(**m_state);
}

AudioResponseDemand::ReconciliationScope::ReconciliationScope(ReconciliationScope&& other) noexcept
    : m_state(other.m_state.take()) {}

auto AudioResponseDemand::ReconciliationScope::operator=(ReconciliationScope&& other) noexcept
    -> ReconciliationScope& {
    if (this == &other) return *this;
    Finish();
    m_state = other.m_state.take();
    return *this;
}

AudioResponseDemand::ReconciliationScope::~ReconciliationScope() { Finish(); }

void AudioResponseDemand::ReconciliationScope::Finish() {
    auto state = m_state.take();
    if (state.is_some()) AudioResponseDemand::EndReconciliation(**state);
}

void AudioResponseDemand::BeginReconciliation(const State& state) {
    auto fields = state.fields.lock().unwrap_unchecked();
    if (fields->reconciliation_depth == usize()) {
        fields->reconciliation_start_active     = fields->enabled && fields->leases != usize();
        fields->reconciliation_callback_changed = false;
    }
    fields->reconciliation_depth += usize(1);
}

void AudioResponseDemand::EndReconciliation(const State& state) {
    Option<Callback> callback;
    bool             active = false;
    {
        auto fields = state.fields.lock().unwrap_unchecked();
        rstd_assert(fields->reconciliation_depth != usize());
        fields->reconciliation_depth -= usize(1);
        if (fields->reconciliation_depth != usize()) return;
        active = fields->enabled && fields->leases != usize();
        if ((fields->reconciliation_callback_changed ||
             active != fields->reconciliation_start_active) &&
            fields->callback.is_some()) {
            callback = Some((*fields->callback).clone());
        }
        fields->reconciliation_callback_changed = false;
    }
    if (callback.is_some()) (*callback)->operator()(active);
}

auto AudioResponseDemand::Acquire() const -> Box<dyn<UniformBindingLease>> {
    Update(*m_state, i32(1));
    return Box<dyn<UniformBindingLease>>::make(Lease(m_state.downgrade()));
}

auto AudioResponseDemand::BeginReconciliation() const -> ReconciliationScope {
    return ReconciliationScope(m_state.clone());
}

void AudioResponseDemand::SetCallback(Option<Callback> callback) const {
    bool             active;
    Option<Callback> notify;
    {
        auto fields      = m_state->fields.lock().unwrap_unchecked();
        fields->callback = rstd::move(callback);
        active           = fields->enabled && fields->leases != usize();
        if (fields->reconciliation_depth != usize()) {
            fields->reconciliation_callback_changed = true;
        } else if (fields->callback.is_some()) {
            notify = Some((*fields->callback).clone());
        }
    }
    if (notify.is_some()) (*notify)->operator()(active);
}

void AudioResponseDemand::SetEnabled(bool enabled) const {
    Option<Callback> callback;
    bool             active;
    {
        auto       fields = m_state->fields.lock().unwrap_unchecked();
        const bool before = fields->enabled && fields->leases != usize();
        fields->enabled   = enabled;
        active            = fields->enabled && fields->leases != usize();
        if (active != before && fields->reconciliation_depth == usize() &&
            fields->callback.is_some())
            callback = Some((*fields->callback).clone());
    }
    if (callback.is_some()) (*callback)->operator()(active);
}

bool AudioResponseDemand::Active() const {
    auto fields = m_state->fields.lock().unwrap_unchecked();
    return fields->enabled && fields->leases != usize();
}

namespace
{
u32 next_scene_resource_generation() {
    static Atomic<u32> next { u32(1) };
    return next.fetch_add(u32(1), Ordering::Relaxed);
}

u64 next_render_scene_version() {
    static Atomic<u64> next { u64(1) };
    return next.fetch_add(u64(1), Ordering::Relaxed);
}

template<typename T>
bool same_ids(const HashSet<T>& lhs, const HashSet<T>& rhs) {
    if (lhs.len() != rhs.len()) return false;
    auto ids = lhs.iter();
    for (auto id = ids.next(); id.is_some(); id = ids.next()) {
        if (! rhs.contains(**id)) return false;
    }
    return true;
}

u32 index_from_size(rstd::size_t size) { return rstd::as_cast<u32>(usize(size)); }

usize index_from_id(u32 index) { return usize(index.to_primitive()); }

auto sorted_resource_names(slice<String> source) -> Vec<String> {
    auto names = Vec<String>::with_capacity(source.len());
    for (const auto& name : source) names.push(name.clone());
    rstd::slice_::sort_unstable(names.as_mut_slice().as_mut_ref());
    return names;
}

template<typename Id>
bool valid_index(Id id, u32 generation, rstd::size_t size) {
    return id.generation == generation && id.index.to_primitive() < size;
}

template<typename Id>
bool valid_render_index(Id id, u64 generation, rstd::size_t size) {
    return id.generation == generation && id.index.to_primitive() < size;
}

rstd::uint64_t scene_id_key(u32 index, u32 generation) {
    return (static_cast<rstd::uint64_t>(generation.to_primitive()) << 32) |
           static_cast<rstd::uint64_t>(index.to_primitive());
}

rstd::uint64_t scene_id_key(SceneDrawItemId id) { return scene_id_key(id.index, id.generation); }

rstd::uint64_t scene_id_key(SceneNodeId id) { return scene_id_key(id.index, id.generation); }

rstd::uint64_t scene_id_key(SceneMaterialId id) { return scene_id_key(id.index, id.generation); }

rstd::uint64_t scene_id_key(SceneMeshId id) { return scene_id_key(id.index, id.generation); }

float cubic(float p0, float p1, float p2, float p3, float t) {
    float omt = 1.0f - t;
    return omt * omt * omt * p0 + 3.0f * omt * omt * t * p1 + 3.0f * omt * t * t * p2 +
           t * t * t * p3;
}

i32 curve_end(const SceneAnimationCurve& curve) {
    i32  end {};
    auto absorb_last = [&end](slice<SceneAnimationKey> keys) {
        if (! keys.is_empty()) end = rstd::cmp::max(keys.last().unwrap()->frame, end);
    };
    absorb_last(curve.c0.as_slice());
    absorb_last(curve.c1.as_slice());
    absorb_last(curve.c2.as_slice());
    return end;
}

bool clip_loops(const SceneAnimationClip& clip) {
    return clip.WrapLoop() || clip.Mode() == "loop"_str || clip.Mode() == "repeat"_str;
}

float eval_segment(const SceneAnimationKey& a, const SceneAnimationKey& b, float frame) {
    float dt = rstd::as_cast<float>(b.frame - a.frame);
    if (dt <= 0.0f) return b.value;
    if (frame >= rstd::as_cast<float>(b.frame)) return b.value;
    if (b.step) return a.value;

    float p0x = rstd::as_cast<float>(a.frame);
    float p3x = rstd::as_cast<float>(b.frame);
    float p1x = p0x + (a.front_enabled ? a.front_x * dt * 0.5f : 0.0f);
    float p2x = p3x + (b.back_enabled ? b.back_x * dt * 0.5f : 0.0f);
    float p0y = a.value;
    float p3y = b.value;
    float p1y = p0y + (a.front_enabled ? a.front_y : 0.0f);
    float p2y = p3y + (b.back_enabled ? b.back_y : 0.0f);

    if (! (p0x <= p1x && p1x <= p2x && p2x <= p3x)) {
        float linear_t = rstd::cmp::min(1.0f, rstd::cmp::max(0.0f, (frame - p0x) / dt));
        return std::lerp(a.value, b.value, linear_t);
    }

    float lo = 0.0f;
    float hi = 1.0f;
    for (int i = 0; i < 16; ++i) {
        float mid = (lo + hi) * 0.5f;
        float x   = cubic(p0x, p1x, p2x, p3x, mid);
        if (f32(x - frame).abs().to_primitive() <= 0.00001f) {
            lo = hi = mid;
            break;
        }
        if (x < frame)
            lo = mid;
        else
            hi = mid;
    }
    return cubic(p0y, p1y, p2y, p3y, (lo + hi) * 0.5f);
}

float eval_axis(slice<SceneAnimationKey> keys, const SceneAnimationSample& frame) {
    if (keys.is_empty()) return 0.0f;
    const auto& first = keys.first().unwrap().get();
    const auto& last  = keys.last().unwrap().get();

    if (frame.wraps && frame.current < rstd::as_cast<float>(first.frame)) {
        auto previous = last;
        previous.frame -= frame.end;
        if (previous.frame < first.frame) return eval_segment(previous, first, frame.current);
    }
    if (frame.current <= rstd::as_cast<float>(first.frame)) return first.value;
    for (usize i(1); i < keys.len(); ++i) {
        if (frame.current <= rstd::as_cast<float>(keys[i].frame))
            return eval_segment(keys[i - usize(1)], keys[i], frame.current);
    }
    if (frame.wraps) {
        auto next = first;
        next.frame += frame.end;
        if (next.frame > last.frame) return eval_segment(last, next, frame.current);
    }
    return last.value;
}

Eigen::Vector3f lerp_vec3(const Eigen::Vector3f& a, const Eigen::Vector3f& b, float t) {
    return a + (b - a) * t;
}

SceneCameraLookAtKey eval_lookat_track(const SceneCameraLookAtTrack& track, float frame) {
    if (track.keys.is_empty()) return {};
    if (frame <= track.keys.first().unwrap()->frame) return track.keys.first().unwrap().get();
    for (usize i(1); i < track.keys.len(); ++i) {
        const auto& a = track.keys[i - usize(1)];
        const auto& b = track.keys[i];
        if (frame > b.frame) continue;
        float dt = b.frame - a.frame;
        float t =
            dt > 0.0f ? rstd::cmp::min(1.0f, rstd::cmp::max(0.0f, (frame - a.frame) / dt)) : 1.0f;
        return {
            .frame  = frame,
            .eye    = lerp_vec3(a.eye, b.eye, t),
            .center = lerp_vec3(a.center, b.center, t),
            .up     = lerp_vec3(a.up, b.up, t).normalized(),
        };
    }
    return track.keys.last().unwrap().get();
}

Option<SceneCameraLookAtKey> eval_lookat_tracks(slice<SceneCameraLookAtTrack> tracks,
                                                double runtime, float fps) {
    float total = 0.0f;
    for (usize index {}; index < tracks.len(); ++index)
        total += rstd::cmp::max(0.0f, tracks[index].duration);
    if (total <= 0.0f) return None();

    float frame = static_cast<float>(runtime) * (fps > 0.0f ? fps : 1.0f);
    frame       = (f32(frame) % f32(total)).to_primitive();
    if (frame < 0.0f) frame += total;

    float offset = 0.0f;
    for (usize index {}; index < tracks.len(); ++index) {
        const auto& track    = tracks[index];
        float       duration = rstd::cmp::max(0.0f, track.duration);
        if (duration <= 0.0f) continue;
        if (frame <= offset + duration) return Some(eval_lookat_track(track, frame - offset));
        offset += duration;
    }
    const auto& last = tracks.last().unwrap().get();
    return Some(eval_lookat_track(last, last.duration));
}

bool shader_values_equal(const ShaderValue& a, const ShaderValue& b) {
    if (a.size() != b.size() || a.View().layout != b.View().layout) return false;
    for (usize i {}; i < a.size(); ++i) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

ShaderValue eval_shader_value_animation(const SceneShaderValueAnimation& animation) {
    if (animation.track.is_none() || (**animation.track).Empty() ||
        animation.base.size() == usize())
        return animation.base;

    Vec<float> value;
    value.resize(animation.base.size(), 0.0f);
    for (rstd::size_t i = 0; i < value.len().to_primitive(); ++i)
        value[usize(i)] = animation.base[usize(i)];

    if (value.len().to_primitive() == 1) {
        value[usize(0)] = (**animation.track).EvaluateScalar(value[usize(0)]);
        return ShaderValue(UniformValueView {
            .data   = value.data(),
            .size   = usize(value.len().to_primitive()),
            .layout = animation.base.View().layout,
        });
    }

    Eigen::Vector3f base { value[usize(0)],
                           value.len().to_primitive() > 1 ? value[usize(1)] : 0.0f,
                           value.len().to_primitive() > 2 ? value[usize(2)] : 0.0f };
    auto            animated = (**animation.track).EvaluateVec3(base);
    value[usize(0)]          = animated.x();
    if (value.len().to_primitive() > 1) value[usize(1)] = animated.y();
    if (value.len().to_primitive() > 2) value[usize(2)] = animated.z();
    return ShaderValue(UniformValueView {
        .data   = value.data(),
        .size   = usize(value.len().to_primitive()),
        .layout = animation.base.View().layout,
    });
}

void collect_linked_ids_from_material(SceneMaterial& material, Scene& scene, BTreeSet<i32>& out) {
    scene.ResolveMaterialTextureSources(material);
    for (const auto& source : material.texture_sources) {
        if (source.kind == SceneMaterialTextureSourceKind::LayerOutput &&
            source.wallpaper_layer >= i32()) {
            out.insert(source.wallpaper_layer);
        }
    }
}

void collect_linked_ids_from_node(SceneNode* node, Scene& scene, BTreeSet<i32>& out) {
    if (node == nullptr) return;
    if (auto* mesh = node->Mesh(); mesh != nullptr) {
        for (auto& material : mesh->MaterialSlots()) {
            if (material) collect_linked_ids_from_material(*material, scene, out);
        }
    }
    if (node->HasLayer()) {
        auto& effect_layer = node->Layer();
        for (auto& prefill : effect_layer->PrefillNodes()) {
            collect_linked_ids_from_node(prefill.sceneNode.as_ptr(), scene, out);
        }
        auto collect_effect = [&](const auto& effect) {
            if (! effect) return;
            for (auto& effect_node : effect->Nodes()) {
                collect_linked_ids_from_node(effect_node->sceneNode.as_ptr(), scene, out);
            }
        };
        for (usize i {}; i < effect_layer->EffectCount(); ++i) {
            collect_effect(effect_layer->GetEffect(i));
        }
        collect_effect(effect_layer->FinalResolveEffect());
        collect_effect(effect_layer->PublishedEffect());
        collect_effect(effect_layer->VisibleResolveEffect());
    }
    for (auto& child : node->GetChildren())
        collect_linked_ids_from_node(child.as_ptr(), scene, out);
}

void collect_linked_ids_from_scene(Scene& scene, BTreeSet<i32>& out) {
    collect_linked_ids_from_node(scene.RootMut().as_raw_ptr(), scene, out);
    auto post_processes = scene.PostProcesses();
    for (usize index {}; index < post_processes.len(); ++index) {
        const auto& pp = post_processes[index];
        for (auto& step : pp->steps) {
            if (step.is_Pass()) {
                collect_linked_ids_from_node(step.as_Pass().value.node.as_ptr(), scene, out);
            }
        }
    }
}

void ensure_snapshot_link_render_targets(Scene& scene, const BTreeSet<i32>& linked_ids) {
    auto ids = linked_ids.iter();
    for (auto next = ids.next(); next.is_some(); next = ids.next()) {
        auto id    = **next;
        auto layer = WallpaperLayerId { .value = id };
        auto key   = GenLinkTex(rstd::as_cast<isize>(id));
        if (scene.RenderTarget(key.as_str()).is_some()) continue;
        auto* source = scene.RegisteredLayerLinkSource(layer);
        if (source == nullptr) {
            rstd_error("linked layer {} has no registered composite producer", id);
            continue;
        }
        scene.EnsureLinkRenderTarget(layer, *source);
    }
}
} // namespace

SceneNodeId SceneResourceIndex::RegisterNode(Scene& scene, SceneNode& node) {
    auto       id       = scene.RegisterNode(node);
    const auto required = static_cast<rstd::size_t>(id.index.to_primitive()) + 1;
    if (m_nodes.len().to_primitive() < required) m_nodes.resize(usize(required), nullptr);
    m_nodes[index_from_id(id.index)] = &node;
    (void)m_node_ids.insert(&node, id);
    return id;
}

SceneMeshId SceneResourceIndex::RegisterMesh(SceneMesh& mesh) {
    if (auto found = m_mesh_ids.get(&mesh); found.is_some()) {
        auto id = **found;
        if (valid_index(id, m_generation, m_meshes.len().to_primitive())) {
            m_meshes[index_from_id(id.index)] = &mesh;
            return id;
        }
        (void)m_mesh_ids.remove(&mesh);
    }
    SceneMeshId id { .index      = index_from_size(m_meshes.len().to_primitive()),
                     .generation = m_generation };
    m_meshes.push(&mesh);
    (void)m_mesh_ids.insert(&mesh, id);
    return id;
}

SceneMaterialId SceneResourceIndex::RegisterMaterial(Scene& scene, SceneMaterial& material) {
    scene.ResolveMaterialTextureSources(material);
    if (auto found = m_material_ids.get(&material); found.is_some()) {
        auto id = **found;
        if (valid_index(id, m_generation, m_materials.len().to_primitive())) {
            m_materials[index_from_id(id.index)] = &material;
            return id;
        }
        (void)m_material_ids.remove(&material);
    }
    SceneMaterialId id { .index      = index_from_size(m_materials.len().to_primitive()),
                         .generation = m_generation };
    m_materials.push(&material);
    (void)m_material_ids.insert(&material, id);
    return id;
}

void SceneResourceIndex::RegisterDrawItems(Scene& scene, SceneNode& node, SceneNodeId node_id,
                                           const DrawItemLookup* previous) {
    auto* mesh = node.Mesh();
    if (mesh == nullptr) return;
    auto        mesh_id                                = RegisterMesh(*mesh);
    const auto& slots                                  = mesh->MaterialSlots();
    const auto& parts                                  = mesh->Submeshes();
    const auto  first                                  = m_draw_lookup.items.len();
    m_draw_lookup.ranges[index_from_id(node_id.index)] = { first, parts.len() };
    m_draw_lookup.items.resize(first + parts.len(), SceneDrawItemId {});
    for (rstd::size_t smi = 0; smi < parts.len().to_primitive(); ++smi) {
        auto slot_index = parts[usize(smi)].material_slot.to_primitive();
        if (slot_index >= slots.len().to_primitive() || ! slots[usize(slot_index)]) continue;
        auto            material_id   = RegisterMaterial(scene, *slots[usize(slot_index)]);
        auto            submesh_index = rstd::as_cast<u32>(usize(smi));
        SceneDrawItemId draw_id { .index      = index_from_size(m_draw_items.len().to_primitive()),
                                  .generation = m_generation };
        if (previous) {
            if (auto preserved = previous->find(node_id.index, submesh_index)) draw_id = *preserved;
        }
        m_draw_lookup.items[first + usize(smi)] = draw_id;
        SceneDrawItemRecord record { .id            = draw_id,
                                     .node          = node_id,
                                     .mesh          = mesh_id,
                                     .material      = material_id,
                                     .submesh_index = submesh_index };
        if (draw_id.index.to_primitive() < m_draw_items.len().to_primitive())
            m_draw_items[index_from_id(draw_id.index)] = record;
        else
            m_draw_items.push(rstd::move(record));
    }
}

void SceneResourceIndex::CollectNodes(Scene& scene, SceneNode* current,
                                      HashSet<SceneNode*>& visited, Vec<SceneNode*>* added) {
    if (! current || ! visited.insert(current)) return;
    if (added) {
        auto old = nodeId(*current);
        if (old.is_none() || node(*old) != current) added->push(static_cast<SceneNode*>(current));
    }
    RegisterNode(scene, *current);
    if (current->HasLayer()) {
        auto& layer = current->Layer();
        for (auto& prefill : layer->PrefillNodes())
            CollectNodes(scene, prefill.sceneNode.as_ptr(), visited, added);
        for (usize i {}; i < layer->EffectCount(); ++i)
            for (auto& effect_node : layer->GetEffect(i)->Nodes())
                CollectNodes(scene, effect_node->sceneNode.as_ptr(), visited, added);
        auto collect_internal = [&](const auto& effect) {
            if (! effect) return;
            for (auto& effect_node : effect->Nodes())
                CollectNodes(scene, effect_node->sceneNode.as_ptr(), visited, added);
        };
        collect_internal(layer->FinalResolveEffect());
        collect_internal(layer->PublishedEffect());
        collect_internal(layer->VisibleResolveEffect());
    }
    for (auto& child : current->GetChildren()) CollectNodes(scene, child.as_ptr(), visited, added);
}

void SceneResourceIndex::RebuildNamedResources() {
    auto textures = sorted_resource_names(m_scene->TextureNames());
    m_texture_ids.Rebuild(textures.as_slice(), m_generation);
    auto targets = sorted_resource_names(m_scene->RenderTargetNames());
    m_render_target_ids.Rebuild(targets.as_slice(), m_generation);
    auto cameras = sorted_resource_names(m_scene->CameraNames());
    m_camera_ids.Rebuild(cameras.as_slice(), m_generation);
}

bool SceneResourceIndex::Append(Scene& scene, SceneNode& root, u32 generation) {
    if (m_scene != &scene || m_generation != generation || nodeId(root).is_some()) return false;
    HashSet<SceneNode*> visited;
    Vec<SceneNode*>     added;
    CollectNodes(scene, &root, visited, &added);
    rstd::slice_::sort_unstable_by(added.as_mut_slice().as_mut_ref(),
                                   [](SceneNode* lhs, SceneNode* rhs) {
                                       return lhs->Identity().index < rhs->Identity().index;
                                   });
    m_draw_lookup.ranges.resize(m_nodes.len(), DrawItemLookup::Range {});
    for (auto* item : added) RegisterDrawItems(scene, *item, item->Identity(), nullptr);
    return true;
}

void SceneResourceIndex::Rebuild(Scene& scene, u32 generation) {
    const bool preserve_node_ids    = m_scene == &scene && m_generation == generation;
    auto       previous             = rstd::exchange(m_draw_lookup, DrawItemLookup {});
    const auto preserved_draw_count = preserve_node_ids ? m_draw_items.len() : usize();

    m_scene      = &scene;
    m_generation = generation;

    if (! preserve_node_ids) {
        m_nodes.clear();
        m_node_ids.clear();
        m_meshes.clear();
        m_mesh_ids.clear();
        m_materials.clear();
        m_material_ids.clear();
    } else {
        for (auto& node : m_nodes) node = nullptr;
        for (auto& mesh : m_meshes) mesh = nullptr;
        for (auto& material : m_materials) material = nullptr;
    }
    m_draw_items.clear();
    m_draw_items.resize(preserved_draw_count, SceneDrawItemRecord {});

    HashSet<SceneNode*> visited;
    CollectNodes(scene, scene.RootMut().as_raw_ptr(), visited, nullptr);
    auto post_processes = scene.PostProcesses();
    for (usize index {}; index < post_processes.len(); ++index) {
        const auto& pp = post_processes[index];
        for (auto& step : pp->steps) {
            if (step.is_Pass()) {
                CollectNodes(scene, step.as_Pass().value.node.as_ptr(), visited, nullptr);
            }
        }
    }

    m_node_ids.retain([this](const SceneNode* pointer, SceneNodeId& id) {
        return node(id) == pointer;
    });

    m_draw_lookup.ranges.resize(m_nodes.len(), DrawItemLookup::Range {});
    m_draw_lookup.items.reserve(previous.items.len());
    for (usize index {}; index < m_nodes.len(); ++index) {
        if (m_nodes[index] == nullptr) continue;
        RegisterDrawItems(
            scene,
            *m_nodes[index],
            SceneNodeId { .index = rstd::as_cast<u32>(index), .generation = generation },
            preserve_node_ids ? &previous : nullptr);
    }

    m_mesh_ids.retain([this](const SceneMesh* pointer, SceneMeshId& id) {
        return mesh(id) == pointer;
    });
    m_material_ids.retain([this](const SceneMaterial* pointer, SceneMaterialId& id) {
        return material(id) == pointer;
    });

    RebuildNamedResources();
}

Option<SceneNodeId> SceneResourceIndex::nodeId(const SceneNode& node) const {
    auto id = m_node_ids.get(&node);
    return id.is_some() ? Some<SceneNodeId>(**id) : None();
}

Option<SceneMeshId> SceneResourceIndex::meshId(const SceneMesh& mesh) const {
    auto id = m_mesh_ids.get(&mesh);
    return id.is_some() ? Some<SceneMeshId>(**id) : None();
}

Option<SceneMaterialId> SceneResourceIndex::materialId(const SceneMaterial& material) const {
    auto id = m_material_ids.get(&material);
    return id.is_some() ? Some<SceneMaterialId>(**id) : None();
}

Option<SceneDrawItemId> SceneResourceIndex::drawItemFor(SceneNodeId node, u32 submesh_index) const {
    if (node.generation != m_generation) return None();
    return m_draw_lookup.find(node.index, submesh_index);
}

auto SceneResourceIndex::DrawItemLookup::find(u32 node, u32 submesh) const
    -> Option<SceneDrawItemId> {
    const auto index = index_from_id(node);
    if (index >= ranges.len()) return None();
    const auto& range = ranges[index];
    const auto  slot  = index_from_id(submesh);
    if (slot >= range.count) return None();
    auto item = items[range.first + slot];
    return item.Valid() ? Some(item) : None();
}

Option<SceneTextureId> SceneResourceIndex::textureId(ref<str> url) const {
    return m_texture_ids.Find(url);
}

Option<SceneRenderTargetId> SceneResourceIndex::renderTargetId(ref<str> key) const {
    return m_render_target_ids.Find(key);
}

Option<SceneCameraId> SceneResourceIndex::cameraId(ref<str> name) const {
    return m_camera_ids.Find(name);
}

Option<DrawItemView> SceneResourceIndex::resolve(SceneDrawItemId id) const {
    if (! valid_index(id, m_generation, m_draw_items.len().to_primitive())) return None();
    const auto& item = m_draw_items[index_from_id(id.index)];
    auto*       n    = node(item.node);
    auto*       me   = mesh(item.mesh);
    auto*       ma   = material(item.material);
    if (n == nullptr || me == nullptr || ma == nullptr) return None();
    if (item.submesh_index.to_primitive() >= me->Submeshes().len().to_primitive()) return None();
    return Some<DrawItemView>(
        DrawItemView { .node          = n,
                       .mesh          = me,
                       .submesh       = &me->Submeshes()[usize(item.submesh_index.to_primitive())],
                       .material      = ma,
                       .submesh_index = item.submesh_index });
}

SceneNode* SceneResourceIndex::node(SceneNodeId id) const {
    if (! valid_index(id, m_generation, m_nodes.len().to_primitive())) return nullptr;
    return m_nodes[index_from_id(id.index)];
}

SceneMesh* SceneResourceIndex::mesh(SceneMeshId id) const {
    if (! valid_index(id, m_generation, m_meshes.len().to_primitive())) return nullptr;
    return m_meshes[index_from_id(id.index)];
}

SceneMaterial* SceneResourceIndex::material(SceneMaterialId id) const {
    if (! valid_index(id, m_generation, m_materials.len().to_primitive())) return nullptr;
    return m_materials[index_from_id(id.index)];
}

const SceneTexture* SceneResourceIndex::texture(SceneTextureId id) const {
    auto key = m_texture_ids.Resolve(id);
    if (m_scene == nullptr || key.is_none()) return nullptr;
    auto texture = m_scene->Texture(*key);
    return texture.is_some() ? (*texture).as_raw_ptr() : nullptr;
}

const SceneRenderTarget* SceneResourceIndex::renderTarget(SceneRenderTargetId id) const {
    auto key = m_render_target_ids.Resolve(id);
    if (m_scene == nullptr || key.is_none()) return nullptr;
    auto target = m_scene->RenderTarget(*key);
    return target.is_some() ? (*target).as_raw_ptr() : nullptr;
}

SceneRenderTarget* SceneResourceIndex::mutableRenderTarget(SceneRenderTargetId id) const {
    auto key = m_render_target_ids.Resolve(id);
    if (m_scene == nullptr || key.is_none()) return nullptr;
    auto target = m_scene->RenderTargetMut(*key);
    return target.is_some() ? (*target).as_raw_ptr() : nullptr;
}

SceneCamera* SceneResourceIndex::camera(SceneCameraId id) const {
    auto key = m_camera_ids.Resolve(id);
    if (m_scene == nullptr || key.is_none()) return nullptr;
    auto camera = m_scene->CameraMut(*key);
    return camera.is_some() ? (*camera).as_raw_ptr() : nullptr;
}

void RenderSceneSnapshot::Rebuild(Scene& scene, RenderSceneVersion version) {
    m_version = version;

    m_render_items.clear();
    m_texture_descs.clear();
    m_render_target_descs.clear();
    m_shadow_definitions.clear();
    m_shadow_casters.clear();
    m_render_item_ids.clear();
    m_texture_desc_ids.clear();
    m_render_target_desc_ids.clear();
    m_source_layer_items.clear();
    m_material_render_items.clear();
    m_mesh_render_items.clear();
    m_link_sources.clear();
    m_link_source_ids.clear();
    m_linked_layer_ids.clear();

    collect_linked_ids_from_scene(scene, m_linked_layer_ids);
    ensure_snapshot_link_render_targets(scene, m_linked_layer_ids);
    scene.PublishResourceDefinitions();
    scene.RefreshResourceIndex();

    const auto& index = scene.ResourceIndex();

    for (const auto& definition : scene.ShadowDefinitions()) {
        m_shadow_definitions.push(definition.Clone());
    }

    Vec<String> texture_keys;
    auto        texture_names = scene.TextureNames();
    texture_keys.reserve(texture_names.len());
    for (usize name_index {}; name_index < texture_names.len(); ++name_index) {
        texture_keys.push(texture_names[name_index].clone());
    }
    rstd::slice_::sort_unstable(texture_keys.as_mut_slice().as_mut_ref());

    for (usize key_index {}; key_index < texture_keys.len(); ++key_index) {
        const auto& key = texture_keys[key_index];
        auto        id  = RenderTextureDescId {
            .index      = rstd::as_cast<u32>(m_texture_descs.len()),
            .generation = version.value,
        };
        auto scene_id      = index.textureId(key.as_str()).unwrap_or(SceneTextureId {});
        auto desc          = scene.Texture(key.as_str());
        auto video_control = scene.VideoControl(key.as_str());
        (void)m_texture_desc_ids.insert(key.clone(), id);
        m_texture_descs.push(RenderTextureDescRecord {
            .id               = id,
            .scene_texture    = scene_id,
            .key              = key.clone(),
            .desc             = desc.is_some() ? (**desc).clone() : SceneTexture {},
            .content_revision = scene.TextureContentRevision(key.as_str()),
            .video_control    = rstd::move(video_control),
        });
    }

    Vec<String> render_target_keys;
    auto        render_target_names = scene.RenderTargetNames();
    render_target_keys.reserve(render_target_names.len());
    for (usize name_index {}; name_index < render_target_names.len(); ++name_index) {
        render_target_keys.push(render_target_names[name_index].clone());
    }
    rstd::slice_::sort_unstable(render_target_keys.as_mut_slice().as_mut_ref());

    for (usize key_index {}; key_index < render_target_keys.len(); ++key_index) {
        const auto& key = render_target_keys[key_index];
        auto        id  = RenderTargetDescId {
            .index      = rstd::as_cast<u32>(m_render_target_descs.len()),
            .generation = version.value,
        };
        auto scene_id = index.renderTargetId(key.as_str()).unwrap_or(SceneRenderTargetId {});
        auto desc     = scene.RenderTarget(key.as_str());
        (void)m_render_target_desc_ids.insert(key.clone(), id);
        m_render_target_descs.push(RenderTargetDescRecord {
            .id                  = id,
            .scene_render_target = scene_id,
            .key                 = key.clone(),
            .desc                = desc.is_some() ? (**desc).clone() : SceneRenderTarget {},
        });
    }

    auto append_render_item = [](auto& items_by_key, auto key, RenderItemId id) {
        auto items = items_by_key.get_mut(key);
        if (items.is_none()) {
            (void)items_by_key.insert(key, Vec<RenderItemId> {});
            items = items_by_key.get_mut(key);
        }
        (**items).emplace_back(id);
    };

    auto draw_items = index.DrawItems();
    for (usize item_index {}; item_index < draw_items.len(); ++item_index) {
        const auto& item = draw_items[item_index];
        if (! item.id.Valid()) continue;
        auto        id   = RenderItemId { .index      = rstd::as_cast<u32>(m_render_items.len()),
                                          .generation = version.value };
        const auto* node = index.node(item.node);
        Option<RenderTargetDescId> output_override;
        if (auto view = index.resolve(item.id)) {
            if (view->submesh != nullptr && ! view->submesh->output_override.is_empty()) {
                output_override = renderTargetDescId(view->submesh->output_override.as_str());
            }
        }

        auto source_layer =
            node != nullptr
                ? scene.ResolveLayerLinkSource(*node).unwrap_or(
                      node->WallpaperIdentity().unwrap_or(WallpaperLayerId { .value = i32(-1) }))
                : WallpaperLayerId { .value = i32(-1) };
        (void)m_render_item_ids.insert(scene_id_key(item.id), id);
        append_render_item(m_source_layer_items, source_layer.value, id);
        append_render_item(m_material_render_items, scene_id_key(item.material), id);
        append_render_item(m_mesh_render_items, scene_id_key(item.mesh), id);
        m_render_items.push(RenderItemRecord { .id              = id,
                                               .scene_draw_item = item.id,
                                               .scene_node      = item.node,
                                               .scene_mesh      = item.mesh,
                                               .scene_material  = item.material,
                                               .source_layer    = source_layer,
                                               .submesh_index   = item.submesh_index,
                                               .output_override = output_override });
        auto view = index.resolve(item.id);
        if (node == nullptr || ! node->shadow.cast || view.is_none() || view->material == nullptr ||
            ! view->material->shadow_variant || m_shadow_definitions.is_empty()) {
            continue;
        }
        m_shadow_casters.push(RenderShadowCasterRecord {
            .render_item = id,
            .material    = (*view->material->shadow_variant).clone(),
        });
    }

    auto linked_ids = m_linked_layer_ids.iter();
    for (auto next = linked_ids.next(); next.is_some(); next = linked_ids.next()) {
        auto id      = **next;
        auto key     = GenLinkTex(rstd::as_cast<isize>(id));
        auto desc_id = renderTargetDescId(key.as_str());
        if (! desc_id) continue;

        auto record_index = rstd::as_cast<u32>(m_link_sources.len());
        (void)m_link_source_ids.insert(id, record_index);
        m_link_sources.push(RenderLinkSourceRecord {
            .source_layer      = WallpaperLayerId { .value = id },
            .scene_node        = scene.RegisteredLayerLinkSourceId(WallpaperLayerId { .value = id })
                                     .unwrap_or(SceneNodeId {}),
            .render_target_key = rstd::move(key),
            .render_target     = *desc_id,
        });
    }
}

const RenderItemRecord* RenderSceneSnapshot::renderItem(RenderItemId id) const {
    if (! valid_render_index(id, m_version.value, m_render_items.len().to_primitive()))
        return nullptr;
    return &m_render_items[index_from_id(id.index)];
}

const RenderTextureDescRecord* RenderSceneSnapshot::textureDesc(RenderTextureDescId id) const {
    if (! valid_render_index(id, m_version.value, m_texture_descs.len().to_primitive()))
        return nullptr;
    return &m_texture_descs[index_from_id(id.index)];
}

const RenderTargetDescRecord* RenderSceneSnapshot::renderTargetDesc(RenderTargetDescId id) const {
    if (! valid_render_index(id, m_version.value, m_render_target_descs.len().to_primitive()))
        return nullptr;
    return &m_render_target_descs[index_from_id(id.index)];
}

Option<RenderItemId> RenderSceneSnapshot::renderItemFor(SceneDrawItemId id) const {
    auto render_id = m_render_item_ids.get(scene_id_key(id));
    return render_id.is_some() ? Some<RenderItemId>(**render_id) : None();
}

Option<RenderTextureDescId> RenderSceneSnapshot::textureDescId(ref<str> key) const {
    auto id = m_texture_desc_ids.get(key);
    return id.is_some() ? Some<RenderTextureDescId>(**id) : None();
}

Option<RenderTargetDescId> RenderSceneSnapshot::renderTargetDescId(ref<str> key) const {
    auto id = m_render_target_desc_ids.get(key);
    return id.is_some() ? Some<RenderTargetDescId>(**id) : None();
}

slice<RenderItemId> RenderSceneSnapshot::renderItemsFor(WallpaperLayerId id) const {
    auto items = m_source_layer_items.get(id.value);
    return items.is_some() ? (**items).as_slice() : slice<RenderItemId> {};
}

slice<RenderItemId> RenderSceneSnapshot::renderItemsFor(SceneMaterialId id) const {
    auto items = m_material_render_items.get(scene_id_key(id));
    return items.is_some() ? (**items).as_slice() : slice<RenderItemId> {};
}

slice<RenderItemId> RenderSceneSnapshot::renderItemsFor(SceneMeshId id) const {
    auto items = m_mesh_render_items.get(scene_id_key(id));
    return items.is_some() ? (**items).as_slice() : slice<RenderItemId> {};
}

const RenderLinkSourceRecord* RenderSceneSnapshot::linkSource(WallpaperLayerId id) const {
    auto index = m_link_source_ids.get(id.value);
    if (index.is_none()) return nullptr;
    return &m_link_sources[index_from_id(**index)];
}

bool RenderSceneSnapshot::HasLinkConsumer(WallpaperLayerId id) const {
    return m_linked_layer_ids.contains(id.value);
}

RenderSceneSnapshot ExtractRenderSceneSnapshot(Scene& scene) {
    RenderSceneSnapshot snapshot;
    snapshot.Rebuild(scene, RenderSceneVersion { .value = next_render_scene_version() });
    return snapshot;
}

bool SceneAnimationCurve::Empty() const { return c0.is_empty() && c1.is_empty() && c2.is_empty(); }

i32 SceneAnimationCurve::EndFrame() const { return curve_end(*this); }

float SceneAnimationCurve::EvaluateScalar(float base, const SceneAnimationSample& sample) const {
    if (c0.is_empty()) return base;
    float value = eval_axis(c0.as_slice(), sample);
    return relative ? base + value : value;
}

Eigen::Vector3f SceneAnimationCurve::EvaluateVec3(const Eigen::Vector3f&      base,
                                                  const SceneAnimationSample& sample) const {
    if (Empty()) return base;
    Eigen::Vector3f value = base;
    if (! c0.is_empty())
        value.x() = relative ? base.x() + eval_axis(c0.as_slice(), sample)
                             : eval_axis(c0.as_slice(), sample);
    if (! c1.is_empty())
        value.y() = relative ? base.y() + eval_axis(c1.as_slice(), sample)
                             : eval_axis(c1.as_slice(), sample);
    if (! c2.is_empty())
        value.z() = relative ? base.z() + eval_axis(c2.as_slice(), sample)
                             : eval_axis(c2.as_slice(), sample);
    return value;
}

float SceneAnimationTrack::EvaluateScalar(float base) const {
    return curve->EvaluateScalar(base, playback->Sample());
}

Eigen::Vector3f SceneAnimationTrack::EvaluateVec3(const Eigen::Vector3f& base) const {
    return curve->EvaluateVec3(base, playback->Sample());
}

SceneAnimationPlayback::SceneAnimationPlayback(Arc<SceneAnimationClip> clip, bool start_paused)
    : m_clip(rstd::move(clip)) {
    m_start_paused = start_paused;
    m_loop         = clip_loops(*m_clip);
    m_mirror       = m_clip->Mode() == "mirror"_str;
    m_playing      = ! start_paused;
    if (m_clip->End() <= i32()) {
        m_loop   = false;
        m_mirror = false;
    }
}

auto SceneShaderValueAnimation::Share() const -> SceneShaderValueAnimation {
    return {
        .base  = base,
        .track = track.is_some() ? Some(Arc<SceneAnimationTrack>::make((**track).Share())) : None(),
    };
}

namespace
{
double next_animation_pass(double at, double after, double period) {
    if (period <= 0.0) return at;
    double turns = f64((after - at) / period).floor().to_primitive() + 1.0;
    if (turns < 0.0) turns = 0.0;
    double pass = at + turns * period;
    while (pass <= after) pass += period;
    return pass;
}
} // namespace

void SceneAnimationPlayback::Advance(double runtime, Vec<SceneAnimationEvent>& out) {
    if (m_last_runtime.is_some() && *m_last_runtime == runtime) return;
    double delta = runtime;
    if (m_last_runtime.is_some()) {
        if (runtime < *m_last_runtime) {
            m_position_seconds = rstd::cmp::max(0.0, runtime);
            m_previous_frame   = m_position_seconds * static_cast<double>(m_clip->Fps()) - 0.5;
            delta              = 0.0;
        } else {
            delta = runtime - *m_last_runtime;
        }
    }
    m_last_runtime = Some(runtime);
    if (! m_playing) return;

    m_position_seconds += delta * static_cast<double>(m_rate);
    double       now    = m_position_seconds * static_cast<double>(m_clip->Fps());
    const double end    = static_cast<double>(m_clip->End().to_primitive());
    const double period = m_mirror ? 2.0 * end : end;
    if (! m_loop && ! m_mirror && end > 0.0 && now >= end) {
        now                = end;
        m_position_seconds = end / static_cast<double>(m_clip->Fps());
        m_playing          = false;
    }

    if (delta > 0.0 && end > 0.0 && now >= end) {
        if (m_loop || m_mirror) {
            const double first = next_animation_pass(end, m_previous_frame, period);
            if (first <= now) {
                const auto count = f64((now - first) / period).floor() + f64(1.0);
                m_ended_count += rstd::as_cast<u64>(count);
            }
        } else if (m_previous_frame < end) {
            ++m_ended_count;
        }
    }

    struct Pass {
        double              at { 0.0 };
        SceneAnimationEvent event;
    };
    Vec<Pass> passed;
    auto      append_passes = [&](const SceneAnimationEvent& event, double first, double repeat) {
        double at = repeat > 0.0 ? next_animation_pass(first, m_previous_frame, repeat) : first;
        while (at > m_previous_frame && at <= now) {
            passed.push(Pass { .at    = at,
                               .event = SceneAnimationEvent { .frame = event.frame,
                                                              .order = event.order,
                                                              .name  = event.name.clone() } });
            if (repeat <= 0.0) break;
            at += repeat;
        }
    };
    auto events = m_clip->Events();
    for (usize index {}; index < events.len(); ++index) {
        const auto&  event = events[index];
        const double frame = static_cast<double>(event.frame.to_primitive());
        if (! m_loop && ! m_mirror) {
            append_passes(event, frame, 0.0);
        } else {
            append_passes(event, frame, period);
            if (m_mirror && frame > 0.0 && frame < end) {
                append_passes(event, period - frame, period);
            }
        }
    }
    m_previous_frame = now;
    if (passed.is_empty()) return;
    rstd::slice_::sort_unstable_by(passed.as_mut_slice().as_mut_ref(),
                                   [](const Pass& left, const Pass& right) {
                                       if (left.at != right.at) return left.at < right.at;
                                       return left.event.order < right.event.order;
                                   });
    for (usize index {}; index < passed.len(); ++index) out.push(rstd::move(passed[index].event));
}

void SceneAnimationPlayback::Play() {
    if (! m_loop && ! m_mirror && m_clip->End() > i32() && Frame() >= FrameCount()) {
        m_position_seconds = 0.0;
        m_previous_frame   = -0.5;
    }
    m_playing = true;
}

void SceneAnimationPlayback::Pause() { m_playing = false; }

void SceneAnimationPlayback::Stop() {
    m_playing          = false;
    m_position_seconds = 0.0;
    m_previous_frame   = -0.5;
}

void SceneAnimationPlayback::SetFrame(i32 frame) { SetFrame(rstd::as_cast<float>(frame)); }

void SceneAnimationPlayback::SetFrame(float frame) {
    if (! f32(frame).is_finite()) return;
    float value = rstd::cmp::max(0.0f, frame);
    if (m_clip->End() > i32()) value = rstd::cmp::min(rstd::as_cast<float>(m_clip->End()), value);
    m_position_seconds = static_cast<double>(value) / static_cast<double>(m_clip->Fps());
    m_previous_frame   = static_cast<double>(value);
}

void SceneAnimationPlayback::SetRate(float rate) {
    if (f32(rate).is_finite() && rate > 0.0f) m_rate = rate;
}

i32 SceneAnimationPlayback::Frame() const {
    return i32(static_cast<rstd::int32_t>(f32(Sample().current).floor().to_primitive()));
}

double SceneAnimationPlayback::Duration() const {
    return m_clip->End() > i32() ? static_cast<double>(m_clip->End().to_primitive()) /
                                       static_cast<double>(m_clip->Fps())
                                 : 0.0;
}

auto SceneAnimationPlayback::Sample() const -> SceneAnimationSample {
    const i32 end   = m_clip->End();
    float     frame = static_cast<float>(m_position_seconds) * m_clip->Fps();
    if (end <= i32()) return { .current = frame, .end = end };

    const float end_frame = rstd::as_cast<float>(end);
    if (m_mirror) {
        const float period = 2.0f * end_frame;
        frame              = (f32(frame) % f32(period)).to_primitive();
        if (frame < 0.0f) frame += period;
        frame = frame <= end_frame ? frame : period - frame;
    } else if (m_loop) {
        frame = (f32(frame) % f32(end_frame)).to_primitive();
        if (frame < 0.0f) frame += end_frame;
    } else {
        frame = rstd::cmp::min(end_frame, rstd::cmp::max(0.0f, frame));
    }
    return { .current = frame, .end = end, .wraps = m_loop && m_clip->WrapLoop() };
}

void SceneAnimationSet::Register(SceneRef<SceneAnimationPlayback> playback) {
    bool found = false;
    for (const auto& value : m_players) found = found || value.as_ptr() == playback.as_ptr();
    if (found) return;
    if (! playback->Name().is_empty() && ! m_names.contains_key(playback->Name()))
        (void)m_names.insert(String::make(playback->Name()), playback.clone());
    m_players.push(rstd::move(playback));
}

void SceneAnimationSet::Register(String property, SceneRef<SceneAnimationPlayback> playback) {
    Register(playback.clone());
    (void)m_properties.insert(rstd::move(property), rstd::move(playback));
}

auto SceneAnimationSet::ForProperty(ref<str> property) const
    -> Option<SceneRef<SceneAnimationPlayback>> {
    auto playback = m_properties.get(property);
    return playback.is_some() ? Some((**playback).clone()) : None();
}

auto SceneAnimationSet::Named(ref<str> name) const -> Option<SceneRef<SceneAnimationPlayback>> {
    auto playback = m_names.get(name);
    return playback.is_some() ? Some((**playback).clone()) : None();
}

void SceneAnimationLayer::RegisterFieldAnimation(String field, SceneAnimationTrack track) {
    (void)m_fields.insert(rstd::move(field), rstd::move(track));
}

auto SceneAnimationLayer::FieldAnimation(ref<str> field) const -> Option<SceneAnimationTrack> {
    auto track = m_fields.get(field);
    return track.is_some() ? Some((**track).Share()) : None();
}

auto SceneAnimationLayer::NamedAnimation(ref<str> name) const
    -> Option<SceneRef<SceneAnimationPlayback>> {
    Option<SceneRef<SceneAnimationPlayback>> result;
    m_fields.iter().for_each([&](auto entry) {
        auto [field, track] = entry;
        (void)field;
        if (track->playback->Name() == name) result = Some(track->playback.clone());
    });
    return result;
}

void SceneAnimationLayer::SampleFields() {
    if (auto track = FieldAnimation("blend"_str); track.is_some())
        SetBlend(track->EvaluateScalar(m_blend));
    if (auto track = FieldAnimation("rate"_str); track.is_some())
        SetRate(track->EvaluateScalar(m_rate));
    if (auto track = FieldAnimation("visible"_str); track.is_some())
        SetVisible(track->EvaluateScalar(m_visible ? 1.0f : 0.0f) >= 0.5f);
}

void SceneAnimationSet::Advance(SceneNode& owner, double runtime,
                                Vec<SceneAnimationEventDispatch>& events) {
    Vec<SceneAnimationEvent> passed;
    for (const auto& playback : m_players) {
        passed.clear();
        playback->Advance(runtime, passed);
        for (auto& event : passed)
            events.push(SceneAnimationEventDispatch { .node = &owner, .event = rstd::move(event) });
    }
}

void SceneNode::RegisterAnimation(SceneRef<SceneAnimationPlayback> playback) {
    m_animations.Register(rstd::move(playback));
}

void SceneNode::BindFieldAnimation(String field, SceneRef<SceneAnimationPlayback> playback) {
    m_animations.Register(rstd::move(field), rstd::move(playback));
}

void SceneNode::SetFieldAnimation(String field, SceneNodeAnimationTarget target,
                                  SceneAnimationTrack track, Eigen::Vector3f vector_base,
                                  float scalar_base) {
    BindFieldAnimation(field.clone(), track.playback.clone());
    for (auto& binding : m_field_animation_tracks) {
        if (binding.field != field.as_str()) continue;
        binding = SceneNodeFieldAnimation { .field       = rstd::move(field),
                                            .target      = target,
                                            .track       = rstd::move(track),
                                            .vector_base = vector_base,
                                            .scalar_base = scalar_base };
        return;
    }
    m_field_animation_tracks.push(SceneNodeFieldAnimation { .field       = rstd::move(field),
                                                            .target      = target,
                                                            .track       = rstd::move(track),
                                                            .vector_base = vector_base,
                                                            .scalar_base = scalar_base });
}

void SceneNode::SetOriginAnimation(SceneAnimationTrack track) {
    SetFieldAnimation(
        "origin"_Str, SceneNodeAnimationTarget::Origin, rstd::move(track), m_translate, 0.0f);
}

void SceneNode::SetScaleAnimation(SceneAnimationTrack track) {
    SetFieldAnimation(
        "scale"_Str, SceneNodeAnimationTarget::Scale, rstd::move(track), m_scale, 0.0f);
}

void SceneNode::SetRotationAnimation(SceneAnimationTrack track) {
    SetFieldAnimation(
        "angles"_Str, SceneNodeAnimationTarget::Rotation, rstd::move(track), m_rotation, 0.0f);
}

void SceneNode::SetAlphaAnimation(SceneAnimationTrack track) {
    SetFieldAnimation("alpha"_Str,
                      SceneNodeAnimationTarget::Alpha,
                      rstd::move(track),
                      Eigen::Vector3f::Zero(),
                      m_base_alpha);
}

auto SceneNode::FieldAnimation(ref<str> field) const -> Option<SceneRef<SceneAnimationPlayback>> {
    return m_animations.ForProperty(field);
}

bool SceneNode::HasFieldAnimationTrack(ref<str> field) const {
    for (const auto& binding : m_field_animation_tracks) {
        if (binding.field == field) return true;
    }
    return false;
}

auto SceneNode::NamedAnimation(ref<str> name) const -> Option<SceneRef<SceneAnimationPlayback>> {
    return m_animations.Named(name);
}

void SceneNode::RegisterAnimationLayer(SceneRef<SceneAnimationLayer> layer) {
    m_animation_layers.push(rstd::move(layer));
}

auto SceneNode::AnimationLayer(ref<str> name) const -> Option<SceneRef<SceneAnimationLayer>> {
    Option<SceneRef<SceneAnimationLayer>> result;
    for (const auto& layer : m_animation_layers)
        if (layer->Name() == name) result = Some(layer.clone());
    return result;
}

auto SceneNode::AnimationLayer(usize index) const -> Option<SceneRef<SceneAnimationLayer>> {
    return index < m_animation_layers.len() ? Some(m_animation_layers[index].clone()) : None();
}

void SceneNode::TickFieldAnimations(double runtime, Vec<SceneAnimationEventDispatch>& events) {
    m_animations.Advance(*this, runtime, events);
    for (const auto& layer : m_animation_layers) layer->SampleFields();
    for (const auto& binding : m_field_animation_tracks) {
        switch (binding.target) {
        case SceneNodeAnimationTarget::Origin:
            SetTranslate(binding.track.EvaluateVec3(binding.vector_base));
            break;
        case SceneNodeAnimationTarget::Scale:
            SetScale(binding.track.EvaluateVec3(binding.vector_base));
            break;
        case SceneNodeAnimationTarget::Rotation:
            SetRotation(binding.track.EvaluateVec3(binding.vector_base));
            break;
        case SceneNodeAnimationTarget::Alpha:
            SetUserAlpha(binding.track.EvaluateScalar(binding.scalar_base));
            break;
        }
    }
}

auto SceneCameraPath::Origin() const -> Eigen::Vector3f {
    if (! node) return origin_base;
    return node->Translate() - path_translate_bias;
}

auto SceneCameraPath::Rotation() const -> Eigen::Vector3f {
    if (! node) return rotation_base;
    return node->Rotation() - path_rotation_bias;
}

void SceneCameraPath::SetOrigin(Eigen::Vector3f value) {
    if (! value.allFinite()) return;
    origin_base = value;
    if (node) node->SetTranslate(path_translate_bias + value);
}

void SceneCameraPath::SetRotation(Eigen::Vector3f value) {
    if (! value.allFinite()) return;
    rotation_base = value;
    if (node) node->SetRotation(path_rotation_bias + value);
}

void SceneCameraPath::CaptureViewport() {
    if (camera.is_none()) return;
    default_width  = (**camera).Width();
    default_height = (**camera).Height();
    default_fov    = (**camera).Fov();
}

void SceneCameraPath::ResetQueue() {
    queue_last_runtime = None();
    queue_index        = usize();
    queue_elapsed      = 0.0;
}

void SceneCameraPath::SetEnabled(bool value) {
    if (enabled == value) return;
    enabled = value;
    ResetQueue();
}

void SceneCameraPath::CaptureQueueBase() {
    if (camera.is_none()) return;
    const auto& value = **camera;
    queue_base        = value.AuthoredTransforms();
    queue_base_fov    = static_cast<float>(value.Fov());
    queue_base_zoom   = zoom_base;
    if (! perspective && default_width > 0.0 && value.Width() > 0.0)
        queue_base_zoom = static_cast<float>(default_width / value.Width());
}

void SceneCameraPath::SelectQueueClip(bool initial) {
    if (queue.is_empty()) return;
    if (queue_mode == SceneCameraPathQueueMode::Random) {
        queue_index = Random::get(usize(), queue.len() - usize(1));
    } else if (initial) {
        queue_index = usize();
    } else {
        queue_index = (queue_index + usize(1)) % queue.len();
    }
    queue_elapsed = 0.0;
    CaptureQueueBase();
}

bool SceneCameraPath::ApplyQueueClip(float frame) {
    if (camera.is_none() || queue.is_empty()) return false;
    const auto& clip   = queue[queue_index];
    auto        sample = SceneAnimationSample {
        .current = rstd::cmp::min(rstd::as_cast<float>(clip.length), rstd::cmp::max(0.0f, frame)),
        .end     = clip.length,
    };
    auto evaluate_vec3 = [&](const Option<Arc<SceneAnimationCurve>>& curve,
                             const Eigen::Vector3d&                  base) -> Eigen::Vector3d {
        return curve.is_some() ? (**curve).EvaluateVec3(base.cast<float>(), sample).cast<double>()
                               : base;
    };
    auto evaluate_scalar = [&](const Option<Arc<SceneAnimationCurve>>& curve, float base) {
        return curve.is_some() ? (**curve).EvaluateScalar(base, sample) : base;
    };

    auto transforms = SceneCameraTransforms {
        .eye    = evaluate_vec3(clip.eye, queue_base.eye),
        .center = evaluate_vec3(clip.center, queue_base.center),
        .up     = evaluate_vec3(clip.up, queue_base.up),
    };
    if (! (**camera).SetAuthoredTransforms(transforms)) return false;

    if (perspective) {
        float fov = evaluate_scalar(clip.fov, queue_base_fov);
        if (fov > 0.0f) (**camera).SetFov(fov);
    } else {
        float zoom = rstd::cmp::max(0.001f, evaluate_scalar(clip.zoom, queue_base_zoom));
        (**camera).SetWidth(default_width / static_cast<double>(zoom));
        (**camera).SetHeight(default_height / static_cast<double>(zoom));
    }
    (**camera).Update();
    return true;
}

bool SceneCameraPath::TickQueue(double runtime) {
    if (queue.is_empty()) return false;
    if (queue_last_runtime.is_none() || runtime < *queue_last_runtime) {
        SelectQueueClip(true);
        queue_last_runtime = Some(runtime);
        return ApplyQueueClip(0.0f);
    }

    double delta        = runtime - *queue_last_runtime;
    queue_last_runtime  = Some(runtime);
    usize zero_duration = usize();
    while (delta > 0.0) {
        const auto& clip     = queue[queue_index];
        double      duration = clip.Duration();
        if (clip.loop && duration > 0.0) {
            queue_elapsed = f64(queue_elapsed + delta).rem_euclid(f64(duration)).to_primitive();
            break;
        }
        double remaining = rstd::cmp::max(0.0, duration - queue_elapsed);
        if (remaining > 0.0 && delta < remaining) {
            queue_elapsed += delta;
            break;
        }
        if (remaining > 0.0) {
            queue_elapsed = duration;
            (void)ApplyQueueClip(rstd::as_cast<float>(clip.length));
            delta -= remaining;
            zero_duration = usize();
        } else {
            ++zero_duration;
            if (zero_duration >= queue.len()) break;
        }
        SelectQueueClip(false);
    }

    const auto& clip = queue[queue_index];
    return ApplyQueueClip(static_cast<float>(queue_elapsed) * clip.fps);
}

bool SceneCameraPath::ApplyDefault() {
    if (camera.is_none()) return false;
    auto& value = **camera;
    if (default_lookat) {
        value.SetLookAt(
            default_eye.cast<double>(), default_center.cast<double>(), default_up.cast<double>());
    } else if (node) {
        value.AttatchNode(node);
    }
    if (node) {
        node->SetTranslate(default_translate);
        node->SetRotation(default_rotation);
    }
    value.SetWidth(default_width);
    value.SetHeight(default_height);
    if (default_fov > 0.0) value.SetFov(default_fov);
    value.Update();
    return true;
}

bool SceneCameraPath::Tick(double runtime) {
    if (camera.is_none()) return false;
    auto& value = **camera;
    if (! enabled) return ApplyDefault();

    if (! queue.is_empty()) return TickQueue(runtime);

    if (! lookat_tracks.is_empty()) {
        auto key = eval_lookat_tracks(lookat_tracks.as_slice(), runtime, lookat_fps);
        if (! key) return false;
        value.SetLookAt(
            key->eye.cast<double>(), key->center.cast<double>(), key->up.cast<double>());
        if (fov_base > 0.0f) value.SetFov(fov_base);
        value.Update();
        return true;
    }

    if (! node) return false;
    value.AttatchNode(node);

    auto origin = origin_track.is_some() ? origin_track->EvaluateVec3(origin_base) : origin_base;
    auto rotation =
        rotation_track.is_some() ? rotation_track->EvaluateVec3(rotation_base) : rotation_base;
    node->SetTranslate(path_translate_bias + origin);
    node->SetRotation(path_rotation_bias + rotation);

    if (perspective) {
        float fov = fov_track.is_some() ? fov_track->EvaluateScalar(fov_base) : fov_base;
        if (fov > 0.0f) value.SetFov(fov);
    } else {
        float zoom = zoom_track.is_some() ? zoom_track->EvaluateScalar(zoom_base) : zoom_base;
        zoom       = rstd::cmp::max(0.001f, zoom);
        value.SetWidth(default_width / static_cast<double>(zoom));
        value.SetHeight(default_height / static_cast<double>(zoom));
    }
    value.Update();
    return true;
}

Scene::Scene()
    : m_scene_graph(Box<SceneNode>::make()),
      m_resource_generation(next_scene_resource_generation()) {
    RegisterNode(*m_scene_graph);
    m_runtime.RegisterSystem(SceneTextureAnimationRuntime { m_texture_animations });
}
Scene::~Scene() = default;

SceneNodeId Scene::RegisterNode(SceneNode& node, Option<WallpaperLayerId> wallpaper) {
    if (! node.m_identity.Valid() || node.m_identity.generation != m_resource_generation) {
        node.m_identity = SceneNodeId {
            .index      = m_next_node_index,
            .generation = m_resource_generation,
        };
        ++m_next_node_index;
        node.m_draw_index = Some(m_draw_index.clone());
    }
    if (wallpaper.is_some()) {
        if (node.m_wallpaper_identity.is_some() &&
            node.m_wallpaper_identity->value != wallpaper->value) {
            rstd_error("scene node {} already belongs to wallpaper layer {}",
                       node.m_identity.index,
                       node.m_wallpaper_identity->value);
            return node.m_identity;
        }
        auto existing = m_wallpaper_node_ids.get(wallpaper->value);
        if (existing.is_some() && **existing != node.m_identity) {
            rstd_error("wallpaper layer {} already belongs to scene node {}",
                       wallpaper->value,
                       (**existing).index);
            return node.m_identity;
        }
        node.m_wallpaper_identity = wallpaper;
        node.m_id                 = wallpaper->value;
        (void)m_wallpaper_node_ids.insert(wallpaper->value, node.m_identity);
    }
    const auto key = scene_id_key(node.m_identity);
    if (node.m_wallpaper_identity.is_none() && ! node.Visible())
        (void)m_hidden_scene_node_ids.insert(key);
    else
        (void)m_hidden_scene_node_ids.remove(key);
    return node.m_identity;
}

void Scene::RegisterLayerCompanions(SceneNode& node, slice<SceneRef<SceneNode>> companions) {
    if (companions.is_empty()) return;
    auto                     id = RegisterNode(node);
    Vec<SceneRef<SceneNode>> owned;
    owned.reserve(companions.len());
    for (const auto& companion : companions) owned.push(companion.clone());
    (void)m_layer_companions.insert(scene_id_key(id), rstd::move(owned));
}

bool Scene::RequestLayerDeletion(SceneNode& node) {
    auto* parent = node.Parent();
    if (! parent || &node == m_scene_graph.get()) return false;
    auto* ancestor = parent;
    while (ancestor && ancestor != m_scene_graph.get()) ancestor = ancestor->Parent();
    if (! ancestor) return false;
    for (const auto& pending : m_pending_layer_deletions)
        if (pending.as_ptr() == rstd::addressof(node)) return false;
    for (const auto& child : parent->GetChildren()) {
        if (child.as_ptr() != rstd::addressof(node)) continue;
        m_pending_layer_deletions.push(child.clone());
        return true;
    }
    return false;
}

void Scene::ProcessLayerDeletions() {
    if (m_pending_layer_deletions.is_empty()) return;
    auto pending = rstd::move(m_pending_layer_deletions);
    m_pending_layer_deletions.clear();
    Vec<SceneRef<SceneNode>> detached;
    Vec<SceneRef<SceneNode>> nodes;
    HashSet<SceneNode*>      visited;
    auto                     collect = [&](auto& self, const SceneRef<SceneNode>& node) -> void {
        if (! node || ! visited.insert(node.as_ptr().as_raw_ptr())) return;
        nodes.push(node.clone());
        auto companions = m_layer_companions.remove(scene_id_key(node->Identity()));
        if (companions.is_some()) {
            for (const auto& companion : *companions) {
                detached.push(companion.clone());
                self(self, companion);
            }
        }
        if (node->HasLayer()) {
            auto& layer = node->Layer();
            for (auto& prefill : layer->PrefillNodes()) self(self, prefill.sceneNode);
            for (usize i {}; i < layer->EffectCount(); ++i)
                for (auto& effect_node : layer->GetEffect(i)->Nodes())
                    self(self, effect_node->sceneNode);
            auto collect_effect = [&](const auto& effect) {
                if (! effect) return;
                for (auto& effect_node : effect->Nodes()) self(self, effect_node->sceneNode);
            };
            collect_effect(layer->FinalResolveEffect());
            collect_effect(layer->PublishedEffect());
            collect_effect(layer->VisibleResolveEffect());
        }
        for (const auto& child : node->GetChildren()) self(self, child);
    };
    for (const auto& node : pending) {
        detached.push(node.clone());
        collect(collect, node);
    }
    for (const auto& node : detached)
        if (auto* parent = node->Parent()) (void)parent->RemoveChild(*node);
    m_render_graph_dirty = true;
    RefreshResourceIndex();
    Vec<SceneRef<SceneNode>> removed;
    for (auto& node : nodes) {
        if (m_resource_index.nodeId(*node).is_some()) continue;
        node->Stop();
        node->ReleaseSoundControl();
        if (m_layer_removal_observer.is_some()) (**m_layer_removal_observer)(*node);
        removed.push(node.clone());
    }
    for (const auto& node : removed) m_retired_layer_nodes.push(node.clone());
    if (! RemoveDetachedNodeRegistrations(removed.as_slice())) {
        rstd_error("detached layers could not be unregistered");
        return;
    }
}

bool Scene::RemoveDetachedNodeRegistrations(slice<SceneRef<SceneNode>> nodes) {
    for (const auto& node : nodes) {
        if (! node) return false;
        auto id = node->Identity();
        if (id.Valid() && id.generation != m_resource_generation) return false;
        for (auto* parent = node.as_ptr().as_raw_ptr(); parent; parent = parent->Parent()) {
            if (parent == m_scene_graph.get()) return false;
        }
    }

    bool removed_camera_path = false;
    for (const auto& node : nodes) {
        for (auto& path : m_camera_paths) {
            if (path->node != node.as_ptr().as_raw_ptr()) continue;
            path->SetEnabled(false);
            removed_camera_path = true;
        }
    }
    if (removed_camera_path) TickCameraPaths();
    m_camera_paths.retain([&](const SceneRef<SceneCameraPath>& path) {
        for (const auto& node : nodes)
            if (path->node == node.as_ptr().as_raw_ptr()) return false;
        return true;
    });
    m_lights.retain([&](const Box<SceneLight>& light) {
        for (const auto& node : nodes)
            if (light->node() == node.as_ptr().as_raw_ptr()) return false;
        return true;
    });

    Vec<SceneNodeId>        ids;
    HashSet<rstd::uint64_t> seen;
    for (const auto& node : nodes) {
        auto id = node->Identity();
        if (! id.Valid() || seen.contains(scene_id_key(id))) continue;
        (void)seen.insert(scene_id_key(id));
        ids.push(SceneNodeId(id));
        (void)RemoveNodeUserBindings(id);
        (void)RemoveNodeMaterialBindings(id);
        (void)m_particle_override_user_index.Remove(id);
        (void)m_sound_volume_user_index.Remove(id);
        (void)m_camera_path_user_index.Remove(id);
        m_transform_updaters.retain([&](const TransformUpdater& updater) {
            return updater.owner != id;
        });
        (void)RemoveNodeUniformSources(id);
        (void)RemoveNodeImageEffects(id);
        (void)m_layer_companions.remove(scene_id_key(id));
        (void)m_hidden_scene_node_ids.remove(scene_id_key(id));

        auto link = m_node_link_sources.remove(scene_id_key(id));
        if (link.is_some()) {
            auto source = m_layer_link_source_ids.get(link->value);
            if (source.is_some() && **source == id) {
                (void)m_layer_link_source_ids.remove(link->value);
                (void)m_layer_link_source_nodes.remove(link->value);
                (void)m_layer_link_source_extents.remove(link->value);
            }
        }
        if (node->m_wallpaper_identity.is_some()) {
            auto layer = node->m_wallpaper_identity->value;
            auto owner = m_wallpaper_node_ids.get(layer);
            if (owner.is_some() && **owner == id) {
                (void)m_wallpaper_node_ids.remove(layer);
                (void)m_static_elidable_layer_ids.remove(layer);
                (void)m_visibility_elidable_layer_ids.remove(layer);
            }
            node->m_wallpaper_identity = None();
        }
        node->m_identity   = {};
        node->m_draw_index = None();
    }
    if (ids.is_empty()) return true;
    (void)RemoveNodeRenderTargetsImpl(ids.as_slice(), false);
    (void)RemoveNodeCamerasImpl(ids.as_slice(), false);
    RebuildElidableLayerIds();
    m_render_graph_dirty = true;
    RefreshResourceIndex();
    return true;
}

SceneEffectId Scene::RegisterEffect(SceneNodeId owner, SceneNodeLayer& layer,
                                    SceneRef<SceneImageEffect> effect) {
    if (! effect) return {};
    if (! owner.Valid() || owner.generation != m_resource_generation) return {};
    if (! effect->id.Valid() || effect->id.generation != m_resource_generation ||
        ! m_image_effects.contains_key(scene_id_key(effect->id.index, effect->id.generation))) {
        effect->id = SceneEffectId {
            .index      = m_next_effect_index,
            .generation = m_resource_generation,
        };
        ++m_next_effect_index;
    }
    const auto effect_key = scene_id_key(effect->id.index, effect->id.generation);
    auto       previous   = m_image_effects.get(effect_key);
    if (previous.is_none() || (**previous).owner != owner) {
        if (previous.is_some()) {
            auto old_key   = scene_id_key((**previous).owner);
            auto old_owner = m_node_image_effects.get_mut(old_key);
            if (old_owner.is_some()) {
                (*old_owner)->retain([&](const SceneEffectId& id) {
                    return id != effect->id;
                });
                if ((*old_owner)->is_empty()) (void)m_node_image_effects.remove(old_key);
            }
        }
        auto entries = m_node_image_effects.get_mut(scene_id_key(owner));
        if (entries.is_none()) {
            (void)m_node_image_effects.insert(scene_id_key(owner), Vec<SceneEffectId> {});
            entries = m_node_image_effects.get_mut(scene_id_key(owner));
        }
        (*entries)->push(SceneEffectId(effect->id));
    }
    effect->owner = owner;
    (void)m_image_effects.insert(effect_key,
                                 ImageEffectRecord {
                                     .owner  = owner,
                                     .layer  = rstd::addressof(layer),
                                     .effect = effect.clone(),
                                 });
    return effect->id;
}

usize Scene::RemoveNodeImageEffects(SceneNodeId owner) {
    if (! owner.Valid() || owner.generation != m_resource_generation) return usize();
    auto entries = m_node_image_effects.remove(scene_id_key(owner));
    if (entries.is_none()) return usize();
    for (const auto& id : *entries)
        (void)m_image_effects.remove(scene_id_key(id.index, id.generation));
    return entries->len();
}

String Scene::NodeResourceKey(SceneNodeId node, ref<str> role) const {
    if (! node.Valid() || node.generation != m_resource_generation) return String {};
    return rstd::format("_rt_node_{}_{}", node.index, role);
}

String Scene::EffectResourceKey(SceneEffectId effect, ref<str> local_name) const {
    if (! effect.Valid() || effect.generation != m_resource_generation) return String {};
    return rstd::format("_rt_effect_{}_{}", effect.index, local_name);
}

void Scene::RegisterTexture(String name, SceneTexture texture) {
    auto previous = m_textures.get(name.as_str());
    m_named_resources_dirty |= ! previous;
    m_texture_animations_dirty |= texture.isSprite || (previous && (*previous)->isSprite);
    vrento::resource::TextureRequest request {
        .kind       = vrento::resource::TextureRequestKind::Imported,
        .name       = name.clone(),
        .definition = Some(vrento::resource::TextureDefinition { .sample = texture.sample })
    };
    texture.resource = previous ? (*previous)->resource.clone()
                                : vrento::resource::TextureResourceRef(request.clone());
    if (previous) {
        if (! vrento::resource::SameTextureRequest(texture.resource.definition(), request))
            texture.resource = texture.resource.with_definition(rstd::move(request));
        m_parsed_images = Arc<rstd::sync::Mutex<SceneImageSource::ParsedImages>>::make(
            SceneImageSource::ParsedImages {});
    }
    auto revision = m_texture_content_revisions.get_mut(name.as_str());
    if (revision.is_some()) {
        ++**revision;
    } else {
        (void)m_texture_content_revisions.insert(name.clone(), u64(1));
    }
    if (texture.isVideo) {
        auto control_key = texture.url.is_empty() ? name.clone() : texture.url.clone();
        if (! m_video_controls.contains_key(control_key.as_str())) {
            (void)m_video_controls.insert(rstd::move(control_key), Arc<VideoPlaybackState>::make());
        }
    }
    if (! m_textures.contains_key(name.as_str())) m_texture_names.push(name.clone());
    (void)m_textures.insert(rstd::move(name), rstd::move(texture));
}

bool Scene::RemoveTexture(ref<str> name) {
    auto removed = m_textures.remove(name);
    if (! removed) return false;
    if (removed->isVideo) {
        auto control_key = removed->url.is_empty() ? String::make(name) : removed->url.clone();
        bool used {};
        for (const auto& [key, texture] : m_textures.iter())
            if (texture->isVideo && (texture->url.is_empty() ? *key : texture->url) == control_key)
                used = true;
        if (! used) (void)m_video_controls.remove(control_key.as_str());
    }
    m_texture_names.retain([&](const String& key) {
        return key != name;
    });
    // Recreated names must not match an older prepared content revision.
    (void)m_runtime_images.remove(name);
    m_parsed_images = Arc<rstd::sync::Mutex<SceneImageSource::ParsedImages>>::make(
        SceneImageSource::ParsedImages {});
    m_render_graph_dirty    = true;
    m_named_resources_dirty = true;
    m_texture_animations_dirty |= removed->isSprite;
    RefreshResourceIndex();
    return true;
}
bool Scene::RemoveRenderTarget(ref<str> name) {
    if (! m_render_targets.remove(name)) return false;
    auto owner = m_render_target_owners.remove(name);
    if (owner.is_some()) {
        auto key   = scene_id_key(*owner);
        auto names = m_node_render_targets.get_mut(key);
        if (names.is_some()) {
            (*names)->retain([&](const String& value) {
                return value != name;
            });
            if ((*names)->is_empty()) (void)m_node_render_targets.remove(key);
        }
    }
    m_render_target_names.retain([&](const String& key) {
        return key != name;
    });
    (void)m_render_target_dirty_events.remove(name);
    m_render_graph_dirty    = true;
    m_named_resources_dirty = true;
    RefreshResourceIndex();
    return true;
}

auto Scene::Texture(ref<str> name) const -> Option<ref<SceneTexture>> {
    return m_textures.get(name);
}

auto Scene::TextureContentRevision(ref<str> name) const -> u64 {
    auto revision = m_texture_content_revisions.get(name);
    return revision.is_some() ? **revision : u64();
}

auto Scene::VideoControl(ref<str> name) const -> Option<Arc<VideoPlaybackState>> {
    auto control = m_video_controls.get(name);
    if (control.is_some()) return Some((*control)->clone());
    auto texture = m_textures.get(name);
    if (texture.is_none() || ! (**texture).isVideo || (**texture).url.is_empty()) return None();
    auto key = (**texture).url.as_str();
    control  = m_video_controls.get(key);
    return control.is_some() ? Some((*control)->clone()) : None<Arc<VideoPlaybackState>>();
}

void Scene::RegisterRenderTarget(String name, SceneRenderTarget target) {
    if (m_render_target_owners.contains_key(name.as_str())) {
        rstd_error("render target '{}' belongs to a scene node", name);
        return;
    }
    WriteRenderTarget(rstd::move(name), rstd::move(target));
}

bool Scene::RegisterNodeRenderTarget(SceneNodeId owner, String name, SceneRenderTarget target) {
    if (! owner.Valid() || owner.generation != m_resource_generation) return false;
    auto existing_owner = m_render_target_owners.get(name.as_str());
    if (m_render_targets.contains_key(name.as_str())) {
        if (existing_owner.is_none() || **existing_owner != owner) {
            rstd_error("render target '{}' already belongs to another owner", name);
            return false;
        }
    } else {
        auto node_targets = m_node_render_targets.get_mut(scene_id_key(owner));
        if (node_targets.is_none()) {
            (void)m_node_render_targets.insert(scene_id_key(owner), Vec<String> {});
            node_targets = m_node_render_targets.get_mut(scene_id_key(owner));
        }
        (*node_targets)->push(name.clone());
        (void)m_render_target_owners.insert(name.clone(), owner);
    }
    WriteRenderTarget(rstd::move(name), rstd::move(target));
    return true;
}

usize Scene::RemoveNodeRenderTargets(slice<SceneNodeId> owners) {
    return RemoveNodeRenderTargetsImpl(owners, true);
}

usize Scene::RemoveNodeRenderTargetsImpl(slice<SceneNodeId> owners, bool rebuild) {
    HashSet<String> removed;
    for (const auto& owner : owners) {
        if (! owner.Valid() || owner.generation != m_resource_generation) continue;
        auto names = m_node_render_targets.remove(scene_id_key(owner));
        if (names.is_none()) continue;
        for (auto& name : *names) {
            if (! m_render_targets.remove(name.as_str())) continue;
            (void)m_render_target_owners.remove(name.as_str());
            (void)m_render_target_dirty_events.remove(name.as_str());
            (void)removed.insert(rstd::move(name));
        }
    }
    if (removed.is_empty()) return usize();
    m_render_target_names.retain([&](const String& name) {
        return ! removed.contains(name.as_str());
    });
    m_render_graph_dirty    = true;
    m_named_resources_dirty = true;
    if (rebuild) RefreshResourceIndex();
    return removed.len();
}

void Scene::WriteRenderTarget(String name, SceneRenderTarget target) {
    auto previous = m_render_targets.get(name.as_str());
    target.resource =
        previous ? (*previous)->resource.clone() : vrento::resource::TextureResourceRef {};
    target.msaa_resource =
        previous ? (*previous)->msaa_resource.clone() : vrento::resource::TextureResourceRef {};
    target.depth_resource =
        previous ? (*previous)->depth_resource.clone() : vrento::resource::TextureResourceRef {};
    auto request = target.request(name.as_str());
    if (! target.resource.valid())
        target.resource = vrento::resource::TextureResourceRef(rstd::move(request));
    else if (! vrento::resource::SameTextureRequest(target.resource.definition(), request))
        target.resource = target.resource.with_definition(rstd::move(request));
    if (! previous) {
        m_render_target_names.push(name.clone());
        m_named_resources_dirty = true;
    }
    (void)m_render_targets.insert(rstd::move(name), rstd::move(target));
}

auto Scene::TextureResource(SceneTextureId id) const
    -> Option<vrento::resource::TextureResourceRef> {
    auto texture = m_resource_index.texture(id);
    return texture && texture->resource.valid() ? Some(texture->resource.clone()) : None();
}
auto Scene::TargetResource(SceneRenderTargetId id) const
    -> Option<vrento::resource::TextureResourceRef> {
    auto target = m_resource_index.renderTarget(id);
    return target && target->resource.valid() ? Some(target->resource.clone()) : None();
}
auto Scene::TargetResource(ref<str> name, vrento::resource::TextureRequestKind kind, u32 samples)
    -> Option<vrento::resource::TextureResourceRef> {
    auto target = m_render_targets.get_mut(name);
    if (! target) return None();
    auto& value = **target;
    auto& definition =
        kind == vrento::resource::TextureRequestKind::RenderTargetMsaa  ? value.msaa_resource
        : kind == vrento::resource::TextureRequestKind::DepthAttachment ? value.depth_resource
                                                                        : value.resource;
    auto key     = kind == vrento::resource::TextureRequestKind::RenderTargetMsaa
                       ? rstd::format("{}::msaa{}", name, samples)
                   : kind == vrento::resource::TextureRequestKind::DepthAttachment
                       ? rstd::format("{}::depth", name)
                       : String::make(name);
    auto request = value.request(key.as_str(), kind, samples);
    if (! definition.valid())
        definition = vrento::resource::TextureResourceRef(rstd::move(request));
    else if (! vrento::resource::SameTextureRequest(definition.definition(), request))
        definition = definition.with_definition(rstd::move(request));
    return Some(definition.clone());
}
void Scene::PublishResourceDefinitions() {
    for (const auto& key : m_render_target_names) (void)TargetResource(key.as_str());
}

auto Scene::RenderTarget(ref<str> name) const -> Option<ref<SceneRenderTarget>> {
    return m_render_targets.get(name);
}

auto Scene::RenderTargetMut(ref<str> name) -> Option<mut_ref<SceneRenderTarget>> {
    return m_render_targets.get_mut(name);
}

void Scene::RegisterUserTextBinding(String key, Box<dyn<FnMut<void(ref<str>)>>> setter,
                                    SceneNodeId owner) {
    if (owner.Valid() && owner.generation != m_resource_generation) return;
    m_text_user_index.Register(rstd::move(key), rstd::move(setter), owner);
}

bool Scene::ApplyUserTextBindings(ref<str> key, const Json& property) {
    if (SceneUserPropertyIsCaption(property)) return false;
    auto value = SceneJsonScalarString(SceneUserPropertyPayload(property));
    if (value.is_none()) return false;
    return m_text_user_index.Apply(key, value->as_str());
}

void Scene::RegisterUserPropertyBinding(String key, Box<dyn<FnMut<void(ref<Json>)>>> setter,
                                        SceneNodeId owner) {
    if (owner.Valid() && owner.generation != m_resource_generation) return;
    m_user_property_index.Register(rstd::move(key), rstd::move(setter), owner);
}

bool Scene::ApplyUserPropertyBindings(ref<str> key, const Json& property) {
    auto property_ref = ref<Json>::from_raw_parts(rstd::addressof(property));
    return m_user_property_index.Apply(key, property_ref);
}

usize Scene::RemoveNodeUserBindings(SceneNodeId owner) {
    if (! owner.Valid() || owner.generation != m_resource_generation) return usize();
    return m_text_user_index.Remove(owner) + m_user_property_index.Remove(owner);
}

void Scene::RegisterTransformUpdater(Box<dyn<FnMut<void(f64)>>> updater, SceneNodeId owner) {
    m_transform_updaters.push({ owner, rstd::move(updater) });
}

void Scene::RegisterShaderUserBinding(String key, SceneRef<SceneMaterial> material, String uniform,
                                      SceneNodeId owner) {
    if (owner.Valid() && owner.generation != m_resource_generation) return;
    m_shader_user_index.Register(
        rstd::move(key), ShaderUserBinding { rstd::move(material), rstd::move(uniform) }, owner);
}

auto Scene::ShaderUserBindings(ref<str> key) const -> Vec<ShaderUserBinding> {
    return m_shader_user_index.Snapshot(key);
}

void Scene::RegisterShaderComboUserBinding(String key, ShaderComboUserBinding binding,
                                           SceneNodeId owner) {
    if (owner.Valid() && owner.generation != m_resource_generation) return;
    m_shader_combo_user_index.Register(rstd::move(key), rstd::move(binding), owner);
}

auto Scene::ShaderComboUserBindings(ref<str> key) const -> Vec<ShaderComboUserBinding> {
    return m_shader_combo_user_index.Snapshot(key);
}

void Scene::RegisterMaterialTextureUserBinding(String key, MaterialTextureUserBinding binding,
                                               SceneNodeId owner) {
    if (owner.Valid() && owner.generation != m_resource_generation) return;
    m_material_texture_user_index.Register(rstd::move(key), rstd::move(binding), owner);
}

auto Scene::MaterialTextureUserBindings(ref<str> key) const -> Vec<MaterialTextureUserBinding> {
    return m_material_texture_user_index.Snapshot(key);
}

namespace
{

auto MakeImagePropertyBinding(const SceneRef<SceneNode>&     node,
                              slice<SceneRef<SceneMaterial>> materials)
    -> Scene::ImagePropertyBinding {
    Scene::ImagePropertyBinding binding { .node = node.clone() };
    binding.materials.reserve(materials.len());
    for (usize index {}; index < materials.len(); ++index) {
        binding.materials.push(materials[index].clone());
    }
    return binding;
}

} // namespace

void Scene::RegisterImageColorUserBinding(String key, const SceneRef<SceneNode>& node,
                                          slice<SceneRef<SceneMaterial>> materials) {
    auto owner = RegisterNode(*node);
    m_image_color_user_index.Register(
        rstd::move(key), MakeImagePropertyBinding(node, materials), owner);
}

void Scene::RegisterImageAlphaUserBinding(String key, const SceneRef<SceneNode>& node,
                                          slice<SceneRef<SceneMaterial>> materials) {
    auto owner = RegisterNode(*node);
    m_image_alpha_user_index.Register(
        rstd::move(key), MakeImagePropertyBinding(node, materials), owner);
}

auto Scene::ImageColorUserBindings(ref<str> key) const -> Vec<ImagePropertyBinding> {
    return m_image_color_user_index.Snapshot(key);
}

auto Scene::ImageAlphaUserBindings(ref<str> key) const -> Vec<ImagePropertyBinding> {
    return m_image_alpha_user_index.Snapshot(key);
}

auto Scene::ImageColorUserBindings(ref<str> key, SceneNodeId owner) const
    -> Vec<ImagePropertyBinding> {
    return m_image_color_user_index.Snapshot(key, owner);
}

auto Scene::ImageAlphaUserBindings(ref<str> key, SceneNodeId owner) const
    -> Vec<ImagePropertyBinding> {
    return m_image_alpha_user_index.Snapshot(key, owner);
}

usize Scene::RemoveNodeMaterialBindings(SceneNodeId owner) {
    if (! owner.Valid() || owner.generation != m_resource_generation) return usize();
    return m_shader_user_index.Remove(owner) + m_shader_combo_user_index.Remove(owner) +
           m_material_texture_user_index.Remove(owner) + m_image_color_user_index.Remove(owner) +
           m_image_alpha_user_index.Remove(owner);
}
void Scene::RegisterCamera(String name, SceneRef<SceneCamera> camera) {
    if (m_camera_owners.contains_key(name.as_str())) {
        rstd_error("camera '{}' belongs to a scene node", name);
        return;
    }
    m_named_resources_dirty |= m_camera_registry->Camera(name.as_str()).is_none();
    m_camera_registry->Register(rstd::move(name), rstd::move(camera));
}

bool Scene::RegisterNodeCamera(SceneNodeId owner, String name, SceneRef<SceneCamera> camera) {
    if (! owner.Valid() || owner.generation != m_resource_generation || ! camera) return false;
    auto existing_owner = m_camera_owners.get(name.as_str());
    if (m_camera_registry->Camera(name.as_str()).is_some()) {
        if (existing_owner.is_none() || **existing_owner != owner) {
            rstd_error("camera '{}' already belongs to another owner", name);
            return false;
        }
    } else {
        m_named_resources_dirty = true;
        auto cameras            = m_node_cameras.get_mut(scene_id_key(owner));
        if (cameras.is_none()) {
            (void)m_node_cameras.insert(scene_id_key(owner), Vec<String> {});
            cameras = m_node_cameras.get_mut(scene_id_key(owner));
        }
        (*cameras)->push(name.clone());
        (void)m_camera_owners.insert(name.clone(), owner);
    }
    m_camera_registry->Register(rstd::move(name), rstd::move(camera));
    return true;
}

Vec<String> Scene::RemoveNodeCameras(slice<SceneNodeId> owners) {
    return RemoveNodeCamerasImpl(owners, true);
}

Vec<String> Scene::RemoveNodeCamerasImpl(slice<SceneNodeId> owners, bool rebuild) {
    Vec<String>     names;
    HashSet<String> removed;
    for (const auto& owner : owners) {
        if (! owner.Valid() || owner.generation != m_resource_generation) continue;
        auto owned = m_node_cameras.remove(scene_id_key(owner));
        if (owned.is_none()) continue;
        for (auto& name : *owned) {
            (void)m_camera_owners.remove(name.as_str());
            (void)removed.insert(name.clone());
            names.push(rstd::move(name));
        }
    }
    if (names.is_empty()) return names;
    Vec<String> empty_links;
    m_linked_cameras.iter_mut().for_each([&](auto entry) {
        auto [source, linked] = entry;
        if (removed.contains(source->as_str())) {
            empty_links.push(source->clone());
            return;
        }
        linked->retain([&](const LinkedCamera& camera) {
            return ! removed.contains(camera.name.as_str());
        });
        if (linked->is_empty()) empty_links.push(source->clone());
    });
    for (const auto& source : empty_links) (void)m_linked_cameras.remove(source.as_str());
    Vec<i32> render_groups;
    for (auto [id, camera] : m_render_group_cameras.iter())
        if (removed.contains(camera->as_str())) render_groups.push(i32(*id));
    for (auto id : render_groups) (void)m_render_group_cameras.remove(id);
    m_camera_registry->Remove(names.as_slice());
    m_render_graph_dirty    = true;
    m_named_resources_dirty = true;
    if (rebuild) RefreshResourceIndex();
    return names;
}

auto Scene::Camera(ref<str> name) const -> Option<ref<SceneCamera>> {
    return m_camera_registry->Camera(name);
}

auto Scene::CameraMut(ref<str> name) -> Option<mut_ref<SceneCamera>> {
    return m_camera_registry->CameraMut(name);
}

auto Scene::CameraHandle(ref<str> name) const -> Option<SceneRef<SceneCamera>> {
    return m_camera_registry->Handle(name);
}

bool Scene::SetActiveCamera(ref<str> name) {
    auto next_camera = m_camera_registry->Camera(name);
    if (next_camera.is_none()) return false;
    auto active         = m_camera_registry->ActiveName();
    auto current_camera = ActiveCamera();
    if (current_camera.is_none() ||
        (**current_camera).IsPerspective() != (**next_camera).IsPerspective())
        m_render_graph_dirty = true;
    if (active.is_some() && *active != name) SetActiveCameraViewOffset(Eigen::Vector3d::Zero());
    m_camera_registry->SetActive(name);
    return true;
}

auto Scene::ActiveCamera() const -> Option<ref<SceneCamera>> {
    auto name = m_camera_registry->ActiveName();
    return name.is_some() ? Camera(*name) : None();
}

auto Scene::ActiveCameraHandle() const -> Option<SceneRef<SceneCamera>> {
    auto name = m_camera_registry->ActiveName();
    return name.is_some() ? CameraHandle(*name) : None();
}

auto Scene::ScreenToWorld(array<float, 2> position, Option<double> depth) -> Eigen::Vector3d {
    const Eigen::Vector3d fallback {
        static_cast<double>(position[usize()]) * m_ortho[usize()].to_primitive(),
        (1.0 - static_cast<double>(position[usize(1)])) * m_ortho[usize(1)].to_primitive(),
        0.0,
    };
    auto name = m_camera_registry->ActiveName();
    if (name.is_none()) return fallback;
    auto camera = CameraMut(*name);
    if (camera.is_none()) return fallback;
    const Eigen::Matrix4d inverse = (**camera).GetViewProjectionMatrix().inverse();
    if (! inverse.allFinite()) return fallback;
    const double          x    = static_cast<double>(position[usize()]) * 2.0 - 1.0;
    const double          y    = 1.0 - static_cast<double>(position[usize(1)]) * 2.0;
    const Eigen::Vector4d near = inverse * Eigen::Vector4d(x, y, depth.unwrap_or(0.0), 1.0);
    if (near.w() == 0.0) return fallback;
    const Eigen::Vector3d origin = near.head<3>() / near.w();
    if (depth.is_some()) return origin.allFinite() ? origin : fallback;
    const Eigen::Vector4d far = inverse * Eigen::Vector4d(x, y, 1.0, 1.0);
    if (far.w() == 0.0) return fallback;
    const Eigen::Vector3d direction = far.head<3>() / far.w() - origin;
    if (f64(direction.z()).abs().to_primitive() < 1e-10) return fallback;
    const Eigen::Vector3d world = origin - direction * (origin.z() / direction.z());
    return world.allFinite() ? world : fallback;
}

bool Scene::HitTestNode(SceneNode& node, array<float, 2> position) {
    node.UpdateTrans();
    const Eigen::Matrix4d transform = node.ModelTrans() * node.GeometryTransform();
    if (! transform.allFinite()) return false;
    const Eigen::Vector3d near       = ScreenToWorld(position, Some(0.0));
    const Eigen::Vector3d far        = ScreenToWorld(position, Some(1.0));
    const bool            has_camera = ActiveCamera().is_some();
    const Eigen::Vector3d direction =
        has_camera ? Eigen::Vector3d(far - near) : Eigen::Vector3d::UnitZ();
    Eigen::Matrix3d basis;
    basis.col(0) = transform.block<3, 1>(0, 0);
    basis.col(1) = transform.block<3, 1>(0, 1);
    basis.col(2) = -direction;
    if (! basis.allFinite()) return false;
    const auto inverse = basis.fullPivLu();
    if (! inverse.isInvertible()) return false;
    // Solve the quad's two axes and ray distance; a flat quad can have zero Z scale.
    const Eigen::Vector3d local = inverse.solve(near - transform.block<3, 1>(0, 3));
    if (! local.allFinite() || (has_camera && (local.z() < 0.0 || local.z() > 1.0))) return false;
    auto size = node.Size();
    if (size.x() == 0.0f && size.y() == 0.0f) size = Eigen::Vector2f(100.0f, 100.0f);
    return rstd::f64(local.x()).abs() <= rstd::f64(size.x()).abs() * rstd::f64(0.5) &&
           rstd::f64(local.y()).abs() <= rstd::f64(size.y()).abs() * rstd::f64(0.5);
}

auto Scene::ActiveCameraTransforms() const -> Option<SceneCameraTransforms> {
    auto camera = ActiveCamera();
    if (camera.is_none()) return None();
    return Some((**camera).AuthoredTransforms());
}

bool Scene::SetActiveCameraTransforms(const SceneCameraTransforms& transforms) {
    auto active = m_camera_registry->ActiveName();
    if (active.is_none()) return false;
    auto name = String::make(*active);
    {
        auto camera = CameraMut(name.as_str());
        if (camera.is_none() || ! (**camera).SetAuthoredTransforms(transforms)) return false;
    }
    UpdateLinkedCamera(name.as_str());
    return true;
}

bool SceneMaterial::SetShaderValueAnimation(String uniform_name, Arc<SceneAnimationTrack> track) {
    if (uniform_name.is_empty() || track->Empty()) return false;
    auto uniform_key = uniform_name.as_str();

    ShaderValue base;
    if (auto it = customShader.constValues.get(uniform_key); it.is_some()) {
        base = **it;
    } else if (customShader.shader) {
        if (auto it = (*customShader.shader)->default_uniforms.get(uniform_key); it.is_some()) {
            base = ShapeShaderValue(uniform_key, **it);
        }
    }
    if (base.size() == usize()) return false;

    (void)customShader.valueAnimations.insert(
        rstd::move(uniform_name),
        SceneShaderValueAnimation { .base = base, .track = Some(rstd::move(track)) });
    return true;
}

auto SceneMaterialCustomShader::Clone() const -> SceneMaterialCustomShader {
    SceneMaterialCustomShader cloned {
        .shader           = shader.clone(),
        .constValues      = constValues.clone(),
        .owned_parameters = owned_parameters.clone(),
        .variant          = variant.clone(),
        .value_version    = value_version,
    };
    struct PlaybackClone {
        const SceneAnimationPlayback*    source { nullptr };
        SceneRef<SceneAnimationPlayback> instance;
    };
    Vec<PlaybackClone> playbacks;
    valueAnimations.iter().for_each([&](auto entry) {
        auto [name, animation] = entry;
        SceneShaderValueAnimation value { .base = animation->base };
        if (animation->track.is_some()) {
            const auto& source_track    = **animation->track;
            const auto* source_playback = source_track.playback.as_ptr().as_raw_ptr();
            Option<SceneRef<SceneAnimationPlayback>> instance;
            for (const auto& candidate : playbacks) {
                if (candidate.source == source_playback) {
                    instance = Some(candidate.instance.clone());
                    break;
                }
            }
            if (instance.is_none()) {
                auto created = SceneRef<SceneAnimationPlayback>::make(
                    source_track.playback->Clip(), source_track.playback->StartsPaused());
                instance = Some(created.clone());
                playbacks.push(
                    PlaybackClone { .source = source_playback, .instance = rstd::move(created) });
            }
            value.track = Some(Arc<SceneAnimationTrack>::make(SceneAnimationTrack {
                .curve    = source_track.curve.clone(),
                .playback = rstd::move(*instance),
            }));
        }
        (void)cloned.valueAnimations.insert(name->clone(), rstd::move(value));
    });
    return cloned;
}

auto SceneMaterial::ShaderValueAnimation(ref<str> uniform_name) const
    -> Option<SceneRef<SceneAnimationPlayback>> {
    auto animation = customShader.valueAnimations.get(uniform_name);
    if (animation.is_none() || (**animation).track.is_none()) return None();
    return Some((**(**animation).track).playback.clone());
}

void SceneMaterial::RegisterAnimations(SceneNode& owner) const {
    customShader.valueAnimations.iter().for_each([&](auto entry) {
        auto [name, animation] = entry;
        (void)name;
        if (animation->track.is_some())
            owner.RegisterAnimation((**animation->track).playback.clone());
    });
}

void SceneMesh::RegisterAnimations(SceneNode& owner) const {
    for (const auto& material : m_materials) {
        if (material) material->RegisterAnimations(owner);
    }
}

bool SceneMesh::SetCardTexCoords(array<float, 2> uv_origin, array<float, 2> uv_extent) {
    if (m_data->submeshes.is_empty()) return false;
    auto& submesh = m_data->submeshes[usize()];
    if (submesh.vertex_arrays.is_empty()) return false;
    auto& vertex = submesh.vertex_arrays[usize()];
    if (vertex.VertexCount() != usize(4)) return false;
    auto byte_offset = vertex.AttributeOffset(WE_IN_TEXCOORD);
    if (byte_offset.is_none() || (*byte_offset % usize(sizeof(float))) != usize()) return false;

    const float u0 = uv_origin[usize()];
    const float v0 = uv_origin[usize(1)];
    const float u1 = u0 + uv_extent[usize()];
    const float v1 = v0 + uv_extent[usize(1)];
    // clang-format off
    const rstd::array<float, 8> tex_coord = {
        u0, v0,
        u0, v1,
        u1, v0,
        u1, v1,
    };
    // clang-format on

    const usize  float_offset = *byte_offset / usize(sizeof(float));
    const usize  stride       = vertex.OneSize();
    const float* data         = vertex.Data();
    if (data != nullptr && stride >= float_offset + usize(2)) {
        bool unchanged = true;
        for (usize i {}; i < usize(4); ++i) {
            const usize base = i * stride + float_offset;
            if (data[base.to_primitive()] != tex_coord[i * usize(2)] ||
                data[(base + usize(1)).to_primitive()] != tex_coord[i * usize(2) + usize(1)]) {
                unchanged = false;
                break;
            }
        }
        if (unchanged) return false;
    }

    if (! vertex.SetVertex(WE_IN_TEXCOORD, tex_coord.as_slice())) return false;
    submesh.geometry_snapshot = None();
    SetLayoutDirty();
    return true;
}

bool SceneMaterial::TickShaderValueAnimations() {
    bool changed = false;
    customShader.valueAnimations.iter_mut().for_each([&](auto entry) {
        auto [name, animation]   = entry;
        auto        uniform_name = name->as_str();
        ShaderValue value        = eval_shader_value_animation(*animation);
        if (auto it = customShader.constValues.get(uniform_name);
            it.is_some() && shader_values_equal(**it, value)) {
            return;
        }
        (void)customShader.constValues.insert(name->clone(), rstd::move(value));
        MirrorShaderValueToShadow(
            uniform_name, **customShader.constValues.get(uniform_name), false);
        changed = true;
    });
    if (changed) TouchShaderValues();
    return changed;
}

void SceneTextureAnimationRegistry::RegisterDraw(const Scene&                scene,
                                                 const SceneDrawItemRecord&  record,
                                                 HashMap<String, Animation>* previous,
                                                 const Entry*                previous_entry) {
    const auto& resources = scene.ResourceIndex();
    auto        draw      = resources.resolve(record.id);
    if (draw.is_none() || draw->node == nullptr || draw->material == nullptr) return;

    Entry entry { .node = draw->node };
    for (rstd::size_t index = 0; index < draw->material->textures.len().to_primitive(); ++index) {
        const auto& texture_key = draw->material->textures[usize(index)];
        auto        texture     = scene.Texture(texture_key.as_str());
        if (texture.is_none() || ! (**texture).isSprite ||
            (**texture).spriteAnim.numFrames() == usize())
            continue;

        auto texture_name = String::make(texture_key.as_str());
        auto animation    = m_animations.get_mut(texture_name.as_str());
        if (animation.is_none()) {
            auto previous_animation =
                previous ? previous->remove(texture_name.as_str()) : None<Animation>();
            auto value = previous_animation.is_some()
                             ? rstd::move(*previous_animation)
                             : Animation { .sprite = (**texture).spriteAnim.clone() };
            (void)m_animations.insert(texture_name.clone(), rstd::move(value));
            animation = m_animations.get_mut(texture_name.as_str());
        }
        if (animation.is_none()) continue;
        Binding binding { .texture    = rstd::move(texture_name),
                          .held_frame = (**animation).sprite.CurrentFrameIndex() };
        if (previous_entry && previous_entry->node == draw->node) {
            auto old = previous_entry->bindings.get(usize(index));
            if (old.is_some() && (**old).texture == binding.texture) {
                binding.held_frame  = (**old).held_frame;
                binding.was_playing = (**old).was_playing;
            }
        }
        (void)entry.bindings.insert(usize(index), rstd::move(binding));
    }
    if (! entry.bindings.is_empty()) (void)m_entries.insert(Key(record.id), rstd::move(entry));
}

void SceneTextureAnimationRegistry::Rebuild(const Scene& scene) {
    auto previous         = rstd::move(m_animations);
    auto previous_entries = rstd::move(m_entries);
    m_animations.clear();
    m_entries.clear();
    for (const auto& record : scene.ResourceIndex().DrawItems()) {
        auto entry = previous_entries.get(Key(record.id));
        RegisterDraw(
            scene, record, &previous, entry.is_some() ? rstd::addressof(**entry) : nullptr);
    }
}

void SceneTextureAnimationRegistry::Append(const Scene& scene, usize first_draw) {
    auto draw_items = scene.ResourceIndex().DrawItems();
    for (usize index = first_draw; index < draw_items.len(); ++index)
        RegisterDraw(scene, draw_items[index], nullptr, nullptr);
}

void SceneTextureAnimationRegistry::Advance(f64 delta) {
    HashSet<String> active;
    m_entries.iter_mut().for_each([&](auto entry) {
        auto [_, state] = entry;
        if (state->node == nullptr) return;
        const auto& override = state->node->TexAnim();
        const bool  playing  = override.playing && override.current_frame < 0;
        state->bindings.iter_mut().for_each([&](auto binding_entry) {
            auto [_, binding] = binding_entry;
            auto animation    = m_animations.get_mut(binding->texture.as_str());
            if (animation.is_none()) return;
            if (! playing && binding->was_playing) {
                binding->held_frame = (**animation).sprite.CurrentFrameIndex();
            }
            binding->was_playing = playing;
            if (playing) (void)active.insert(binding->texture.clone());
        });
    });

    active.iter().for_each([&](ref<String> texture) {
        auto animation = m_animations.get_mut(texture->as_str());
        if (animation.is_none()) return;
        const auto before = (**animation).sprite.CurrentFrameIndex();
        (void)(**animation).sprite.GetAnimateFrame(delta.to_primitive());
        if (before != (**animation).sprite.CurrentFrameIndex()) {
            ++(**animation).revision;
            if ((**animation).revision == u64()) (**animation).revision = u64(1);
        }
    });

    m_entries.iter_mut().for_each([&](auto entry) {
        auto [_, state] = entry;
        if (state->node == nullptr) return;
        const auto& override = state->node->TexAnim();
        const bool  playing  = override.playing && override.current_frame < 0;
        if (! playing) return;
        state->bindings.iter_mut().for_each([&](auto binding_entry) {
            auto [_, binding] = binding_entry;
            auto animation    = m_animations.get(binding->texture.as_str());
            if (animation.is_none()) return;
            binding->held_frame = (**animation).sprite.CurrentFrameIndex();
        });
    });
}

auto SceneTextureAnimationRegistry::Frame(SceneDrawItemId draw, usize texture_index) const
    -> Option<SceneTextureFrameView> {
    auto entry = m_entries.get(Key(draw));
    if (entry.is_none() || (**entry).node == nullptr) return None();
    auto binding = (**entry).bindings.get(texture_index);
    if (binding.is_none()) return None();
    auto animation = m_animations.get((**binding).texture.as_str());
    if (animation.is_none() || (**animation).sprite.numFrames() == usize()) return None();

    const auto&        override = (**entry).node->TexAnim();
    const SpriteFrame* frame;
    if (override.current_frame >= 0) {
        const auto selected = usize(static_cast<rstd::size_t>(override.current_frame)) %
                              (**animation).sprite.numFrames();
        frame               = rstd::addressof((**animation).sprite.GetFrame(selected));
    } else if (! override.playing) {
        const auto selected = (**binding).held_frame % (**animation).sprite.numFrames();
        frame               = rstd::addressof((**animation).sprite.GetFrame(selected));
    } else {
        frame = rstd::addressof((**animation).sprite.GetCurFrame());
    }
    return Some(SceneTextureFrameView {
        .rotation    = { frame->xAxis[usize()],
                         frame->xAxis[usize(1)],
                         frame->yAxis[usize()],
                         frame->yAxis[usize(1)] },
        .translation = { frame->x, frame->y },
        .image_slot  = usize(static_cast<rstd::size_t>(frame->imageId)),
        .revision    = (**animation).revision,
    });
}

void Scene::RebuildResourceIndex() {
    m_resource_index.Rebuild(*this, m_resource_generation);
    m_texture_animations.Rebuild(*this);
    m_draw_index->dirty        = false;
    m_named_resources_dirty    = false;
    m_texture_animations_dirty = false;
}

bool Scene::RefreshResourceIndex() {
    if (m_draw_index->dirty) {
        RebuildResourceIndex();
        return true;
    }
    const bool refreshed = m_named_resources_dirty || m_texture_animations_dirty;
    if (m_named_resources_dirty) m_resource_index.RebuildNamedResources();
    if (m_texture_animations_dirty) m_texture_animations.Rebuild(*this);
    m_named_resources_dirty    = false;
    m_texture_animations_dirty = false;
    return refreshed;
}

void Scene::AttachRuntimeNode(SceneNode& parent, SceneRef<SceneNode> node) {
    (void)RegisterNode(*node);
    auto*      attached    = node.as_ptr().as_raw_ptr();
    const auto first_draw  = m_resource_index.DrawItems().len();
    const bool incremental = ! m_draw_index->dirty && m_resource_index.nodeId(parent).is_some() &&
                             m_resource_index.nodeId(*node).is_none();
    if (! parent.AppendChild(rstd::move(node))) return;
    if (incremental && m_resource_index.Append(*this, *attached, m_resource_generation)) {
        m_draw_index->dirty = false;
        if (! m_texture_animations_dirty) m_texture_animations.Append(*this, first_draw);
    }
    RefreshResourceIndex();
    m_render_graph_dirty = true;
}

auto Scene::LayerIndex(const SceneNode& node) const -> Option<usize> {
    auto* parent = node.Parent();
    return parent ? parent->ChildIndex(node) : None<usize>();
}

bool Scene::ReparentNode(SceneNode& node, SceneNode* parent, bool adjust_transform) {
    if (&node == m_scene_graph.get()) return false;
    if (! parent) parent = m_scene_graph.get();
    auto* owner = node.NodeState().Owner();
    if (! owner) return false;
    auto index = owner->ChildIndex(node);
    if (index.is_none()) return false;
    Eigen::Matrix4d local = node.GetLocalTrans();
    if (adjust_transform) {
        node.UpdateTrans();
        parent->UpdateTrans();
        if (parent->ModelTrans().determinant() == 0.0) return false;
        local = parent->ModelTrans().inverse() * node.ModelTrans();
    }
    if (! parent->AppendChild(owner->GetChildren()[*index].clone())) return false;
    if (adjust_transform) node.SetLocalTrans(local);
    m_render_graph_dirty = true;
    return true;
}

bool Scene::SortLayer(SceneNode& node, usize index) {
    auto* parent = node.Parent();
    if (parent == nullptr || ! parent->MoveChild(node, index)) return false;
    m_render_graph_dirty = true;
    return true;
}

bool Scene::EnsureTextureDescriptor(ref<str> key) {
    auto name = key;
    if (key.is_empty() || IsSpecTex(name)) return true;
    if (m_textures.contains_key(name)) return true;
    auto header = ParseImageHeader(key);
    if (header.is_err()) return false;

    SceneTexture texture;
    texture.url     = rstd::into(key);
    texture.sample  = header->sample;
    texture.isVideo = header->HasPlayback();
    if (header->isSprite) {
        texture.isSprite   = true;
        texture.spriteAnim = header->spriteAnim.clone();
    }
    RegisterTexture(String::make(name), rstd::move(texture));
    return true;
}

auto Scene::CaptureImageSource() const -> Arc<SceneImageSource> {
    auto owner       = Arc<SceneImageSource>::make();
    auto source      = owner.get_mut().unwrap();
    source->m_parsed = m_parsed_images.clone();
    if (m_image_parser.is_some()) source->m_parser = Some(m_image_parser->clone());
    for (const auto& [key, image] : m_runtime_images.iter()) {
        (void)source->m_runtime_images.insert(key->clone(), image->clone());
    }
    return owner;
}

auto Scene::ParseImage(ref<str> name) const -> Result<Arc<Image>, ImageParseError> {
    auto runtime = m_runtime_images.get(name);
    if (runtime.is_some()) return Ok((*runtime)->clone());
    if (m_image_parser.is_none()) {
        return Err(ImageParseError {
            .kind    = ImageParseErrorKind::MissingContent,
            .message = rstd::format("image parser unavailable for {}", name),
        });
    }
    return (*m_image_parser)->Parse(name);
}

auto Scene::ParseImages(slice<String> names) const -> Vec<Result<Arc<Image>, ImageParseError>> {
    auto delegated_names = Vec<String>::with_capacity(names.len());
    for (usize index {}; index < names.len(); ++index) {
        if (m_runtime_images.get(names[index].as_str()).is_none()) {
            delegated_names.push(names[index].clone());
        }
    }

    auto delegated = Vec<Result<Arc<Image>, ImageParseError>>::make();
    if (! delegated_names.is_empty() && m_image_parser.is_some()) {
        delegated = (*m_image_parser)->ParseMany(delegated_names.as_slice());
    }

    auto  results = Vec<Result<Arc<Image>, ImageParseError>>::with_capacity(names.len());
    usize delegated_index {};
    for (usize index {}; index < names.len(); ++index) {
        auto runtime = m_runtime_images.get(names[index].as_str());
        if (runtime.is_some()) {
            results.push(Ok((*runtime)->clone()));
            continue;
        }
        if (delegated_index < delegated.len()) {
            results.push(rstd::move(delegated[delegated_index]));
        } else {
            results.push(Err(ImageParseError {
                .kind    = ImageParseErrorKind::MissingContent,
                .message = rstd::format("image parser unavailable for {}", names[index].as_str()),
            }));
        }
        ++delegated_index;
    }
    return results;
}

auto Scene::ParseImageHeader(ref<str> name) const -> Result<ImageHeader, ImageParseError> {
    auto runtime = m_runtime_images.get(name);
    if (runtime.is_some()) return Ok((**runtime)->header.clone());
    if (m_image_parser.is_none()) {
        return Err(ImageParseError {
            .kind    = ImageParseErrorKind::MissingContent,
            .message = rstd::format("image parser unavailable for {}", name),
        });
    }
    return (*m_image_parser)->ParseHeader(name);
}

void Scene::RegisterRuntimeImage(String name, Arc<Image> image) {
    auto revision = m_texture_content_revisions.get_mut(name.as_str());
    if (revision.is_some()) {
        ++**revision;
    } else {
        (void)m_texture_content_revisions.insert(name.clone(), u64(1));
    }
    (void)m_runtime_images.insert(rstd::move(name), rstd::move(image));
}

bool Scene::SetMaterialShaderValue(SceneMaterial& material, ref<str> uniform_name,
                                   const ShaderValue& value) {
    return material.SetShaderValue(uniform_name, value);
}

bool Scene::SetMaterialShaderValueByKey(SceneMaterial& material, ref<str> material_key,
                                        const ShaderValue& value) {
    auto uniform_name = material_key;
    if (material.customShader.variant.is_some()) {
        const auto& aliases = material.customShader.variant->Description().uniform_aliases;
        if (auto alias = aliases.get(material_key); alias.is_some()) {
            uniform_name = (**alias).as_str();
        }
    }
    return material.SetShaderValue(uniform_name, value);
}

void Scene::ResolveMaterialTextureSources(SceneMaterial& material) {
    material.texture_sources.resize(usize(material.textures.len().to_primitive()),
                                    SceneMaterialTextureSource {});
    for (rstd::size_t index = 0; index < material.textures.len().to_primitive(); ++index) {
        const auto& texture = material.textures[usize(index)];
        auto&       source  = material.texture_sources[usize(index)];
        if ((source.kind == SceneMaterialTextureSourceKind::LayerPrevious ||
             source.kind == SceneMaterialTextureSourceKind::DepthAttachment) &&
            source.binding_key == texture.as_str()) {
            continue;
        }
        source             = {};
        source.key         = String::make(texture.as_str());
        source.binding_key = source.key.clone();
        if (texture.is_empty()) continue;

        auto name = texture.as_str();
        if (auto linked = ParseImageLayerCompositeId(name); linked.is_some()) {
            source.kind            = SceneMaterialTextureSourceKind::LayerOutput;
            source.wallpaper_layer = rstd::as_cast<i32>(*linked);
            auto key               = GenLinkTex(rstd::as_cast<isize>(*linked));
            source.key             = rstd::move(key);
            source.layer =
                RegisteredLayerLinkSourceId(WallpaperLayerId { .value = source.wallpaper_layer });
            continue;
        }
        if (IsSpecLinkTex(name)) {
            source.kind            = SceneMaterialTextureSourceKind::LayerOutput;
            source.wallpaper_layer = rstd::as_cast<i32>(ParseLinkTex(name));
            source.layer =
                RegisteredLayerLinkSourceId(WallpaperLayerId { .value = source.wallpaper_layer });
            continue;
        }
        if (name.starts_with(WE_MIP_MAPPED_FRAME_BUFFER)) {
            source.kind = SceneMaterialTextureSourceKind::MipMappedFramebuffer;
            continue;
        }
        if (auto rest = name.strip_prefix("_rt_effect_"_str); rest.is_some()) {
            u32   effect_index {};
            usize digit_count {};
            for (usize offset {}; offset < rest->size(); ++offset) {
                auto digit = (*rest)[offset].to_primitive();
                if (digit < '0' || digit > '9') break;
                effect_index = effect_index * u32(10) + u32(digit - '0');
                ++digit_count;
            }
            SceneEffectId effect_id {
                .index      = effect_index,
                .generation = m_resource_generation,
            };
            if (digit_count > usize() && digit_count < rest->size() &&
                (*rest)[digit_count].to_primitive() == '_' &&
                m_image_effects.contains_key(scene_id_key(effect_id.index, effect_id.generation))) {
                source.kind   = SceneMaterialTextureSourceKind::EffectLocal;
                source.effect = Some(effect_id);
                continue;
            }
        }
        if (auto rest = name.strip_prefix("_rt_node_"_str); rest.is_some()) {
            u32   node_index {};
            usize digit_count {};
            for (usize offset {}; offset < rest->size(); ++offset) {
                auto digit = (*rest)[offset].to_primitive();
                if (digit < '0' || digit > '9') break;
                node_index = node_index * u32(10) + u32(digit - '0');
                ++digit_count;
            }
            if (digit_count > usize() && digit_count < rest->size() &&
                (*rest)[digit_count].to_primitive() == '_' && node_index < m_next_node_index &&
                RenderTarget(name).is_some()) {
                source.kind  = SceneMaterialTextureSourceKind::LayerStage;
                source.layer = Some(SceneNodeId {
                    .index      = node_index,
                    .generation = m_resource_generation,
                });
                continue;
            }
        }
        if (! IsSpecTex(name)) {
            source.kind = SceneMaterialTextureSourceKind::Imported;
        } else if (RenderTarget(name).is_some()) {
            source.kind = SceneMaterialTextureSourceKind::SceneSurface;
        } else {
            source.kind = SceneMaterialTextureSourceKind::UnsupportedSpecial;
        }
    }
}

bool Scene::SetMaterialDepthAttachmentSource(SceneMaterial& material, u32 slot, ref<str> target) {
    auto index = usize(slot.to_primitive());
    auto rt    = RenderTargetMut(target);
    if (index >= material.textures.len() || ! rt || ! (**rt).withDepth) return false;
    (**rt).sample_depth = true;
    material.texture_sources.resize(material.textures.len(), SceneMaterialTextureSource {});
    auto& source       = material.texture_sources[index];
    source             = {};
    source.kind        = SceneMaterialTextureSourceKind::DepthAttachment;
    source.key         = String::make(target);
    source.binding_key = material.textures[index].clone();
    return true;
}

bool Scene::SetMaterialLayerPreviousSource(SceneMaterial& material, u32 slot, SceneNodeId layer,
                                           ref<str> composite_target) {
    auto index = usize(slot.to_primitive());
    if (index >= usize(material.textures.len().to_primitive())) return false;
    material.texture_sources.resize(usize(material.textures.len().to_primitive()),
                                    SceneMaterialTextureSource {});
    auto& source       = material.texture_sources[index];
    source.kind        = SceneMaterialTextureSourceKind::LayerPrevious;
    source.key         = String::make(composite_target);
    source.binding_key = material.textures[index].clone();
    source.layer       = Some(layer);
    return true;
}

SceneMaterialTextureSlotMutation Scene::SetMaterialTextureSlot(SceneMaterial& material, u32 slot,
                                                               ref<str> texture) {
    if (! EnsureTextureDescriptor(texture)) return {};

    auto slot_index = static_cast<rstd::size_t>(slot.to_primitive());
    if (material.textures.len().to_primitive() <= slot_index)
        material.textures.resize(usize(slot_index + 1), String {});
    if (material.texture_metadata.len().to_primitive() <= slot_index) {
        material.texture_metadata.resize(usize(slot_index + 1), SceneMaterialTextureMetadata {});
    }
    auto& current = material.textures[usize(slot_index)];
    if (current.as_str() == texture) return {};

    current                                      = rstd::into(texture);
    material.texture_metadata[usize(slot_index)] = {};
    ResolveMaterialTextureSources(material);
    material.SetTextureBindingsDirty();
    m_texture_animations_dirty = true;
    RefreshResourceIndex();
    return SceneMaterialTextureSlotMutation {
        .changed  = true,
        .material = m_resource_index.materialId(material),
    };
}

SceneMaterialShaderVariantMutation
Scene::SetMaterialShaderVariant(SceneMaterial& material, SceneShaderVariantMutation mutation) {
    if (! material.SetShaderVariant(rstd::move(mutation.shader), rstd::move(mutation.variant)))
        return {};

    ResolveMaterialTextureSources(material);

    m_texture_animations_dirty = true;
    RefreshResourceIndex();
    return SceneMaterialShaderVariantMutation {
        .changed  = true,
        .material = m_resource_index.materialId(material),
    };
}

void Scene::ClearUserPropertyDiagnostics(ref<str> key) {
    if (key.size() == usize()) {
        m_user_property_diagnostics.clear();
        return;
    }
    m_user_property_diagnostics.retain([&](const SceneUserPropertyDiagnostic& diagnostic) {
        return diagnostic.key != key;
    });
}

void Scene::AddUserPropertyDiagnostic(SceneUserPropertyDiagnostic diagnostic) {
    m_user_property_diagnostics.push(rstd::move(diagnostic));
}

void Scene::RebuildElidableLayerIds() {
    m_elidable_layer_ids.clear();
    m_static_elidable_layer_ids.iter().for_each([&](ref<i32> id) {
        (void)m_elidable_layer_ids.insert(*id);
    });
    m_visibility_elidable_layer_ids.iter().for_each([&](ref<i32> id) {
        (void)m_elidable_layer_ids.insert(*id);
    });
}

void Scene::MarkLayerStaticElidable(WallpaperLayerId id) {
    (void)m_static_elidable_layer_ids.insert(id.value);
    (void)m_elidable_layer_ids.insert(id.value);
}

void Scene::MarkLayerVisibilityElidable(WallpaperLayerId id) {
    (void)m_visibility_elidable_layer_ids.insert(id.value);
    (void)m_elidable_layer_ids.insert(id.value);
}

bool Scene::ConsumeRenderGraphDirty() {
    const bool elision_changed =
        ! same_ids(m_elidable_layer_ids, m_render_graph_elidable_layer_ids);
    const bool scene_node_visibility_changed =
        ! same_ids(m_hidden_scene_node_ids, m_render_graph_hidden_scene_node_ids);
    const bool dirty     = m_render_graph_dirty || elision_changed || scene_node_visibility_changed;
    m_render_graph_dirty = false;
    if (elision_changed) m_render_graph_elidable_layer_ids = m_elidable_layer_ids.clone();
    if (scene_node_visibility_changed)
        m_render_graph_hidden_scene_node_ids = m_hidden_scene_node_ids.clone();
    return dirty;
}

void Scene::RegisterLayerLinkSource(WallpaperLayerId id, SceneNode& node) {
    auto node_id  = RegisterNode(node);
    auto previous = m_layer_link_source_ids.get(id.value);
    if (previous.is_some()) (void)m_node_link_sources.remove(scene_id_key(**previous));
    (void)m_layer_link_source_ids.insert(id.value, node_id);
    (void)m_layer_link_source_nodes.insert(id.value, rstd::addressof(node));
    (void)m_layer_link_source_extents.remove(id.value);
    (void)m_node_link_sources.insert(scene_id_key(node_id), id);
}

void Scene::RegisterLayerLinkSource(WallpaperLayerId id, SceneNode& node, array<i32, 2> extent) {
    RegisterLayerLinkSource(id, node);
    extent[usize()]  = rstd::cmp::max(extent[usize()], i32(1));
    extent[usize(1)] = rstd::cmp::max(extent[usize(1)], i32(1));
    (void)m_layer_link_source_extents.insert(id.value, rstd::move(extent));
}

bool Scene::ResizeLayerLinkSource(WallpaperLayerId id, array<i32, 2> extent) {
    auto* node = RegisteredLayerLinkSource(id);
    if (node == nullptr) return false;
    extent[usize()]  = rstd::cmp::max(extent[usize()], i32(1));
    extent[usize(1)] = rstd::cmp::max(extent[usize(1)], i32(1));
    auto previous    = m_layer_link_source_extents.get(id.value);
    bool changed     = previous.is_none() || **previous != extent;
    (void)m_layer_link_source_extents.insert(id.value, extent);
    auto key = GenLinkTex(rstd::as_cast<isize>(id.value));
    changed |= RenderTarget(key.as_str()).is_none();
    (void)EnsureLinkRenderTarget(id, *node);
    changed |= ResizeRenderTarget(key.as_str(), extent[usize()], extent[usize(1)]);
    return changed;
}

SceneNode* Scene::RegisteredLayerLinkSource(WallpaperLayerId id) const {
    auto source = m_layer_link_source_nodes.get(id.value);
    return source.is_some() ? **source : nullptr;
}

Option<SceneNodeId> Scene::RegisteredLayerLinkSourceId(WallpaperLayerId id) const {
    auto source = m_layer_link_source_ids.get(id.value);
    return source.is_some() ? Some<SceneNodeId>(**source) : None<SceneNodeId>();
}

Option<WallpaperLayerId> Scene::ResolveLayerLinkSource(const SceneNode& node) const {
    auto source = m_node_link_sources.get(scene_id_key(node.Identity()));
    if (source.is_some()) return Some<WallpaperLayerId>(**source);
    auto wallpaper = node.WallpaperIdentity();
    if (wallpaper.is_none()) return None();
    auto registered = m_layer_link_source_ids.get(wallpaper->value);
    if (registered.is_some() && **registered != node.Identity()) return None();
    return wallpaper;
}

bool Scene::SetNodeVisible(SceneNode& node, bool visible) {
    auto       wallpaper            = node.WallpaperIdentity();
    const i32  id                   = wallpaper.is_some() ? wallpaper->value : i32(-1);
    const bool was_elidable         = id >= i32() && m_elidable_layer_ids.contains(id);
    const bool visibility_changed   = node.Visible() != visible;
    const bool publishes_output     = node.HasLayer() && node.Layer()->PublishesOutput();
    node.m_visibility_affects_alpha = ! publishes_output;
    node.SetVisible(visible);
    if (publishes_output) {
        node.Layer()->SetVisibleOutputEnabled(visible);
    }
    if (id < i32()) {
        (void)RegisterNode(node);
        return visibility_changed;
    }

    if (! visible) {
        MarkLayerVisibilityElidable(WallpaperLayerId { .value = id });
        const bool is_elidable = m_elidable_layer_ids.contains(id);
        return was_elidable != is_elidable;
    }

    if (! m_visibility_elidable_layer_ids.remove(id)) return false;
    RebuildElidableLayerIds();
    const bool is_elidable = m_elidable_layer_ids.contains(id);
    return was_elidable != is_elidable;
}

bool Scene::ApplyUserNodeVisibilityBindings(ref<str> key, const Json& property,
                                            bool keep_scripted) {
    bool requires_graph_rebuild = false;
    RefreshResourceIndex();
    auto nodes = m_resource_index.Nodes();
    for (usize index {}; index < nodes.len(); ++index) {
        auto* node = nodes[index];
        if (node == nullptr || (keep_scripted && node->VisibilityScripted())) continue;
        if (auto visible =
                ResolveSceneUserVisibilityBinding(node->VisibleUserBinding(), key, property)) {
            requires_graph_rebuild |= SetNodeVisible(*node, *visible);
        }
    }
    return requires_graph_rebuild;
}

Option<SceneImageEffectRef> Scene::FindNodeImageEffect(const SceneNode& node, ref<str> name) {
    if (! node.HasLayer()) return None();
    const auto& effect_layer = node.Layer();
    if (! effect_layer) return None();
    auto found = effect_layer->FindEffect(name);
    if (! found) return None();
    auto effect = rstd::move(*found);
    auto owner  = RegisterNode(const_cast<SceneNode&>(node));
    auto id     = RegisterEffect(owner, *effect_layer, rstd::move(effect));
    return id.Valid() ? Some(SceneImageEffectRef { .id = id }) : None();
}

Option<SceneImageEffectRef> Scene::FindNodeImageEffect(const SceneNode& node, usize index) {
    if (! node.HasLayer()) return None();
    const auto& effect_layer = node.Layer();
    if (! effect_layer || index >= effect_layer->EffectCount()) return None();
    auto effect = effect_layer->GetEffect(index).clone();
    if (! effect) return None();
    auto owner = RegisterNode(const_cast<SceneNode&>(node));
    auto id    = RegisterEffect(owner, *effect_layer, rstd::move(effect));
    return id.Valid() ? Some(SceneImageEffectRef { .id = id }) : None();
}

usize Scene::NodeImageEffectCount(const SceneNode& node) {
    if (! node.HasLayer()) return usize();
    const auto& effect_layer = node.Layer();
    return effect_layer ? effect_layer->EffectCount() : usize();
}

String Scene::ImageEffectName(const SceneImageEffectRef& ref) const {
    if (! ref.id.Valid() || ref.id.generation != m_resource_generation) return {};
    auto record = m_image_effects.get(scene_id_key(ref.id.index, ref.id.generation));
    if (record.is_none() || ! (**record).effect) return {};
    return (**record).effect->name.clone();
}

bool Scene::ImageEffectRuntimeVisible(const SceneImageEffectRef& ref) const {
    if (! ref.id.Valid() || ref.id.generation != m_resource_generation) return false;
    auto record = m_image_effects.get(scene_id_key(ref.id.index, ref.id.generation));
    return record.is_some() && (**record).effect && (**record).effect->runtime_visible;
}

SceneMaterial* Scene::ImageEffectMaterial(const SceneImageEffectRef& ref, usize index) {
    if (! ref.id.Valid() || ref.id.generation != m_resource_generation) return nullptr;
    auto record = m_image_effects.get(scene_id_key(ref.id.index, ref.id.generation));
    if (record.is_none() || ! (**record).effect) return nullptr;
    for (const auto& node : (**record).effect->Nodes()) {
        if (! node->sceneNode || ! node->sceneNode->HasMaterial()) continue;
        if (index == usize()) return node->sceneNode->Mesh()->Material();
        --index;
    }
    return nullptr;
}

usize Scene::ImageEffectMaterialCount(const SceneImageEffectRef& ref) const {
    if (! ref.id.Valid() || ref.id.generation != m_resource_generation) return usize();
    auto record = m_image_effects.get(scene_id_key(ref.id.index, ref.id.generation));
    if (record.is_none() || ! (**record).effect) return usize();
    usize count {};
    for (const auto& node : (**record).effect->Nodes())
        if (node->sceneNode && node->sceneNode->HasMaterial()) ++count;
    return count;
}

bool Scene::SetImageEffectMaterialShaderValueByKey(const SceneImageEffectRef& effect_ref,
                                                   ref<str>                   material_key,
                                                   const ShaderValue&         value) {
    if (! effect_ref.id.Valid() || effect_ref.id.generation != m_resource_generation) return false;
    auto record = m_image_effects.get(scene_id_key(effect_ref.id.index, effect_ref.id.generation));
    if (record.is_none() || ! (**record).effect) return false;
    bool changed = false;
    for (const auto& node : (**record).effect->Nodes()) {
        if (! node->sceneNode || ! node->sceneNode->HasMaterial()) continue;
        auto* material = node->sceneNode->Mesh()->Material();
        if (! material->customShader.variant) continue;
        const auto& aliases = material->customShader.variant->Description().uniform_aliases;
        if (! aliases.contains_key(material_key)) continue;
        changed = SetMaterialShaderValueByKey(*material, material_key, value) || changed;
    }
    return changed;
}

bool Scene::SetImageEffectRuntimeVisible(const SceneImageEffectRef& ref, bool visible) {
    if (! ref.id.Valid() || ref.id.generation != m_resource_generation) return false;
    auto record = m_image_effects.get_mut(scene_id_key(ref.id.index, ref.id.generation));
    if (record.is_none() || (**record).layer == nullptr || ! (**record).effect) return false;
    if (! (**record).layer->SetEffectRuntimeVisible(*(**record).effect, visible)) return false;
    m_render_graph_dirty = true;
    return true;
}

bool Scene::ApplyUserPostProcessBindings(ref<str> key, const Json& property) {
    bool changed = false;
    for (auto& chain : m_post_processes) {
        auto enabled =
            ResolveSceneUserVisibilityBinding(chain->enabled_user_binding, key, property);
        if (! enabled || chain->enabled == *enabled) continue;
        chain->enabled = *enabled;
        changed        = true;
    }
    m_render_graph_dirty |= changed;
    return changed;
}

bool Scene::ApplyUserImageEffectVisibilityBindings(ref<str> key, const Json& property) {
    RefreshResourceIndex();

    bool                       requires_graph_rebuild = false;
    HashSet<SceneImageEffect*> visited;
    auto                       nodes = m_resource_index.Nodes();
    for (usize node_index {}; node_index < nodes.len(); ++node_index) {
        auto* node = nodes[node_index];
        if (node == nullptr || ! node->HasLayer()) continue;
        auto& effect_layer = node->Layer();
        for (usize i {}; i < effect_layer->EffectCount(); ++i) {
            auto& effect = effect_layer->GetEffect(i);
            if (! effect || ! visited.insert(effect.as_ptr().as_raw_ptr())) continue;
            auto visible =
                ResolveSceneUserVisibilityBinding(effect->visible_user_binding, key, property);
            if (! visible) continue;
            auto owner = RegisterNode(*node);
            auto id    = RegisterEffect(owner, *effect_layer, effect.clone());
            if (SetImageEffectRuntimeVisible({ .id = id }, *visible)) {
                requires_graph_rebuild = true;
            }
        }
    }
    return requires_graph_rebuild;
}

bool Scene::ApplyUserLightVisibilityBindings(ref<str> key, const Json& property) {
    bool changed = false;
    for (auto& light : m_lights) {
        auto visible =
            ResolveSceneUserVisibilityBinding(light->visibleUserBinding(), key, property);
        if (! visible) continue;
        changed |= light->runtimeVisible() != *visible;
        light->setRuntimeVisible(*visible);
    }
    return changed;
}

auto Scene::RegisterLight(Box<SceneLight> light) -> mut_ref<SceneLight> {
    m_lights.push(rstd::move(light));
    return m_lights.last_mut().unwrap()->deref_mut();
}

auto Scene::Lights() const -> slice<Box<SceneLight>> { return m_lights.as_slice(); }

auto Scene::RegisterPostProcess(Box<ScenePostProcess> post_process) -> mut_ref<ScenePostProcess> {
    m_post_processes.push(rstd::move(post_process));
    m_draw_index->dirty = true;
    return m_post_processes.last_mut().unwrap()->deref_mut();
}

auto Scene::PostProcesses() const -> slice<Box<ScenePostProcess>> {
    return m_post_processes.as_slice();
}

void Scene::RegisterShadowDefinition(SceneShadowDefinition definition) {
    m_shadow_definitions.push(rstd::move(definition));
}

auto Scene::ShadowDefinitions() const -> slice<SceneShadowDefinition> {
    return m_shadow_definitions.as_slice();
}

bool Scene::ApplyUserCameraPathVisibilityBindings(ref<str> key, const Json& property) {
    bool changed = false;
    for (const auto& path : m_camera_path_user_index.Snapshot(key)) {
        auto enabled = ResolveSceneUserVisibilityBinding(path->visible_user_binding, key, property);
        if (! enabled) continue;
        changed |= path->enabled != *enabled;
        path->SetEnabled(*enabled);
    }
    return changed;
}

void Scene::RegisterCameraPath(SceneRef<SceneCameraPath> path) {
    m_camera_paths.push(rstd::move(path));
}

void Scene::RegisterCameraPathUserBinding(String key, SceneRef<SceneCameraPath> path) {
    auto owner = path->node ? RegisterNode(*path->node) : SceneNodeId {};
    m_camera_path_user_index.Register(rstd::move(key), rstd::move(path), owner);
}

void Scene::RegisterLinkedCamera(String source, String linked, SceneCameraLinkMode mode) {
    LinkedCamera value { .name = rstd::move(linked), .mode = mode };
    if (mode != SceneCameraLinkMode::Clone) {
        auto camera = CameraMut(source.as_str());
        if (camera.is_none()) {
            rstd_error("view-linked camera source '{}' is not registered", source);
            return;
        }
        value.reference_frame = Some(Eigen::Matrix4d((**camera).GetViewMatrix().inverse()));
    }
    auto cameras = m_linked_cameras.get_mut(source.as_str());
    if (cameras.is_some()) {
        (**cameras).push(rstd::move(value));
        return;
    }
    Vec<LinkedCamera> values;
    values.push(rstd::move(value));
    (void)m_linked_cameras.insert(rstd::move(source), rstd::move(values));
}

void Scene::UpdateLinkedCamera(ref<str> name) {
    if (! m_linked_cameras.contains_key(name)) return;
    Vec<String>     pending;
    HashSet<String> visited;
    pending.push(String::make(name));
    for (usize index {}; index < pending.len(); ++index) {
        auto source_name = pending[index].clone();
        if (visited.contains(source_name.as_str())) continue;
        (void)visited.insert(source_name.clone());
        auto linked = m_linked_cameras.get(source_name.as_str());
        auto source = CameraMut(source_name.as_str());
        if (linked.is_none() || source.is_none()) continue;
        for (const auto& link : **linked) {
            if (visited.contains(link.name.as_str())) continue;
            auto camera = CameraMut(link.name.as_str());
            if (camera.is_none()) continue;
            if (link.reference_frame) {
                Eigen::Matrix4d view = (**source).GetViewMatrix();
                if (link.mode == SceneCameraLinkMode::ViewPlaneDelta) {
                    // Keep the reference eye at zero view depth without changing its screen XY.
                    view(2, 3) = -view.row(2).head<3>().dot(link.reference_frame->col(3).head<3>());
                }
                (**camera).SetViewDelta(*link.reference_frame * view);
            } else {
                (**camera).Clone(**source);
            }
            (**camera).Update();
            pending.push(link.name.clone());
        }
    }
}

void Scene::SetActiveCameraViewOffset(const Eigen::Vector3d& offset) {
    auto active = m_camera_registry->ActiveName();
    if (active.is_none()) return;
    auto name   = String::make(*active);
    auto camera = CameraMut(name.as_str());
    if (camera.is_none()) return;
    (**camera).SetViewOffset(offset);
    UpdateLinkedCamera(name.as_str());
}

bool Scene::ResizeRenderTarget(ref<str> name, i32 width, i32 height) {
    auto target = RenderTargetMut(name);
    if (target.is_none()) return false;
    auto& value = **target;
    if (value.width == width && value.height == height) return false;

    auto event = m_render_target_dirty_events.get_mut(name);
    if (event.is_none()) {
        auto event_name = String::make(name);
        auto event_key  = event_name.clone();
        (void)m_render_target_dirty_events.insert(rstd::move(event_key),
                                                  SceneRenderTargetDirtyEvent {
                                                      .name       = rstd::move(event_name),
                                                      .old_width  = value.width,
                                                      .old_height = value.height,
                                                      .width      = width,
                                                      .height     = height,
                                                  });
    } else {
        (**event).width  = width;
        (**event).height = height;
    }
    value.width  = width;
    value.height = height;
    return true;
}

Vec<SceneRenderTargetDirtyEvent> Scene::ConsumePreparedRenderTargetDirtyEvents() {
    auto events =
        Vec<SceneRenderTargetDirtyEvent>::with_capacity(m_render_target_dirty_events.len());
    m_render_target_dirty_events.iter_mut().for_each([&](auto entry) {
        auto [_, event] = entry;
        events.push(rstd::move(*event));
    });
    m_render_target_dirty_events.clear();
    return events;
}

Vec<SceneMeshDirtyEvent> Scene::ConsumePreparedMeshDirtyEvents() {
    RefreshResourceIndex();

    Vec<SceneMeshDirtyEvent> events;
    auto                     meshes = m_resource_index.Meshes();
    for (usize index {}; index < meshes.len(); ++index) {
        auto* mesh = meshes[index];
        if (mesh == nullptr) continue;
        auto flags = mesh->DirtyFlags();
        if (flags == SceneMeshDirtyNone) continue;

        SceneMeshDirtyFlags consume     = SceneMeshDirtyNone;
        SceneMeshDirtyFlags event_flags = SceneMeshDirtyNone;
        if ((flags & SceneMeshDirtyLayout) != 0) {
            consume     = SceneMeshDirtyAll;
            event_flags = SceneMeshDirtyLayout;
        } else if (! mesh->Dynamic() && (flags & SceneMeshDirtyData) != 0) {
            consume     = SceneMeshDirtyData;
            event_flags = SceneMeshDirtyData;
        }
        if (consume == SceneMeshDirtyNone) continue;

        auto consumed = mesh->ConsumeDirtyFlags(consume);
        if ((consumed & SceneMeshDirtyLayout) != 0) {
            event_flags         = SceneMeshDirtyLayout;
            m_draw_index->dirty = true;
        } else if ((consumed & SceneMeshDirtyData) == 0) {
            continue;
        }

        if (auto id = m_resource_index.meshId(*mesh)) {
            events.push(SceneMeshDirtyEvent { .mesh = *id, .flags = event_flags });
        }
    }
    return events;
}

Vec<SceneMaterialDirtyEvent> Scene::ConsumePreparedMaterialDirtyEvents() {
    RefreshResourceIndex();

    Vec<SceneMaterialDirtyEvent> events;
    auto                         materials = m_resource_index.Materials();
    for (usize index {}; index < materials.len(); ++index) {
        auto* material = materials[index];
        if (material == nullptr) continue;
        auto flags = material->DirtyFlags();
        if (flags == SceneMaterialDirtyNone) continue;

        SceneMaterialDirtyFlags consume     = SceneMaterialDirtyNone;
        SceneMaterialDirtyFlags event_flags = SceneMaterialDirtyNone;
        if ((flags & SceneMaterialDirtyGraph) != 0) {
            consume     = SceneMaterialDirtyAll;
            event_flags = SceneMaterialDirtyGraph;
        } else {
            consume     = flags & (SceneMaterialDirtyResources | SceneMaterialDirtyPipeline |
                                   SceneMaterialDirtyTextureBindings);
            event_flags = consume;
        }
        if (consume == SceneMaterialDirtyNone) continue;

        auto consumed = material->ConsumeDirtyFlags(consume);
        if ((consumed & SceneMaterialDirtyGraph) != 0) {
            event_flags = SceneMaterialDirtyGraph;
        } else {
            event_flags = consumed & (SceneMaterialDirtyResources | SceneMaterialDirtyPipeline |
                                      SceneMaterialDirtyTextureBindings);
        }
        if (event_flags == SceneMaterialDirtyNone) continue;

        if (auto id = m_resource_index.materialId(*material)) {
            events.push(SceneMaterialDirtyEvent { .material = *id, .flags = event_flags });
        }
    }
    return events;
}

void Scene::TickCameraPaths() {
    if (m_camera_paths.is_empty()) return;

    auto effective_enabled = [](const SceneCameraPath& path) {
        if (! path.enabled) return false;
        for (auto* parent = path.node ? path.node->Parent() : nullptr; parent;
             parent       = parent->Parent())
            if (! parent->Visible()) return false;
        return true;
    };
    HashSet<String> has_enabled;
    for (const auto& path : m_camera_paths) {
        if (effective_enabled(*path)) has_enabled.insert(path->camera_name.clone());
    }

    HashSet<String> touched;
    HashSet<String> reset;
    for (const auto& path : m_camera_paths) {
        if (! effective_enabled(*path)) continue;
        if (path->Tick(m_runtime.Frame().elapsed.to_primitive()))
            touched.insert(path->camera_name.clone());
    }
    for (const auto& path : m_camera_paths) {
        if (has_enabled.contains(path->camera_name.as_str()) ||
            ! m_active_camera_paths.contains(path->camera_name.as_str()) ||
            reset.contains(path->camera_name.as_str()))
            continue;
        if (path->ApplyDefault()) touched.insert(path->camera_name.clone());
        reset.insert(path->camera_name.clone());
    }

    touched.iter().for_each([&](ref<String> name) {
        UpdateLinkedCamera(name->as_str());
    });
    m_active_camera_paths = rstd::move(has_enabled);
}

void Scene::TickMaterialShaderAnimations() {
    RefreshResourceIndex();

    auto materials = m_resource_index.Materials();
    for (usize index {}; index < materials.len(); ++index) {
        auto* material = materials[index];
        if (material == nullptr) continue;
        material->TickShaderValueAnimations();
    }
}

void Scene::TickNodeFieldAnimations() {
    m_animation_events.clear();
    auto tick_node = [this, runtime = m_runtime.Frame().elapsed.to_primitive()](
                         auto& self, SceneNode& node) -> void {
        node.TickFieldAnimations(runtime, m_animation_events);
        for (const auto& child : node.GetChildren()) self(self, *child);
    };
    tick_node(tick_node, *m_scene_graph);
}

auto Scene::ConsumeAnimationEvents() -> Vec<SceneAnimationEventDispatch> {
    auto events        = rstd::move(m_animation_events);
    m_animation_events = {};
    return events;
}

void Scene::TickTransformUpdaters() {
    for (usize index {}; index < m_transform_updaters.len(); ++index) {
        m_transform_updaters[index].callback->operator()(m_runtime.Frame().elapsed);
    }
}

void Scene::CaptureCameraPathViewports() {
    for (auto& path : m_camera_paths) path->CaptureViewport();
}

void Scene::EnablePlanarReflection() {
    m_planar_reflection_enabled = true;
    const auto key              = WE_REFLECTION_PREFIX;
    if (RenderTarget(key).is_some()) return;

    i32  width   = m_ortho[usize()];
    i32  height  = m_ortho[usize(1)];
    auto primary = RenderTarget(SpecTex_Default);
    if (primary.is_some()) {
        width  = (**primary).width;
        height = (**primary).height;
    }
    RegisterRenderTarget(rstd::into(key),
                         SceneRenderTarget {
                             .width             = width,
                             .height            = height,
                             .withDepth         = true,
                             .bind              = { .enable = true, .screen = true },
                             .preserve_on_write = true,
                         });
}

String Scene::EnsureLinkRenderTarget(WallpaperLayerId source_layer, const SceneNode& source_node) {
    auto link_key = GenLinkTex(rstd::as_cast<isize>(source_layer.value));
    if (RenderTarget(link_key.as_str()).is_none()) {
        auto      sz     = source_node.Size();
        auto      extent = m_layer_link_source_extents.get(source_layer.value);
        const i32 width  = extent.is_some() ? (**extent)[usize()]
                                            : i32(sz.x() > 0 ? static_cast<rstd::int32_t>(sz.x())
                                                             : m_ortho[usize()].to_primitive());
        const i32 height = extent.is_some() ? (**extent)[usize(1)]
                                            : i32(sz.y() > 0 ? static_cast<rstd::int32_t>(sz.y())
                                                             : m_ortho[usize(1)].to_primitive());
        RegisterRenderTarget(String::make(link_key.as_str()),
                             SceneRenderTarget {
                                 .width                  = width,
                                 .height                 = height,
                                 .allowReuse             = false,
                                 .initialize_transparent = true,
                             });
    }
    return link_key;
}

} // namespace owe
