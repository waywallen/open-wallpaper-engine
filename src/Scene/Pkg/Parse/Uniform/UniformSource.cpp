module;

#include <algorithm>
#include <cmath>

module wescene.pkg.parse;
import eigen;
import owe.scene_audio_response;
import rstd;
import wescene.scene;
import wescene.pkg.spec_names;
import wescene.utils;

using namespace Eigen;
using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;

namespace owe
{

namespace
{

template<typename T>
struct SceneUniformBindingLease {
    SceneRef<T> state;

    void KeepAlive() const {}
};

template<typename T>
auto MakeSceneUniformBindingLease(const SceneRef<T>& state)
    -> Option<Box<dyn<UniformBindingLease>>> {
    return Some(Box<dyn<UniformBindingLease>>::make(
        SceneUniformBindingLease<T> { .state = state.clone() }));
}

auto UserScalar(const Json& property) -> Option<float> {
    const auto& value = SceneUserPropertyPayload(property);
    if (auto number = value.as_f64(); number.is_some()) {
        return Some(static_cast<float>(number->to_primitive()));
    }
    if (auto boolean = value.as_bool(); boolean.is_some()) return Some(*boolean ? 1.0f : 0.0f);
    if (auto string = value.as_str(); string.is_some()) {
        return ParseJsonFloat(*string).ok();
    }
    return None();
}

class UniformWriter {
public:
    explicit UniformWriter(mut_ref<dyn<UniformValueSink>> sink): m_sink(sink) {}

    template<typename Output>
    bool Wants(Output output) {
        return m_sink->Wants(ToUniformOutput(output));
    }
    bool Wants(UniformOutputId output) { return m_sink->Wants(output); }

    template<typename Output, typename Value>
    void Write(Output output, const Value& value) {
        Write(ToUniformOutput(output), value);
    }

    template<typename Value>
    void Write(UniformOutputId output, const Value& value) {
        auto uniform = UniformValue(value);
        WriteView(output, uniform.View());
    }

    void Write(UniformOutputId output, const UniformValue& value) {
        WriteView(output, value.View());
    }

    void WriteView(UniformOutputId output, UniformValueView value) {
        if (m_failed || ! m_sink->Wants(output)) return;
        auto result = m_sink->Write(output, value);
        if (result.is_err()) {
            m_error  = rstd::move(result).unwrap_err_unchecked().message;
            m_failed = true;
        }
    }

    auto Finish() -> Result<empty, UniformError> {
        if (m_failed) return Err(UniformError { .message = rstd::move(m_error) });
        return Ok(empty {});
    }

private:
    mut_ref<dyn<UniformValueSink>> m_sink;
    String                         m_error;
    bool                           m_failed { false };
};

template<typename Output>
auto Bind(mut_ref<dyn<UniformBindingSink>> sink, Output output, ref<str> name,
          UniformValueShape shape) -> Result<empty, UniformError> {
    auto result = sink->Bind(ToUniformOutput(output), name, shape);
    if (result.is_err()) return Err(rstd::move(result).unwrap_err_unchecked());
    return Ok(empty {});
}

auto Bind(mut_ref<dyn<UniformBindingSink>> sink, UniformOutputId output, ref<str> name,
          UniformValueShape shape) -> Result<empty, UniformError> {
    auto result = sink->Bind(output, name, shape);
    if (result.is_err()) return Err(rstd::move(result).unwrap_err_unchecked());
    return Ok(empty {});
}

auto BindGlobalProducer(mut_ref<dyn<UniformBindingSink>> sink, GlobalUniformProducer producer)
    -> Result<empty, UniformError> {
    for (const auto& field : GlobalUniformFields()) {
        if (field.producer != producer) continue;
        auto result = Bind(sink, field.output, field.name, field.shape);
        if (result.is_err()) return result;
        if (! field.alias.is_empty()) {
            result = Bind(sink, field.output, field.alias, field.shape);
            if (result.is_err()) return result;
        }
    }
    return Ok(empty {});
}

template<typename Output>
struct BindingEntry {
    Output            output;
    ref<str>          name;
    UniformValueShape shape;
};

template<typename Output, rstd::size_t N>
auto BindEntries(mut_ref<dyn<UniformBindingSink>>      sink,
                 const array<BindingEntry<Output>, N>& entries) -> Result<empty, UniformError> {
    for (const auto& entry : entries) {
        auto result = Bind(sink, entry.output, entry.name, entry.shape);
        if (result.is_err()) return result;
    }
    return Ok(empty {});
}

} // namespace

void UniformNodeConfigDraft::SetParallaxContract(wpscene::ParallaxDepthBinding binding, i32 owner,
                                                 bool propagate_to_children) {
    object_id                      = owner;
    parallax                       = rstd::move(binding);
    propagate_parallax_to_children = propagate_to_children;
}

void UniformCameraResolver::Add(String name, SceneRef<SceneCamera> camera) {
    (void)m_local_cameras.insert(rstd::move(name), rstd::move(camera));
}

auto UniformCameraResolver::Active() const -> mut_ref<SceneCamera> {
    if (m_cameras.is_some()) {
        auto name = (*m_cameras)->ActiveName();
        if (name.is_some()) {
            auto active = (*m_cameras)->CameraMut(*name);
            if (active.is_some()) return *active;
        }
    }
    return m_active_camera.deref_mut();
}

auto UniformCameraResolver::Resolve(const SceneNode& node) const -> Option<mut_ref<SceneCamera>> {
    auto name = node.Camera();
    if (name.is_empty()) {
        if (! node.Perspective()) return Some(Active());
        name = "global_perspective"_str;
    }
    auto local = m_local_cameras.get(name);
    if (local.is_some()) return Some((**local).deref_mut());
    return m_cameras.is_some() ? (*m_cameras)->CameraMut(name) : None();
}

void UniformSceneState::SetNodeState(SceneNodeId id, SceneRef<UniformNodeState> state) {
    RegisterNodeParallaxContract(*state->node, state->object_id, state->parallax);
    (void)m_nodes_by_address.insert(rstd::addressof(*state->node), state.clone());
    if (state->object_id != i32()) {
        if (auto current = m_object_parallax_depths.get(state->object_id); current.is_some()) {
            state->parallax.depth    = { (**current)[usize()], (**current)[usize(1)] };
            state->parallax.authored = true;
        }
        auto owners = m_nodes_by_object.get_mut(state->object_id);
        if (owners.is_none()) {
            (void)m_nodes_by_object.insert(state->object_id,
                                           Vec<SceneRef<UniformNodeState>>::make());
            owners = m_nodes_by_object.get_mut(state->object_id);
        }
        (*owners)->push(state.clone());
    } else if (auto current = m_node_parallax_depths.get(state->node.as_ptr()); current.is_some()) {
        state->parallax.depth    = { (**current)[usize()], (**current)[usize(1)] };
        state->parallax.authored = true;
    }
    (void)m_nodes.insert(Key(id), rstd::move(state));
}

void UniformSceneState::RegisterNodeParallaxContract(const SceneNode& node, i32 object_id,
                                                     const wpscene::ParallaxDepthBinding& binding) {
    auto previous = m_parallax_owners.get(rstd::addressof(node));
    if (previous.is_none() || **previous != object_id) {
        if (previous.is_some()) RemoveNodeParallaxContract(node);
        if (object_id != i32()) {
            auto count = m_parallax_owner_counts.get_mut(object_id);
            if (count.is_none())
                (void)m_parallax_owner_counts.insert(object_id, usize(1));
            else
                ++**count;
        }
    }
    (void)m_parallax_owners.insert(rstd::addressof(node), object_id);
    if (! binding.authored) return;
    const auto& depth = binding.depth;
    if (object_id != i32()) {
        if (! m_object_parallax_depths.contains_key(object_id))
            (void)m_object_parallax_depths.insert(object_id, depth);
        return;
    }
    if (! m_node_parallax_depths.contains_key(rstd::addressof(node)))
        (void)m_node_parallax_depths.insert(rstd::addressof(node), depth);
}

void UniformSceneState::RemoveNodeParallaxContract(const SceneNode& node) {
    auto owner = m_parallax_owners.remove(rstd::addressof(node));
    (void)m_node_parallax_depths.remove(rstd::addressof(node));
    if (owner.is_none() || *owner == i32()) return;
    auto count = m_parallax_owner_counts.get_mut(*owner);
    if (count.is_none()) return;
    if (**count > usize(1)) {
        --**count;
        return;
    }
    (void)m_parallax_owner_counts.remove(*owner);
    (void)m_object_parallax_depths.remove(*owner);
}

bool UniformSceneState::RemoveNodeState(SceneNodeId id) {
    auto state = m_nodes.remove(Key(id));
    if (state.is_none()) return false;
    auto* node    = (*state)->node.as_ptr().as_raw_ptr();
    auto  current = m_nodes_by_address.get(node);
    if (current.is_some() && (**current).as_ptr() == (*state).as_ptr()) {
        (void)m_nodes_by_address.remove(node);
        RemoveNodeParallaxContract(*node);
    }
    if ((*state)->object_id != i32()) {
        auto states = m_nodes_by_object.get_mut((*state)->object_id);
        if (states.is_some()) {
            (*states)->retain([&](const SceneRef<UniformNodeState>& item) {
                return item.as_ptr() != (*state).as_ptr();
            });
            if ((*states)->is_empty()) (void)m_nodes_by_object.remove((*state)->object_id);
        }
    }
    return true;
}

bool UniformSceneState::SetEffectProjectionSize(SceneNodeId id, array<float, 2> size) {
    auto found = m_nodes.get_mut(Key(id));
    if (found.is_none()) return false;
    (**found)->effect_projection_size = size;
    return true;
}

bool UniformSceneState::SetObjectParallaxDepth(i32 object_id, array<float, 2> depth) {
    if (auto current = m_object_parallax_depths.get_mut(object_id); current.is_some()) {
        **current = depth;
    } else {
        (void)m_object_parallax_depths.insert(object_id, depth);
    }
    auto states = m_nodes_by_object.get_mut(object_id);
    if (states.is_none()) return true;

    // A logical layer may own a world node, private effect writers, and a detached final writer.
    // Updating the owner group atomically keeps every pass on the same depth revision.
    for (usize index {}; index < (*states)->len(); ++index) {
        (**states)[index]->parallax.depth    = { depth[usize()], depth[usize(1)] };
        (**states)[index]->parallax.authored = true;
    }
    return true;
}

bool UniformSceneState::SetNodeParallaxDepth(const SceneNode& node, array<float, 2> depth) {
    auto owner = m_parallax_owners.get(rstd::addressof(node));
    if (owner.is_some() && **owner != i32()) return SetObjectParallaxDepth(**owner, depth);

    if (auto current = m_node_parallax_depths.get_mut(rstd::addressof(node)); current.is_some()) {
        **current = depth;
    } else {
        (void)m_node_parallax_depths.insert(rstd::addressof(node), depth);
    }
    auto state = m_nodes_by_address.get(rstd::addressof(node));
    if (state.is_some()) {
        (**state)->parallax.depth    = { depth[usize()], depth[usize(1)] };
        (**state)->parallax.authored = true;
    }
    return owner.is_some() || state.is_some();
}

bool UniformSceneState::ApplyObjectParallaxDepth(i32 object_id, const Json& property) {
    const auto&     value = SceneUserPropertyPayload(property);
    array<float, 2> depth {};
    if (owe::GetJsonValue(value, depth)) return SetObjectParallaxDepth(object_id, depth);

    auto scalar = UserScalar(property);
    if (scalar.is_none()) return false;
    return SetObjectParallaxDepth(object_id, { *scalar, *scalar });
}

auto UniformSceneState::NodeParallaxDepth(const SceneNode& node) const -> Option<array<float, 2>> {
    auto owner = m_parallax_owners.get(rstd::addressof(node));
    if (owner.is_some() && **owner != i32()) {
        auto depth = m_object_parallax_depths.get(**owner);
        if (depth.is_some()) return Some((*depth)->clone());
    }
    auto depth = m_node_parallax_depths.get(rstd::addressof(node));
    if (depth.is_some()) return Some(array<float, 2> { (**depth)[usize()], (**depth)[usize(1)] });
    auto state = m_nodes_by_address.get(rstd::addressof(node));
    return state.is_some() ? Some((**state)->parallax.depth) : None();
}

auto UniformSceneState::FindNodeState(const SceneNode* node) const -> const UniformNodeState* {
    if (node == nullptr) return nullptr;
    auto found = m_nodes_by_address.get(node);
    if (found.is_none()) return nullptr;
    return rstd::addressof(***found);
}

void UniformSceneState::SetPointerInput(double x, double y) {
    m_pointer_input = { static_cast<float>(x), static_cast<float>(y) };
}

void UniformSceneState::SetAudioSpectrum(const scene_audio::Buffers& buffers) {
    m_inputs.audio = buffers;
}

auto UniformSceneState::LogicalParallaxState(const UniformNodeState& state) const
    -> const UniformNodeState* {
    const UniformNodeState* current = rstd::addressof(state);
    if (state.effect_projection_node.is_some()) {
        if (auto* found = FindNodeState(rstd::addressof(**state.effect_projection_node));
            found != nullptr) {
            current = found;
        }
    } else if (state.object_id != i32()) {
        auto group = m_nodes_by_object.get(state.object_id);
        if (group.is_some()) {
            for (usize index {}; index < (*group)->len(); ++index) {
                const auto& candidate = (**group)[index];
                // Inactive effects can have no camera yet, but their origin is not the layer's.
                if (candidate->effect_projection_node.is_none() &&
                    candidate->node->Camera().is_empty()) {
                    current = rstd::addressof(*candidate);
                    break;
                }
            }
        }
    }
    // Effect toggles change camera routing, not the implicit origin of a composed surface.
    bool inherit_origin =
        ! current->parallax.authored && current->node->HasLayer() && ! current->node->Perspective();
    const UniformNodeState* cursor    = current;
    auto                    remaining = m_nodes.len();
    while (remaining != usize()) {
        auto* parent = ParentParallaxState(*cursor);
        if (parent == nullptr) break;
        --remaining;
        if (! parent->propagate_parallax_to_children) break;
        cursor = parent;
        if (parent->parallax.authored) {
            current        = parent;
            inherit_origin = false;
        } else if (inherit_origin) {
            if (parent->node->Perspective()) {
                inherit_origin = false;
            } else if (! parent->node->HasLayer()) {
                current        = parent;
                inherit_origin = false;
            }
        }
    }
    return current;
}

auto UniformSceneState::ParentParallaxState(const UniformNodeState& current) const
    -> const UniformNodeState* {
    for (auto* parent = current.node->Parent(); parent != nullptr; parent = parent->Parent()) {
        if (auto* found = FindNodeState(parent); found != nullptr) return found;
    }
    return nullptr;
}

auto UniformSceneState::ComputeParallaxOffset(const UniformNodeState& state,
                                              const SceneCamera&      camera,
                                              SceneRenderViewKind view) const -> array<float, 2> {
    const auto* source = LogicalParallaxState(state);

    array<float, 2> depth_values;
    if (source->parallax.authored) {
        depth_values = source->parallax.depth;
        if (wpscene::IsZeroParallaxDepth(depth_values)) return { 0.0f, 0.0f };
    } else if (m_orthographic_implicit_parallax) {
        depth_values = wpscene::kImplicitOrthographicParallaxDepth;
    } else {
        return { 0.0f, 0.0f };
    }

    source->node->UpdateTrans();
    const Vector3f node_position = source->node->ModelTrans().block<3, 1>(0, 3).cast<float>();
    const Vector2f depth { depth_values[usize(0)], depth_values[usize(1)] };
    const auto     ortho_values = Ortho();
    const Vector2f ortho { ortho_values[usize(0)], ortho_values[usize(1)] };
    const Vector2f pointer(Inputs().pointer.data());
    const Vector2f pointer_offset  = Scaling(1.0f, -1.0f) * (Vector2f { 0.5f, 0.5f } - pointer);
    const Vector2f mouse           = pointer_offset.cwiseProduct(ortho) * MouseParallaxInfluence();
    const Vector3f camera_position = camera.GetPosition(view).cast<float>();
    const Vector2f offset =
        (node_position.head<2>() - camera_position.head<2>() + mouse).cwiseProduct(depth) *
        CameraParallax().amount;
    return { offset.x(), offset.y() };
}

auto UniformCameraShake::Sample(float runtime, bool orthographic, float height) const -> Vector3d {
    if (! enable) return Vector3d::Zero();
    const float time  = runtime * (speed * speed);
    const float power = f32(roughness).powf(f32(3.0f)).to_primitive();
    Vector3f    offset { f32(time).cos().to_primitive(),
                         f32(time * 1.333f).sin().to_primitive(),
                         f32(time).sin().to_primitive() };
    float       scale = amplitude * 0.1f;
    if (orthographic) {
        offset.z() = 0.0f;
        scale *= height * 0.1f;
    }
    if (power > 0.001f && power != 1.0f) {
        const float length = offset.norm();
        offset = (offset * (1.0f / length)) * f32(length).powf(f32(power)).to_primitive();
    }
    offset *= scale;
    return offset.allFinite() ? Vector3d(offset.cast<double>()) : Vector3d::Zero();
}

void UniformRuntimeSystem::Update(ref<SceneFrame> frame) {
    m_state->Advance(*frame);
    m_scene.SetActiveCameraViewOffset(
        m_state->CameraShake().Sample(static_cast<float>(frame->elapsed.to_primitive()),
                                      m_orthographic,
                                      m_state->Ortho()[usize(1)]));
}

void UniformSceneState::Advance(const SceneFrame& frame) {
    m_inputs.pointer_last = m_inputs.pointer;
    const double delay    = rstd::cmp::max(static_cast<double>(m_camera_parallax.delay), 0.0);
    if (delay <= 0.0) {
        m_inputs.pointer = m_pointer_input;
        return;
    }

    // Delay 0 snaps. Small delay stays a follow; the rate reaches 0 at 3.
    // Delay 2 is still a follow, not a two-second time constant.
    constexpr double kDelayRange   = 3.0;
    constexpr double kResponseRate = 10.0;
    const double     rate          = kResponseRate * rstd::cmp::max(1.0 - delay / kDelayRange, 0.0);
    if (rate <= 0.0) return;

    const double t = rstd::cmp::min(rate * rstd::cmp::max(frame.delta.to_primitive(), 0.0), 1.0);
    for (usize index {}; index < m_inputs.pointer.len(); ++index) {
        const auto current = m_inputs.pointer[index];
        m_inputs.pointer[index] =
            static_cast<float>(current + (m_pointer_input[index] - current) * t);
    }
}

void UniformSceneState::ApplyUserProperty(ref<str> field, const Json& property) {
    auto value = UserScalar(property);
    if (value.is_none()) return;
    if (field == "cameraparallax"_str) {
        m_camera_parallax.enable = *value >= 0.5f;
    } else if (field == "cameraparallaxamount"_str) {
        m_camera_parallax.amount = *value;
    } else if (field == "cameraparallaxdelay"_str) {
        m_camera_parallax.delay = *value;
    } else if (field == "cameraparallaxmouseinfluence"_str) {
        m_camera_parallax.mouse_influence = *value;
    } else if (field == "camerashake"_str) {
        m_camera_shake.enable = *value >= 0.5f;
    } else if (field == "camerashakeamplitude"_str) {
        m_camera_shake.amplitude = *value;
    } else if (field == "camerashakespeed"_str) {
        m_camera_shake.speed = *value;
    } else if (field == "camerashakeroughness"_str) {
        m_camera_shake.roughness = *value;
    }
}

auto TransformUniformSource::Describe(mut_ref<dyn<UniformBindingSink>> sink) const
    -> Result<empty, UniformError> {
    using Output = TransformUniformOutput;
    auto model   = Bind(sink, Output::Model, G_M, UniformValueShape::Matrix(u32(4), u32(4)));
    if (model.is_err()) return model;

    const array<BindingEntry<Output>, 19> entries {
        BindingEntry<Output> {
            Output::ModelInverse, G_MI, UniformValueShape::Matrix(u32(4), u32(4)) },
        BindingEntry<Output> {
            Output::NormalModel, G_NORMALMODELMATRIX, UniformValueShape::Matrix(u32(3), u32(3)) },
        BindingEntry<Output> {
            Output::AlternateModel, G_AM, UniformValueShape::Matrix(u32(4), u32(4)) },
        BindingEntry<Output> {
            Output::ModelViewProjection, G_MVP, UniformValueShape::Matrix(u32(4), u32(4)) },
        BindingEntry<Output> {
            Output::ModelViewProjectionInverse, G_MVPI, UniformValueShape::Matrix(u32(4), u32(4)) },
        BindingEntry<Output> {
            Output::EyePosition, G_EYEPOSITION, UniformValueShape::Float(u32(3)) },
        BindingEntry<Output> {
            Output::EffectModel, G_EFFECTMODELMATRIX, UniformValueShape::Matrix(u32(4), u32(4)) },
        BindingEntry<Output> {
            Output::EffectModelViewProjection, G_EMVP, UniformValueShape::Matrix(u32(4), u32(4)) },
        BindingEntry<Output> { Output::EffectModelViewProjectionInverse,
                               G_EFFECTMODELVIEWPROJECTIONMATRIXINVERSE,
                               UniformValueShape::Matrix(u32(4), u32(4)) },
        BindingEntry<Output> {
            Output::LayerModel, G_LAYERMODELMATRIX, UniformValueShape::Matrix(u32(4), u32(4)) },
        BindingEntry<Output> { Output::EffectTextureViewProjection,
                               G_ETVP,
                               UniformValueShape::Matrix(u32(4), u32(4)) },
        BindingEntry<Output> { Output::EffectTextureViewProjectionInverse,
                               G_ETVPI,
                               UniformValueShape::Matrix(u32(4), u32(4)) },
        BindingEntry<Output> {
            Output::ViewProjection, G_VP, UniformValueShape::Matrix(u32(4), u32(4)) },
        BindingEntry<Output> { Output::ViewRight, G_VIEWRIGHT, UniformValueShape::Float(u32(3)) },
        BindingEntry<Output> { Output::ViewUp, G_VIEWUP, UniformValueShape::Float(u32(3)) },
        BindingEntry<Output> {
            Output::ViewForward, G_VIEWFORWARD, UniformValueShape::Float(u32(3)) },
        BindingEntry<Output> {
            Output::OrientationRight, G_ORIENTATIONRIGHT, UniformValueShape::Float(u32(3)) },
        BindingEntry<Output> {
            Output::OrientationUp, G_ORIENTATIONUP, UniformValueShape::Float(u32(3)) },
        BindingEntry<Output> {
            Output::OrientationForward, G_ORIENTATIONFORWARD, UniformValueShape::Float(u32(3)) },
    };
    return BindEntries(sink, entries);
}

auto TransformUniformSource::Version(ref<dyn<UniformUpdateContext>> context) const -> u64 {
    return context->Frame()->revision;
}

auto TransformUniformSource::Evaluate(ref<dyn<UniformUpdateContext>> context,
                                      mut_ref<dyn<UniformValueSink>> sink) const
    -> Result<empty, UniformError> {
    auto camera_ref = m_node->camera_resolver->Resolve(*m_node->node);
    if (camera_ref.is_none()) return Ok(empty {});

    using Output = TransformUniformOutput;
    UniformWriter writer(sink);
    auto&         node        = *m_node->node;
    auto&         camera      = **camera_ref;
    const auto    render_view = context->RenderView();

    const bool req_mi           = writer.Wants(Output::ModelInverse);
    const bool req_m            = writer.Wants(Output::Model);
    const bool req_normal_model = writer.Wants(Output::NormalModel);
    const bool req_am           = writer.Wants(Output::AlternateModel);
    const bool req_mvp          = writer.Wants(Output::ModelViewProjection);
    const bool req_mvpi         = writer.Wants(Output::ModelViewProjectionInverse);
    const bool req_emvp         = writer.Wants(Output::EffectModelViewProjection);
    const bool req_emvpi        = writer.Wants(Output::EffectModelViewProjectionInverse);
    const bool req_effect_model = writer.Wants(Output::EffectModel);
    const bool req_layer_model  = writer.Wants(Output::LayerModel);
    const bool req_orientation  = writer.Wants(Output::OrientationRight) ||
                                  writer.Wants(Output::OrientationUp) ||
                                  writer.Wants(Output::OrientationForward);
    const bool req_view_right   = writer.Wants(Output::ViewRight);
    const bool req_view_up      = writer.Wants(Output::ViewUp);
    const bool req_view_forward = writer.Wants(Output::ViewForward);
    const bool req_vp           = writer.Wants(Output::ViewProjection);

    Matrix4d view_projection;
    if (req_vp || req_mvp || req_mvpi) {
        view_projection = camera.GetViewProjectionMatrix(render_view);
        if (m_node->reverse_depth)
            view_projection.row(2) = (view_projection.row(3) - view_projection.row(2)).eval();
        if (req_vp) writer.Write(Output::ViewProjection, ShaderValue::fromMatrix(view_projection));
    }
    if (writer.Wants(Output::EyePosition)) {
        if (m_node->eye_position_override.is_some()) {
            writer.Write(Output::EyePosition, *m_node->eye_position_override);
        } else if (m_node->use_camera_eye_position || camera.IsPerspective()) {
            const Vector3f position = camera.GetPosition(render_view).cast<float>();
            writer.Write(Output::EyePosition,
                         array<float, 3> { position.x(), position.y(), position.z() });
        }
    }

    const auto write_axis = [&](Output output, const Vector3d& axis) {
        writer.Write(output,
                     array<float, 3> { static_cast<float>(axis.x()),
                                       static_cast<float>(axis.y()),
                                       static_cast<float>(axis.z()) });
    };
    Matrix3d view;
    if (req_orientation || req_view_right || req_view_up || req_view_forward) {
        view = camera.GetViewMatrix(render_view).block<3, 3>(0, 0);
        if (req_view_right) write_axis(Output::ViewRight, view.row(0).normalized());
        if (req_view_up) write_axis(Output::ViewUp, view.row(1).normalized());
        if (req_view_forward) write_axis(Output::ViewForward, -view.row(2).normalized());
    }

    const bool needs_effect_model = req_effect_model || req_emvp || req_emvpi;
    if (req_m || req_normal_model || req_am || req_mvp || req_mi || req_mvpi ||
        needs_effect_model || req_layer_model || req_orientation) {
        if (! m_node->vertices_in_world_space) node.UpdateTrans();
        Matrix4d model = m_node->vertices_in_world_space ? Matrix4d::Identity() : node.ModelTrans();
        const auto& parallax = m_state->CameraParallax();
        auto        attached = camera.GetAttachedNode();
        // A layer camera renders the complete local surface; its outer draw owns parallax.
        const bool layer_camera = attached.is_some() && (*attached)->HasLayer();
        const bool apply_model_parallax =
            node.Camera() != "effect"_str && parallax.enable && ! layer_camera;
        array<float, 2> shift {};
        if (apply_model_parallax) {
            shift = m_state->ComputeParallaxOffset(*m_node, camera, render_view);
            if (shift[usize(0)] != 0.0f || shift[usize(1)] != 0.0f) {
                model = Affine3d(Translation3d(Vector3d(shift[usize(0)], shift[usize(1)], 0.0)))
                            .matrix() *
                        model;
            }
        }

        model *= node.GeometryTransform();
        if (auto* mesh = node.Mesh(); mesh != nullptr) model *= mesh->GeometryTransform();

        if (req_orientation) {
            const Matrix3d model_axes = model.block<3, 3>(0, 0);
            // Sprite tangents are local; world-space particles must not inherit emitter rotation.
            const Vector3d backward = view.row(2).normalized();
            Vector3d       up       = model_axes.col(1);
            up -= backward * backward.dot(up);
            if (up.squaredNorm() <= 1e-20) up = view.row(1).normalized();
            Vector3d forward = model_axes.transpose() * backward;
            up               = model_axes.transpose() * up;
            Vector3d right   = up.cross(forward);
            if (forward.squaredNorm() > 1e-20 && right.squaredNorm() > 1e-20) {
                forward.normalize();
                right.normalize();
                up = forward.cross(right).normalized();
            } else {
                right   = Vector3d::UnitX();
                up      = Vector3d::UnitY();
                forward = Vector3d::UnitZ();
            }
            write_axis(Output::OrientationRight, right);
            write_axis(Output::OrientationUp, up);
            write_axis(Output::OrientationForward, forward);
        }

        if (req_m) writer.Write(Output::Model, ShaderValue::fromMatrix(model));
        if (req_normal_model) {
            Matrix3d normal_model = model.block<3, 3>(0, 0);
            if (f64(normal_model.determinant()).abs().to_primitive() > 1e-12) {
                normal_model = normal_model.inverse().transpose();
                for (Eigen::Index row {}; row < normal_model.rows(); ++row) {
                    normal_model.row(row).normalize();
                }
            } else {
                normal_model.setIdentity();
            }
            writer.Write(Output::NormalModel, ShaderValue::fromMatrix(normal_model));
        }
        if (req_am) writer.Write(Output::AlternateModel, ShaderValue::fromMatrix(model));
        if (req_mi) writer.Write(Output::ModelInverse, ShaderValue::fromMatrix(model.inverse()));
        if (req_mvp || req_mvpi) {
            const Matrix4d mvp = view_projection * model;
            if (req_mvp) writer.Write(Output::ModelViewProjection, ShaderValue::fromMatrix(mvp));
            if (req_mvpi)
                writer.Write(Output::ModelViewProjectionInverse,
                             ShaderValue::fromMatrix(mvp.inverse()));
        }
        if (needs_effect_model || req_layer_model) {
            Matrix4d layer_model  = model;
            Matrix4d effect_model = model;
            if (m_node->effect_projection_node.is_some()) {
                auto& source = **m_node->effect_projection_node;
                source.UpdateTrans();
                layer_model  = source.ModelTrans() * source.GeometryTransform();
                effect_model = layer_model;
                if (needs_effect_model && m_node->effect_projection_size[usize(0)] > 0.0f &&
                    m_node->effect_projection_size[usize(1)] > 0.0f) {
                    effect_model =
                        effect_model *
                        Affine3d(
                            Scaling(
                                static_cast<double>(m_node->effect_projection_size[usize(0)]) * 0.5,
                                static_cast<double>(m_node->effect_projection_size[usize(1)]) * 0.5,
                                1.0))
                            .matrix();
                }
                // Screen compose can bind g_EffectModel / g_LayerModel instead of
                // g_Model. Keep those matrices on the same shift as the layer.
                if (apply_model_parallax && (shift[usize(0)] != 0.0f || shift[usize(1)] != 0.0f)) {
                    const auto parallax_model =
                        Affine3d(Translation3d(Vector3d(shift[usize(0)], shift[usize(1)], 0.0)))
                            .matrix();
                    if (req_layer_model) layer_model = parallax_model * layer_model;
                    if (needs_effect_model) effect_model = parallax_model * effect_model;
                }
            }
            if (req_layer_model)
                writer.Write(Output::LayerModel, ShaderValue::fromMatrix(layer_model));
            if (req_effect_model)
                writer.Write(Output::EffectModel, ShaderValue::fromMatrix(effect_model));
            if (req_emvp || req_emvpi) {
                const Matrix4d effect_view =
                    m_node->camera_resolver->Active()->GetViewProjectionMatrix(render_view);
                const Matrix4d effect_mvp = effect_view * effect_model;
                if (req_emvp)
                    writer.Write(Output::EffectModelViewProjection,
                                 ShaderValue::fromMatrix(effect_mvp));
                if (req_emvpi)
                    writer.Write(Output::EffectModelViewProjectionInverse,
                                 ShaderValue::fromMatrix(effect_mvp.inverse()));
            }
        }
    }

    return writer.Finish();
}

auto FrameUniformSource::Describe(mut_ref<dyn<UniformBindingSink>> sink) const
    -> Result<empty, UniformError> {
    using Output = FrameUniformOutput;
    auto global  = BindGlobalProducer(sink, GlobalUniformProducer::Frame);
    if (global.is_err()) return global;
    const array<BindingEntry<Output>, 7> entries {
        BindingEntry<Output> { Output::TexelSize, G_TEXELSIZE, UniformValueShape::Float(u32(2)) },
        BindingEntry<Output> {
            Output::TexelSizeHalf, G_TEXELSIZEHALF, UniformValueShape::Float(u32(2)) },
        BindingEntry<Output> { Output::Screen, G_SCREEN, UniformValueShape::Float(u32(3)) },
        BindingEntry<Output> {
            Output::AmbientColor, G_LIGHTAMBIENTCOLOR, UniformValueShape::Float(u32(3)) },
        BindingEntry<Output> {
            Output::SkylightColor, G_LIGHTSKYLIGHTCOLOR, UniformValueShape::Float(u32(3)) },
        BindingEntry<Output> {
            Output::FogDistanceColor, G_FOGDISTANCECOLOR, UniformValueShape::Float(u32(3)) },
        BindingEntry<Output> {
            Output::FogHeightColor, G_FOGHEIGHTCOLOR, UniformValueShape::Float(u32(3)) },
    };
    return BindEntries(sink, entries);
}

auto FrameUniformSource::Version(ref<dyn<UniformUpdateContext>> context) const -> u64 {
    return context->Frame()->revision;
}

auto FrameUniformSource::Evaluate(ref<dyn<UniformUpdateContext>> context,
                                  mut_ref<dyn<UniformValueSink>> sink) const
    -> Result<empty, UniformError> {
    using Output = FrameUniformOutput;
    UniformWriter writer(sink);
    const auto    frame  = context->Frame();
    const auto&   inputs = m_state->Inputs();

    writer.Write(Output::Time, static_cast<float>(frame->elapsed.to_primitive()));
    writer.Write(Output::FrameTime, static_cast<float>(frame->delta.to_primitive()));
    writer.Write(Output::DayTime, 0.0f);
    writer.Write(Output::AmbientColor, m_state->AmbientColor());
    writer.Write(Output::SkylightColor, m_state->SkylightColor());
    writer.Write(Output::FogDistanceColor, m_state->FogDistanceColor());
    writer.Write(Output::FogHeightColor, m_state->FogHeightColor());
    writer.Write(Output::PointerPosition, inputs.pointer);
    writer.Write(Output::PointerPositionLast, inputs.pointer_last);
    if (writer.Wants(Output::TexelSize) || writer.Wants(Output::TexelSizeHalf) ||
        writer.Wants(Output::Screen)) {
        auto       resources = context->Resources();
        const auto texel     = resources->TexelSize();
        const auto viewport  = resources->Viewport();
        writer.Write(Output::TexelSize, texel);
        writer.Write(Output::TexelSizeHalf,
                     array<float, 2> { texel[usize(0)] * 0.5f, texel[usize(1)] * 0.5f });
        const float aspect =
            viewport[usize(1)] > 0.0f ? viewport[usize(0)] / viewport[usize(1)] : 1.0f;
        writer.Write(Output::Screen,
                     array<float, 3> { viewport[usize(0)], viewport[usize(1)], aspect });
    }

    Vector2f    parallax_position { 0.5f, 0.5f };
    const auto& parallax = m_state->CameraParallax();
    if (parallax.enable) {
        const Vector2f centered = Vector2f(inputs.pointer.data()) - Vector2f { 0.5f, 0.5f };
        parallax_position = Vector2f { 0.5f, 0.5f } +
                            (Scaling(1.0f, -1.0f) * centered) * m_state->MouseParallaxInfluence();
    }
    writer.Write(Output::ParallaxPosition,
                 array<float, 2> { parallax_position.x(), parallax_position.y() });
    return writer.Finish();
}

auto AudioUniformSource::Describe(mut_ref<dyn<UniformBindingSink>> sink) const
    -> Result<empty, UniformError> {
    return BindGlobalProducer(sink, GlobalUniformProducer::Audio);
}

auto AudioUniformSource::Version(ref<dyn<UniformUpdateContext>> context) const -> u64 {
    return context->Frame()->revision;
}

auto AudioUniformSource::AcquireBindingLease() const -> Option<Box<dyn<UniformBindingLease>>> {
    return Some(m_state->AcquireAudioResponse());
}

auto ParticleTrailUniformSource::AcquireBindingLease() const
    -> Option<Box<dyn<UniformBindingLease>>> {
    return MakeSceneUniformBindingLease(m_state);
}

auto AudioUniformSource::Evaluate(ref<dyn<UniformUpdateContext>>,
                                  mut_ref<dyn<UniformValueSink>> sink) const
    -> Result<empty, UniformError> {
    using Output = AudioUniformOutput;
    UniformWriter writer(sink);
    const auto&   inputs      = m_state->Inputs();
    auto          write_audio = [&](Output output, slice<float> values) {
        if (writer.Wants(output))
            writer.Write(output, UniformValue(values.as_raw_ptr(), values.len()));
    };
    write_audio(Output::Spectrum16Left, inputs.audio.bands16.left.as_slice());
    write_audio(Output::Spectrum16Right, inputs.audio.bands16.right.as_slice());
    write_audio(Output::Spectrum32Left, inputs.audio.bands32.left.as_slice());
    write_audio(Output::Spectrum32Right, inputs.audio.bands32.right.as_slice());
    write_audio(Output::Spectrum64Left, inputs.audio.bands64.left.as_slice());
    write_audio(Output::Spectrum64Right, inputs.audio.bands64.right.as_slice());
    return writer.Finish();
}

auto ColorUniformSource::Describe(mut_ref<dyn<UniformBindingSink>> sink) const
    -> Result<empty, UniformError> {
    using Output = ColorUniformOutput;
    const array<BindingEntry<Output>, 5> entries {
        BindingEntry<Output> { Output::UserAlpha, G_USERALPHA, UniformValueShape::Float(u32(1)) },
        BindingEntry<Output> { Output::Color4, G_COLOR4, UniformValueShape::Float(u32(4)) },
        BindingEntry<Output> { Output::Color, G_COLOR, UniformValueShape::Float(u32(3)) },
        BindingEntry<Output> { Output::Alpha, G_ALPHA, UniformValueShape::Float(u32(1)) },
        BindingEntry<Output> { Output::Brightness, G_BRIGHTNESS, UniformValueShape::Float(u32(1)) },
    };
    return BindEntries(sink, entries);
}

auto ColorUniformSource::Version(ref<dyn<UniformUpdateContext>> context) const -> u64 {
    return context->Frame()->revision;
}

auto ColorUniformSource::Evaluate(ref<dyn<UniformUpdateContext>>,
                                  mut_ref<dyn<UniformValueSink>> sink) const
    -> Result<empty, UniformError> {
    using Output = ColorUniformOutput;
    UniformWriter writer(sink);
    const auto&   node           = *m_node;
    const bool    has_user_alpha = writer.Wants(Output::UserAlpha);
    const bool    has_alpha      = writer.Wants(Output::Alpha);
    const bool    has_color4     = writer.Wants(Output::Color4);
    const bool    has_color      = writer.Wants(Output::Color);
    auto          write_color4   = [&](const Vector3f& color, float alpha) {
        writer.Write(Output::Color4, array<float, 4> { color.x(), color.y(), color.z(), alpha });
    };
    auto write_color = [&](const Vector3f& color) {
        writer.Write(Output::Color, array<float, 3> { color.x(), color.y(), color.z() });
    };
    if (node.IsAlphaOverridden()) {
        if (has_user_alpha) writer.Write(Output::UserAlpha, node.EffectiveAlpha());
        if (has_alpha) writer.Write(Output::Alpha, node.EffectiveAlpha());
        if (has_color4) {
            if (! has_user_alpha) {
                write_color4(node.IsColorOverridden() ? node.Color() : node.BaseColor(),
                             node.EffectiveAlpha());
            } else if (node.IsColorOverridden()) {
                write_color4(node.Color(), node.BaseAlpha());
            }
        }
        if (has_color && node.IsColorOverridden()) write_color(node.Color());
    } else if (node.IsColorOverridden()) {
        if (has_color4) write_color4(node.Color(), node.BaseAlpha());
        if (has_color) write_color(node.Color());
    }
    if (node.IsBrightnessOverridden()) writer.Write(Output::Brightness, node.Brightness());
    return writer.Finish();
}

auto ShadowAtlasLayout::Viewports(usize batch_index) const -> Vec<SceneShadowViewport> {
    const auto& batch     = m_batches[batch_index];
    const auto  extent    = TileExtent();
    const auto  face      = PointFaceExtent();
    const auto  width     = batch.point ? face[usize()] : extent;
    const auto  height    = batch.point ? face[usize(1)] : extent;
    const auto  count     = batch.point ? kMaxViewsPerBatch : batch.tile_count;
    auto        viewports = Vec<SceneShadowViewport>::with_capacity(count);
    for (usize view {}; view < count; ++view) {
        const auto column = batch.point ? view % usize(2) : view;
        const auto row    = batch.point ? view / usize(2) : usize();
        const auto x =
            rstd::as_cast<u32>(batch.first_tile) * extent + rstd::as_cast<u32>(column) * width;
        const auto y = rstd::as_cast<u32>(row) * height;
        viewports.push(SceneShadowViewport {
            .x              = rstd::as_cast<f32>(x),
            .y              = rstd::as_cast<f32>(y + height),
            .width          = rstd::as_cast<f32>(width),
            .height         = -rstd::as_cast<f32>(height),
            .scissor_x      = rstd::as_cast<i32>(x),
            .scissor_y      = rstd::as_cast<i32>(y),
            .scissor_width  = width,
            .scissor_height = height,
        });
    }
    return viewports;
}

namespace
{
struct PointProjection {
    Matrix4d matrix { Matrix4d::Zero() };
    float    penumbra {};
};

auto BuildPointProjection(const SceneLight& light, const ShadowAtlasLayout& layout)
    -> PointProjection {
    constexpr double near_clip = 0.05;
    const double     far_clip  = light.radius();
    if (! f64(far_clip).is_finite() || far_clip <= near_clip) return {};
    const auto settings = layout.Settings();
    const auto penumbra = f32(light.desc().penumbra * 0.5f).clamp(f32(), f32(1.0f)).to_primitive();
    Matrix4d   matrix   = Matrix4d::Zero();
    matrix(2, 2)        = near_clip / (far_clip - near_clip);
    matrix(2, 3)        = far_clip * matrix(2, 2);
    matrix(3, 2)        = -1.0;
    if (settings.pcss) {
        const double radius = settings.quality == SceneShadowQuality::Ultra ? 24.0 : 12.0;
        const double margin = 2.0 * (1.0 + radius * penumbra);
        const auto   face   = layout.PointFaceExtent();
        matrix(0, 0)        = 1.0 - margin / face[usize()].to_primitive();
        matrix(1, 1)        = 1.0 - margin / face[usize(1)].to_primitive();
    } else {
        double fov = 94.0;
        if (settings.quality == SceneShadowQuality::High) fov = 92.0;
        if (settings.quality == SceneShadowQuality::Ultra) fov = 91.2;
        matrix(0, 0) = matrix(1, 1) =
            1.0 / (f64(fov / 360.0) * f64::consts::PI).tan().to_primitive();
    }
    return { matrix, penumbra };
}

void WritePointMatrices(Matrix4d projection, const Vector3d& origin, array<float, 96>& matrices) {
    // Signed world axes for the +X, -X, +Y, -Y, +Z, -Z faces in CalculateProjectedCoordsPoint.
    static constexpr int axes[6][3] = { { 3, 2, -1 }, { -3, 2, 1 },  { 1, 3, -2 },
                                        { 1, -3, 2 }, { -1, 2, -3 }, { 1, 2, 3 } };
    // Only the caster gets the light-space depth bias.
    projection(2, 3) -= 0.001;
    for (usize face {}; face < ShadowAtlasLayout::kMaxViewsPerBatch; ++face) {
        Matrix4d view = Matrix4d::Zero();
        view(3, 3)    = 1.0;
        for (int row = 0; row < 3; ++row) {
            const int    axis  = axes[face.to_primitive()][row];
            const int    index = (axis < 0 ? -axis : axis) - 1;
            const double sign  = axis < 0 ? -1.0 : 1.0;
            view(row, index)   = sign;
            view(row, 3)       = -origin[index] * sign;
        }
        const Matrix4f matrix = (projection * view).cast<float>();
        for (usize i {}; i < usize(16); ++i)
            matrices[face * usize(16) + i] = matrix.data()[i.to_primitive()];
    }
}
} // namespace

auto VolumetricUniformSource::Describe(mut_ref<dyn<UniformBindingSink>> sink) const
    -> Result<empty, UniformError> {
    using O = VolumetricUniformOutput;
    const array<BindingEntry<O>, 10> entries {
        BindingEntry<O> { O::EyePosition, "g_EyePosition"_str, UniformValueShape::Float(u32(3)) },
        BindingEntry<O> { O::ViewProjection,
                          "g_ViewProjectionMatrix"_str,
                          UniformValueShape::Matrix(u32(4), u32(4)) },
        BindingEntry<O> { O::LightTransform,
                          "g_AltViewProjectionMatrix"_str,
                          UniformValueShape::Matrix(u32(4), u32(4)) },
        BindingEntry<O> { O::InverseViewProjection,
                          "g_EffectModelMatrix"_str,
                          UniformValueShape::Matrix(u32(4), u32(4)) },
        BindingEntry<O> { O::Parameters, "g_RenderVar1"_str, UniformValueShape::Float(u32(4)) },
        BindingEntry<O> { O::OriginDensity, "g_RenderVar2"_str, UniformValueShape::Float(u32(4)) },
        BindingEntry<O> { O::ColorExponent, "g_RenderVar4"_str, UniformValueShape::Float(u32(4)) },
        BindingEntry<O> { O::ShadowProjection,
                          "g_AltModelMatrix"_str,
                          UniformValueShape::Matrix(u32(4), u32(4)) },
        BindingEntry<O> {
            O::ShadowTransform, "g_RenderVar0"_str, UniformValueShape::Float(u32(4)) },
        BindingEntry<O> { O::Direction, "g_RenderVar3"_str, UniformValueShape::Float(u32(4)) },
    };
    return BindEntries(sink, entries);
}

auto VolumetricUniformSource::Version(ref<dyn<UniformUpdateContext>> context) const -> u64 {
    return context->Frame()->revision;
}

auto VolumetricUniformSource::Evaluate(ref<dyn<UniformUpdateContext>> context,
                                       mut_ref<dyn<UniformValueSink>> sink) const
    -> Result<empty, UniformError> {
    using O = VolumetricUniformOutput;
    UniformWriter     writer(sink);
    auto              camera = m_scene->ActiveCameraHandle();
    const SceneLight* light  = nullptr;
    for (const auto& candidate : m_scene->Lights())
        if (candidate->node() == m_light_node.as_ptr().as_raw_ptr())
            light = candidate.as_ptr().as_raw_ptr();
    if (! light || ! camera) {
        writer.Write(O::EyePosition, array<float, 3> {});
        const auto identity = ShaderValue::fromMatrix(Matrix4d::Identity());
        writer.Write(O::ViewProjection, identity);
        writer.Write(O::LightTransform, identity);
        writer.Write(O::InverseViewProjection, identity);
        writer.Write(O::ShadowProjection, identity);
        writer.Write(O::ShadowTransform, array<float, 4> {});
        writer.Write(O::Direction, array<float, 4> {});
        writer.Write(O::Parameters, array<float, 4> { 1.0f, 1.0f, 1.0f, 0.0f });
        writer.Write(O::OriginDensity, array<float, 4> {});
        writer.Write(O::ColorExponent, array<float, 4> { 0.0f, 0.0f, 0.0f, 1.0f });
        return writer.Finish();
    }
    const auto& desc = light->desc();
    m_light_node->UpdateTrans();
    const Vector3d origin = m_light_node->ModelTrans().block<3, 1>(0, 3);
    Matrix4d       model  = Matrix4d::Identity();
    const double   radius = rstd::cmp::max(0.001, static_cast<double>(light->radius()));
    const bool     point  = light->type() == SceneLightType::Point;
    const auto     projection =
        point ? BuildPointProjection(*light, *m_shadows).matrix : SpotLightViewProjection(*light);
    if (! point) {
        model = projection.inverse();
    } else {
        model.block<3, 3>(0, 0) *= radius;
        model.block<3, 1>(0, 3) = origin;
    }
    const Matrix4d vp  = (**camera).GetViewProjectionMatrix();
    const Vector3d eye = (**camera).GetPosition();
    writer.Write(O::EyePosition,
                 array<float, 3> { static_cast<float>(eye.x()),
                                   static_cast<float>(eye.y()),
                                   static_cast<float>(eye.z()) });
    writer.Write(O::ViewProjection, ShaderValue::fromMatrix(vp));
    writer.Write(O::LightTransform, ShaderValue::fromMatrix(model));
    writer.Write(O::InverseViewProjection, ShaderValue::fromMatrix(Matrix4d(vp.inverse())));
    writer.Write(O::ShadowProjection, ShaderValue::fromMatrix(projection));
    m_shadows->PrepareLights(*m_scene, context->Frame()->revision);
    const auto shadow = m_shadows->ActiveBinding(m_light_node->ID());
    writer.Write(O::ShadowTransform,
                 shadow ? m_shadows->Transform((*shadow)->first_tile) : array<float, 4> {});
    const Vector3d direction = m_light_node->ModelTrans().block<3, 1>(0, 0).normalized();
    if (point)
        writer.Write(O::Direction,
                     array<float, 4> { static_cast<float>(projection(2, 2)),
                                       static_cast<float>(projection(2, 3)),
                                       static_cast<float>(projection(3, 2)),
                                       0.0f });
    else
        writer.Write(O::Direction,
                     array<float, 4> { static_cast<float>(direction.x()),
                                       static_cast<float>(direction.y()),
                                       static_cast<float>(direction.z()),
                                       0.0f });
    writer.Write(O::Parameters,
                 array<float, 4> { light->radius() * 0.99f,
                                   desc.inner_cone_cos,
                                   desc.outer_cone_cos,
                                   light->intensity() });
    bool visible = light->runtimeVisible() && m_shadows->LightInView(*light);
    for (auto* node = light->node(); node; node = node->Parent()) visible &= node->Visible();
    const Vector3d delta  = (**camera).GetPosition() - origin;
    const double   margin = f64((**camera).NearClip()).abs().to_primitive() * 2.0;
    bool           inside = delta.norm() <= radius + margin;
    if (light->type() == SceneLightType::Spot) {
        const double axial  = delta.dot(direction);
        const double cosine = rstd::cmp::min(
            rstd::cmp::max(static_cast<double>(desc.outer_cone_cos), 0.001), 0.999999);
        const double cone_width =
            rstd::cmp::max(0.0, axial) * f64(1.0 - cosine * cosine).sqrt().to_primitive() / cosine;
        inside = axial >= -margin && axial <= radius + margin &&
                 (delta - direction * axial).norm() <= cone_width + margin;
    }
    const bool  selected = m_kind == VolumetricDrawKind::Back ||
                           (inside == (m_kind == VolumetricDrawKind::Fullscreen));
    const float density  = visible && selected ? desc.volumetric_density : 0.0f;
    writer.Write(O::OriginDensity,
                 array<float, 4> { static_cast<float>(origin.x()),
                                   static_cast<float>(origin.y()),
                                   static_cast<float>(origin.z()),
                                   density });
    const Vector3f color = m_light_node->IsColorOverridden() ? m_light_node->Color() : desc.color;
    writer.Write(O::ColorExponent,
                 array<float, 4> { color.x(), color.y(), color.z(), desc.volumetric_exponent });
    return writer.Finish();
}

auto LightUniformSource::Describe(mut_ref<dyn<UniformBindingSink>> sink) const
    -> Result<empty, UniformError> {
    return BindGlobalProducer(sink, GlobalUniformProducer::Light);
}

auto LightUniformSource::Version(ref<dyn<UniformUpdateContext>> context) const -> u64 {
    return context->Frame()->revision;
}

namespace
{
bool LightVisible(const SceneLight& light) {
    if (light.node() == nullptr || ! light.runtimeVisible()) return false;
    for (auto* node = light.node(); node; node = node->Parent()) {
        if (! node->Visible()) return false;
    }
    return true;
}

bool ProjectedSphereVisible(const Matrix4d& matrix, double near_clip, const Vector3d& center,
                            double radius) {
    const Vector4d clip  = matrix * center.homogeneous();
    const double   max_w = clip.w() + radius * matrix.row(3).head<3>().norm();
    if (max_w <= near_clip) return false;
    // For positive w the widest clip interval is at the back of the sphere's box.
    for (int axis = 0; axis < 2; ++axis) {
        if (std::abs(clip[axis]) > max_w + radius * matrix.row(axis).head<3>().norm()) return false;
    }
    return true;
}
} // namespace

void ShadowAtlasLayout::PrepareLights(const Scene& scene, u64 revision) {
    if (! m_has_point || (m_light_revision && *m_light_revision == revision)) return;
    m_light_revision       = Some(revision);
    m_point_count          = usize();
    auto           camera  = scene.ActiveCameraHandle();
    const bool     project = camera && (**camera).IsPerspective();
    const Matrix4d vp      = project ? (**camera).GetViewProjectionMatrix() : Matrix4d::Identity();
    usize          next_slot {};
    for (const auto& owned : scene.Lights()) {
        const auto& light = *owned;
        if (light.type() != SceneLightType::Point || ! LightVisible(light)) continue;
        auto&      node    = *light.node();
        const auto binding = Find(node.ID());
        if (! binding || m_point_count >= kMaxTiles) continue;
        node.UpdateTrans();
        const Vector3d origin = node.ModelTrans().block<3, 1>(0, 3);
        if (! origin.allFinite() || ! f32(light.radius()).is_finite() || light.radius() <= 0.05f)
            continue;
        if (project && ! ProjectedSphereVisible(vp, (**camera).NearClip(), origin, light.radius()))
            continue;
        while (next_slot < m_batches.len() && ! m_batches[next_slot].point) ++next_slot;
        if (next_slot == m_batches.len()) break;
        m_active_points[m_point_count++] = { node.ID(),
                                             m_batches[next_slot].first_tile,
                                             next_slot };
        ++next_slot;
    }
}

auto ShadowAtlasLayout::ActiveBinding(i32 object_id) const -> Option<ref<ShadowLightBinding>> {
    const auto fixed = Find(object_id);
    if (! fixed || ! m_light_revision || ! m_batches[(*fixed)->batch].point) return fixed;
    for (usize i {}; i < m_point_count; ++i)
        if (m_active_points[i].object_id == object_id)
            return Some(ref<ShadowLightBinding>::from_raw_parts(&m_active_points[i]));
    return None();
}

bool ShadowAtlasLayout::LightInView(const SceneLight& light) const {
    if (light.type() != SceneLightType::Point || ! light.node() || ! m_has_point) return true;
    const auto id = light.node()->ID();
    return ! Find(id) || ActiveBinding(id).is_some();
}

auto LightUniformSource::Evaluate(ref<dyn<UniformUpdateContext>> context,
                                  mut_ref<dyn<UniformValueSink>> sink) const
    -> Result<empty, UniformError> {
    m_shadows->PrepareLights(*m_scene, context->Frame()->revision);
    using Output = LightUniformOutput;
    UniformWriter    writer(sink);
    constexpr usize  max_lights { 4 };
    array<float, 12> positions {};
    array<float, 16> colors_radius {};
    array<float, 12> colors_legacy {};
    array<float, 16> directions_type {};
    array<float, 16> cones_exponent {};
    array<float, 4>  cast_shadow {};
    for (usize index {}; index < max_lights; ++index)
        directions_type[index * usize(4) + usize(3)] = -1.0f;
    usize index {};
    for (const auto& light_ref : m_scene->Lights()) {
        const auto& light = *light_ref;
        if (! LightVisible(light) || ! m_shadows->LightInView(light) ||
            light.type() == SceneLightType::Tube)
            continue;
        if (index >= max_lights) break;
        auto& node = *light.node();
        node.UpdateTrans();
        const auto transform = node.ModelTrans();
        const auto position  = transform.block<3, 1>(0, 3).cast<float>();
        auto       color     = light.color();
        if (node.IsColorOverridden()) color = node.Color() * light.intensity();
        positions[index * usize(3)]                = position.x();
        positions[index * usize(3) + usize(1)]     = position.y();
        positions[index * usize(3) + usize(2)]     = position.z();
        colors_radius[index * usize(4)]            = color.x();
        colors_radius[index * usize(4) + usize(1)] = color.y();
        colors_radius[index * usize(4) + usize(2)] = color.z();
        colors_radius[index * usize(4) + usize(3)] = light.radius();
        Eigen::Vector3d local_direction            = Eigen::Vector3d::UnitX();
        if (light.type() != SceneLightType::Spot) local_direction = -local_direction;
        const auto direction =
            (transform.block<3, 3>(0, 0) * local_direction).normalized().cast<float>();
        directions_type[index * usize(4)]            = direction.x();
        directions_type[index * usize(4) + usize(1)] = direction.y();
        directions_type[index * usize(4) + usize(2)] = direction.z();
        directions_type[index * usize(4) + usize(3)] = static_cast<float>(light.type());
        cones_exponent[index * usize(4)]             = light.desc().inner_cone_cos;
        cones_exponent[index * usize(4) + usize(1)]  = light.desc().outer_cone_cos;
        cones_exponent[index * usize(4) + usize(2)]  = light.exponent();
        cast_shadow[index]                           = light.desc().cast_shadow ? 1.0f : 0.0f;
        if (auto binding = m_shadows->ActiveBinding(node.ID()))
            cones_exponent[index * usize(4) + usize(3)] =
                static_cast<float>((*binding)->first_tile.to_primitive() + 1);
        if (index < usize(3)) {
            const auto premultiplied = color * light.radius() * light.radius();
            for (usize component {}; component < usize(3); ++component) {
                colors_legacy[index * usize(4) + component] =
                    premultiplied[component.to_primitive()];
            }
        }
        ++index;
    }
    writer.Write(Output::Position, positions);
    writer.Write(Output::ColorLegacy, colors_legacy);
    writer.Write(Output::ColorRadius, colors_radius);
    writer.Write(Output::DirectionType, directions_type);
    writer.Write(Output::ConeExponent, cones_exponent);
    writer.Write(Output::CastShadow, cast_shadow);
    return writer.Finish();
}

auto SceneLightUniformSource::Describe(mut_ref<dyn<UniformBindingSink>> sink) const
    -> Result<empty, UniformError> {
    for (const auto& field : SceneLightUniformFields()) {
        const auto count = m_config.Count(field.type);
        if (count == u32()) continue;
        auto bound = Bind(sink, field.output, field.name, UniformValueShape::Float(count * u32(4)));
        if (bound.is_err()) return bound;
    }
    if (m_config.spot_cookie_light.is_some())
        return Bind(sink,
                    SceneLightUniformOutput::SpotCookieProjection,
                    kSpotCookieProjection,
                    UniformValueShape::Float(u32(12)));
    return Ok(empty {});
}

auto SceneLightUniformSource::Version(ref<dyn<UniformUpdateContext>> context) const -> u64 {
    return context->Frame()->revision;
}

auto SceneLightUniformSource::Evaluate(ref<dyn<UniformUpdateContext>> context,
                                       mut_ref<dyn<UniformValueSink>> sink) const
    -> Result<empty, UniformError> {
    m_shadows->PrepareLights(*m_scene, context->Frame()->revision);
    using O = SceneLightUniformOutput;
    array<Vec<float>, 13> values;
    array<float, 12>      cookie_projection {};
    for (const auto& field : SceneLightUniformFields()) {
        auto index = usize(static_cast<rstd::uint32_t>(field.output));
        values[index].resize(rstd::as_cast<usize>(m_config.Count(field.type)) * usize(4), 0.0f);
    }
    array<usize, 4> counts {};
    auto            write = [&](O output, usize index, const Vector3f& vector, float fourth) {
        auto&      array  = values[usize(static_cast<rstd::uint32_t>(output))];
        const auto offset = index * usize(4);
        for (usize component {}; component < usize(3); ++component)
            array[offset + component] = vector[component.to_primitive()];
        array[offset + usize(3)] = fourth;
    };
    for (const auto& owned : m_scene->Lights()) {
        const auto& light = *owned;
        if (! LightVisible(light) || ! m_shadows->LightInView(light)) continue;
        auto& index = counts[usize(static_cast<rstd::uint8_t>(light.type()))];
        if (index >= rstd::as_cast<usize>(m_config.Count(light.type()))) continue;
        auto& node = *light.node();
        node.UpdateTrans();
        const auto     transform = node.ModelTrans().cast<float>().eval();
        const Vector3f origin    = transform.block<3, 1>(0, 3);
        const auto&    desc      = light.desc();
        const auto     shadow    = m_shadows->ActiveBinding(node.ID());
        const Vector3f color =
            node.IsColorOverridden() ? Vector3f(node.Color() * light.intensity()) : light.color();
        switch (light.type()) {
        case SceneLightType::Point: {
            write(O::PointColor, index, color, light.radius());
            write(O::PointOrigin, index, origin, light.exponent());
            const auto projection =
                shadow ? BuildPointProjection(light, *m_shadows) : PointProjection {};
            const auto slot = shadow && projection.matrix(3, 2) != 0.0
                                  ? static_cast<float>((*shadow)->first_tile.to_primitive())
                                  : -1.0f;
            write(O::PointShadow,
                  index,
                  Vector3f(desc.cast_shadow ? 1.0f : 0.0f,
                           slot,
                           static_cast<float>(projection.matrix(0, 0))),
                  static_cast<float>(projection.matrix(1, 1)));
            break;
        }
        case SceneLightType::Spot: {
            const bool projected =
                m_config.spot_cookie_light.is_some() && node.ID() == *m_config.spot_cookie_light;
            write(O::SpotColor, index, color, light.radius());
            write(O::SpotOrigin, index, origin, desc.outer_cone_cos);
            write(O::SpotDirection, index, transform.block<3, 1>(0, 0), desc.inner_cone_cos);
            write(
                O::SpotParams,
                index,
                Vector3f(light.exponent(),
                         desc.cast_shadow ? 1.0f : 0.0f,
                         shadow ? static_cast<float>((*shadow)->first_tile.to_primitive()) : -1.0f),
                projected ? 1.0f : 0.0f);
            if (projected) {
                const Matrix4f matrix = SpotLightViewProjection(light).cast<float>();
                for (usize component {}; component < usize(4); ++component) {
                    const auto column                       = component.to_primitive();
                    cookie_projection[component]            = matrix(0, column);
                    cookie_projection[usize(4) + component] = matrix(1, column);
                    cookie_projection[usize(8) + component] = matrix(3, column);
                }
            }
            break;
        }
        case SceneLightType::Tube: {
            const Vector3f endpoint = transform.block<3, 3>(0, 0) * light.controlPoint() + origin;
            write(O::TubeColor, index, color, light.radius());
            write(O::TubeOriginA, index, origin, light.exponent());
            write(O::TubeOriginB, index, endpoint, 0.0f);
            break;
        }
        case SceneLightType::Directional:
            write(O::DirectionalColor, index, color, 1.0f);
            // LightingV1 consumes the full basis vector, including attachment scale.
            write(O::DirectionalDirection, index, -transform.block<3, 1>(0, 0), 0.0f);
            write(
                O::DirectionalShadow,
                index,
                Vector3f(desc.cast_shadow ? 1.0f : 0.0f,
                         shadow ? static_cast<float>((*shadow)->first_tile.to_primitive()) : -1.0f,
                         0.0f),
                0.0f);
            break;
        }
        ++index;
    }
    // Legacy PBR shaders divide by the direction length even for black lights.
    for (auto index = counts[usize(static_cast<rstd::uint8_t>(SceneLightType::Directional))];
         index < rstd::as_cast<usize>(m_config.directional);
         ++index) {
        write(O::DirectionalDirection, index, Vector3f::UnitY(), 0.0f);
    }
    UniformWriter writer(sink);
    for (const auto& field : SceneLightUniformFields()) {
        const auto& data = values[usize(static_cast<rstd::uint32_t>(field.output))];
        if (! data.is_empty()) writer.Write(field.output, data.as_slice());
    }
    if (m_config.spot_cookie_light.is_some())
        writer.Write(O::SpotCookieProjection, cookie_projection.as_slice());
    return writer.Finish();
}

namespace
{
struct SpotProjection {
    Matrix4d view_projection { Matrix4d::Identity() };
    Vector4f shadow_params { Vector4f::Zero() };
};

auto BuildSpotProjection(const SceneLight& light) -> SpotProjection {
    // Shadow depth is reverse-Z, independent of the scene camera's clip range.
    auto* node = light.node();
    if (! node || ! f32(light.radius()).is_finite() || light.radius() <= 0.05f ||
        ! f32(light.desc().outer_cone_cos).is_finite())
        return {};
    node->UpdateTrans();
    const auto& transform = node->ModelTrans();
    if (! transform.allFinite() || transform.block<3, 1>(0, 0).squaredNorm() <= 1e-12 ||
        transform.block<3, 1>(0, 1).squaredNorm() <= 1e-12 ||
        transform.block<3, 1>(0, 2).squaredNorm() <= 1e-12)
        return {};
    Matrix4d view          = Matrix4d::Identity();
    view.block<1, 3>(0, 0) = transform.block<3, 1>(0, 2).normalized().transpose();
    view.block<1, 3>(1, 0) = transform.block<3, 1>(0, 1).normalized().transpose();
    view.block<1, 3>(2, 0) = -transform.block<3, 1>(0, 0).normalized().transpose();
    view.block<3, 1>(0, 3) = -view.block<3, 3>(0, 0) * transform.block<3, 1>(0, 3);
    const auto cosine =
        rstd::cmp::min(rstd::cmp::max(light.desc().outer_cone_cos, 0.001f), 0.999999f);
    const double fov = f64(static_cast<double>(cosine)).acos().to_primitive() * 2.0;
    const Matrix4d projection = Perspective(fov, 1.0, light.radius(), 0.05);
    // Normalize spot penumbra to a 60-degree field of view.
    const double penumbra =
        light.desc().penumbra * projection(0, 0) / f64(3.0).sqrt().to_primitive();
    return {
        projection * view,
        Vector4d(penumbra, projection(2, 2), projection(2, 3), projection(3, 2)).cast<float>()
    };
}
} // namespace

auto SpotLightViewProjection(const SceneLight& light) -> Matrix4d {
    return BuildSpotProjection(light).view_projection;
}

auto ShadowUniformSource::Describe(mut_ref<dyn<UniformBindingSink>> sink) const
    -> Result<empty, UniformError> {
    if (m_caster)
        return Bind(sink,
                    ShadowUniformOutput::ViewIndices,
                    "g_ShadowViewIndices"_str,
                    UniformValueShape::Float(u32(8)));
    if (m_batch) {
        auto bound = Bind(sink,
                          ShadowUniformOutput::BatchIndex,
                          "g_ShadowBatch"_str,
                          UniformValueShape::Float(u32(1)));
        if (bound.is_err()) return bound;
        return Bind(sink,
                    ShadowUniformOutput::ViewProjectionMatrices,
                    "g_ShadowCasterMatrices"_str,
                    UniformValueShape::MatrixArray(u32(4), u32(4), usize(6), usize(6)));
    }
    return BindGlobalProducer(sink, GlobalUniformProducer::Shadow);
}

auto ShadowUniformSource::Version(ref<dyn<UniformUpdateContext>> context) const -> u64 {
    return context->Frame()->revision;
}

auto ShadowUniformSource::Evaluate(ref<dyn<UniformUpdateContext>> context,
                                   mut_ref<dyn<UniformValueSink>> sink) const
    -> Result<empty, UniformError> {
    using Output = ShadowUniformOutput;
    UniformWriter writer(sink);
    auto&         frame = *m_frame;
    // Caster draws and receivers share the same light transforms for this frame.
    if (! frame.revision || *frame.revision != context->Frame()->revision) {
        frame = Frame {};
        m_shadows->PrepareLights(*m_scene, context->Frame()->revision);
        Update(frame);
        frame.revision = Some(u64(context->Frame()->revision));
    }
    if (m_caster) {
        if (m_caster->revision != frame.revision) {
            SelectViews(frame, *m_caster);
            m_caster->revision = frame.revision;
        }
        writer.Write(Output::ViewIndices, m_caster->indices);
        return writer.Finish();
    }
    if (m_batch)
        writer.Write(Output::BatchIndex,
                     array<float, 1> { static_cast<float>(m_batch->to_primitive()) });
    const auto& values   = m_batch ? frame.batches[*m_batch] : frame.matrices;
    auto        matrices = UniformValue::fromMatrixArray(
        values.data(), u32(4), u32(4), usize(6), UniformMatrixStorage::ColumnMajor);
    writer.Write(ToUniformOutput(Output::ViewProjectionMatrices), matrices);
    if (! m_batch) {
        writer.Write(Output::AtlasTransforms, frame.transforms);
        writer.Write(Output::ShadowParams, frame.params);
    }
    return writer.Finish();
}

void ShadowUniformSource::Frustum::Set(const float* matrix) {
    const Matrix4f vp(matrix);
    active = ! vp.isZero(0.0f);
    if (! active) return;
    for (usize i {}; i < usize(6); ++i) {
        const float sign   = (i % usize(2)) == usize() ? 1.0f : -1.0f;
        auto&       plane  = planes[i];
        plane              = (vp.row(3) + sign * vp.row(i.to_primitive() / 2)).transpose();
        const float length = plane.head<3>().norm();
        if (length > 0.0f)
            plane /= length;
        else
            plane.setZero();
    }
}

bool ShadowUniformSource::Frustum::Intersects(const Vector3f& center, float radius) const {
    for (const auto& plane : planes)
        if (plane.head<3>().dot(center) + plane.w() < -radius) return false;
    return true;
}

void ShadowUniformSource::SelectViews(const Frame& frame, const Caster& caster) const {
    auto&       node    = *caster.node;
    const auto& bounds  = caster.bounds;
    auto&       counts  = node.shadow.instance_counts;
    const auto  batches = m_shadows->Batches();
    counts.resize(batches.len(), u32());
    Vector3f center = Vector3f::Zero();
    float    radius = 0;
    if (bounds) {
        node.UpdateTrans();
        const auto& model = node.ModelTrans();
        center = (model * bounds->center.cast<double>().homogeneous()).head<3>().cast<float>();
        radius = static_cast<float>(
            (model.block<3, 3>(0, 0) * bounds->half_extent.cast<double>()).norm());
    }
    // Three bits per visible view keep all six indices exact in a float.
    for (usize batch {}; batch < batches.len(); ++batch) {
        rstd::uint32_t packed {}, count {};
        const auto&    views = frame.frusta[batch];
        for (usize view {}; view < ShadowAtlasLayout::kMaxViewsPerBatch; ++view) {
            if (! views[view].active || (bounds && ! views[view].Intersects(center, radius)))
                continue;
            packed |= static_cast<rstd::uint32_t>(view.to_primitive()) << (count * 3);
            ++count;
        }
        counts[batch]         = u32(count);
        caster.indices[batch] = static_cast<float>(packed);
    }
}

void ShadowUniformSource::Update(Frame& frame) const {
    const auto      camera_transform = m_camera->RenderTransforms();
    Eigen::Vector3d forward          = camera_transform.center - camera_transform.eye;
    const bool      valid_camera     = forward.allFinite() && forward.squaredNorm() > 1e-12;
    if (valid_camera) forward.normalize();

    auto& matrix_values = frame.matrices;
    auto& shadow_params = frame.params;
    for (usize tile {}; tile < m_shadows->TileCount(); ++tile) {
        const auto transform = m_shadows->Transform(tile);
        for (usize component {}; component < usize(4); ++component)
            frame.transforms[tile * usize(4) + component] = transform[component];
    }
    for (const auto& candidate : m_scene->Lights()) {
        const auto* light      = candidate.as_ptr().as_raw_ptr();
        auto*       light_node = light->node();
        if (! light_node) continue;
        const auto binding = m_shadows->ActiveBinding(light_node->ID());
        if (! binding || ! LightVisible(*light)) continue;
        if (light->type() == SceneLightType::Point) {
            const auto projection = BuildPointProjection(*light, *m_shadows);
            if (projection.matrix(3, 2) == 0.0) continue;
            light_node->UpdateTrans();
            const Vector3d origin = light_node->ModelTrans().block<3, 1>(0, 3);
            if (! origin.allFinite()) continue;
            WritePointMatrices(projection.matrix, origin, frame.batches[(*binding)->batch]);
            const auto offset                = (*binding)->first_tile * usize(4);
            shadow_params[offset]            = projection.penumbra;
            shadow_params[offset + usize(1)] = static_cast<float>(projection.matrix(2, 2));
            shadow_params[offset + usize(2)] = static_cast<float>(projection.matrix(2, 3));
            shadow_params[offset + usize(3)] = static_cast<float>(projection.matrix(3, 2));
            continue;
        }
        if (light->type() == SceneLightType::Spot) {
            const auto     projection = BuildSpotProjection(*light);
            const Matrix4f matrix     = projection.view_projection.cast<float>();
            const auto     offset     = (*binding)->first_tile * usize(4);
            for (usize i {}; i < usize(4); ++i)
                shadow_params[offset + i] = projection.shadow_params[i.to_primitive()];
            for (usize value {}; value < usize(16); ++value)
                matrix_values[(*binding)->first_tile * usize(16) + value] =
                    matrix.data()[value.to_primitive()];
            continue;
        }
        light_node->UpdateTrans();
        if (! valid_camera) continue;
        const Matrix3d  light_frame = light_node->ModelTrans().block<3, 3>(0, 0);
        Eigen::Vector3d view_x      = light_frame.col(2);
        Eigen::Vector3d view_y      = light_frame.col(1);
        Eigen::Vector3d view_z      = light_frame.col(0);
        if (! view_x.allFinite() || ! view_y.allFinite() || ! view_z.allFinite() ||
            view_x.squaredNorm() <= 1e-12 || view_y.squaredNorm() <= 1e-12 ||
            view_z.squaredNorm() <= 1e-12) {
            continue;
        }
        view_x.normalize();
        view_y.normalize();
        view_z.normalize();

        // Keep texel phase in the light rig's space, independent of the light's local position.
        Vector3d grid_origin = Vector3d::Zero();
        if (const auto* parent = light_node->Parent()) {
            grid_origin = parent->ModelTrans().block<3, 1>(0, 3);
        }
        const auto snap_offset = [grid_origin](const Vector3d& axis,
                                               const Vector3d& center,
                                               double          texel_size) {
            const auto texels = f64(axis.dot(grid_origin - center) / texel_size);
            return texels.is_finite() ? (texels.round() - texels).to_primitive() * texel_size : 0.0;
        };
        const double camera_far =
            rstd::cmp::max(0.001, f64(m_camera->FarClip()).abs().to_primitive());
        const double shared_depth = static_cast<double>(light->desc().cascade_distances[1]) * 4.0;
        for (usize cascade {}; cascade < usize(3); ++cascade) {
            const float     authored = light->desc().cascade_distances[cascade.to_primitive()];
            const double    distance = authored > 0.0f ? static_cast<double>(authored) : camera_far;
            const Vector3d  lateral_center = camera_transform.eye + forward * (distance * 0.5);
            const Vector3d  depth_center   = camera_transform.eye + forward * (distance * 0.25);
            const double    texel_size     = distance / m_shadows->TileExtent().to_primitive();
            Eigen::Matrix4d view       = Eigen::Matrix4d::Identity();
            view.block<1, 3>(0, 0)     = view_x.transpose();
            view.block<1, 3>(1, 0)     = view_y.transpose();
            view.block<1, 3>(2, 0)     = view_z.transpose();
            view(0, 3) =
                -view_x.dot(lateral_center) + snap_offset(view_x, lateral_center, texel_size);
            view(1, 3) =
                -view_y.dot(lateral_center) + snap_offset(view_y, lateral_center, texel_size);
            view(2, 3) = -view_z.dot(depth_center);

            const double half_extent = distance * 0.5;
            // WE shares the middle cascade's depth range with the near cascade.
            const double depth_span =
                shared_depth > 0.0
                    ? (cascade < usize(2) ? shared_depth
                                          : rstd::cmp::max(shared_depth, distance * 1.5))
                    : rstd::cmp::max(80.0, distance * 1.5);
            const auto offset                = ((*binding)->first_tile + cascade) * usize(4);
            shadow_params[offset]            = light->desc().penumbra;
            shadow_params[offset + usize(1)] = static_cast<float>(depth_span / distance);
            const Eigen::Matrix4f matrix = (Eigen::Ortho(-half_extent,
                                                         half_extent,
                                                         -half_extent,
                                                         half_extent,
                                                         -depth_span * 0.5,
                                                         depth_span * 0.5) *
                                            view)
                                               .cast<float>();
            for (usize value {}; value < usize(16); ++value) {
                matrix_values[((*binding)->first_tile + cascade) * usize(16) + value] =
                    matrix.data()[value.to_primitive()];
            }
        }
    }

    const auto batches = m_shadows->Batches();
    for (usize index {}; index < batches.len(); ++index) {
        const auto& batch = batches[index];
        if (! batch.point)
            for (usize i {}; i < batch.tile_count * usize(16); ++i)
                frame.batches[index][i] = matrix_values[batch.first_tile * usize(16) + i];
        const auto count = batch.point ? ShadowAtlasLayout::kMaxViewsPerBatch : batch.tile_count;
        for (usize view {}; view < count; ++view)
            frame.frusta[index][view].Set(frame.batches[index].data() + view.to_primitive() * 16);
    }
}

auto TextureUniformSource::Describe(mut_ref<dyn<UniformBindingSink>> sink) const
    -> Result<empty, UniformError> {
    auto reduction = Bind(sink,
                          TextureUniformOutput::ReductionScale,
                          "g_TextureReductionScale"_str,
                          UniformValueShape::Float(u32(1)));
    if (reduction.is_err()) return reduction;
    for (usize index {}; index < WE_GLTEX_NAMES.len(); ++index) {
        auto resolution = Bind(sink,
                               TextureResolutionOutput(index.to_primitive()),
                               WE_GLTEX_RESOLUTION_NAMES[index],
                               UniformValueShape::Float(u32(4)));
        if (resolution.is_err()) return resolution;
        auto mipmap = Bind(sink,
                           TextureMipmapOutput(index.to_primitive()),
                           WE_GLTEX_MIPMAPINFO_NAMES[index],
                           UniformValueShape::Float(u32(1)));
        if (mipmap.is_err()) return mipmap;
        auto rotation = Bind(sink,
                             TextureRotationOutput(index.to_primitive()),
                             WE_GLTEX_ROTATION_NAMES[index],
                             UniformValueShape::Float(u32(4)));
        if (rotation.is_err()) return rotation;
        auto translation = Bind(sink,
                                TextureTranslationOutput(index.to_primitive()),
                                WE_GLTEX_TRANSLATION_NAMES[index],
                                UniformValueShape::Float(u32(2)));
        if (translation.is_err()) return translation;
        auto texel = Bind(sink,
                          TextureTexelOutput(index.to_primitive()),
                          WE_GLTEX_TEXEL_NAMES[index],
                          UniformValueShape::Float(u32(4)));
        if (texel.is_err()) return texel;
    }
    return Ok(empty {});
}

auto TextureUniformSource::Version(ref<dyn<UniformUpdateContext>> context) const -> u64 {
    return context->Frame()->revision;
}

auto TextureUniformSource::Evaluate(ref<dyn<UniformUpdateContext>> context,
                                    mut_ref<dyn<UniformValueSink>> sink) const
    -> Result<empty, UniformError> {
    UniformWriter writer(sink);
    // Authored pixel offsets use unreduced texture coordinates; no global reduction is applied.
    writer.Write(TextureUniformOutput::ReductionScale, 1.0f);
    auto resources = context->Resources();
    for (usize index {}; index < WE_GLTEX_NAMES.len(); ++index) {
        auto texture = resources->Texture(index);
        if (texture.is_none()) continue;
        if (texture->has_extent) {
            writer.Write(TextureResolutionOutput(index.to_primitive()),
                         array<float, 4> { texture->source_extent[usize(0)],
                                           texture->source_extent[usize(1)],
                                           texture->sample_extent[usize(0)],
                                           texture->sample_extent[usize(1)] });
            const auto width  = texture->sample_extent[usize(0)];
            const auto height = texture->sample_extent[usize(1)];
            writer.Write(TextureTexelOutput(index.to_primitive()),
                         array<float, 4> { width > 0.0f ? 1.0f / width : 0.0f,
                                           height > 0.0f ? 1.0f / height : 0.0f,
                                           width,
                                           height });
        }
        if (texture->has_mipmap) {
            writer.Write(TextureMipmapOutput(index.to_primitive()), texture->mipmap_level);
        }
        writer.Write(TextureRotationOutput(index.to_primitive()), texture->rotation);
        writer.Write(TextureTranslationOutput(index.to_primitive()), texture->translation);
    }
    return writer.Finish();
}

auto ParticleTrailUniformSource::Describe(mut_ref<dyn<UniformBindingSink>> sink) const
    -> Result<empty, UniformError> {
    return Bind(sink,
                ParticleTrailUniformOutput::RenderVar0,
                G_RENDERVAR0,
                UniformValueShape::Float(u32(4)));
}

auto ParticleTrailUniformSource::Version(ref<dyn<UniformUpdateContext>> context) const -> u64 {
    return context->Frame()->revision;
}

auto ParticleTrailUniformSource::Evaluate(ref<dyn<UniformUpdateContext>>,
                                          mut_ref<dyn<UniformValueSink>> sink) const
    -> Result<empty, UniformError> {
    UniformWriter writer(sink);
    writer.Write(ParticleTrailUniformOutput::RenderVar0, m_state->render_var);
    return writer.Finish();
}

auto PuppetUniformSource::Describe(mut_ref<dyn<UniformBindingSink>> sink) const
    -> Result<empty, UniformError> {
    auto bones = Bind(sink,
                      PuppetUniformOutput::Bones,
                      G_BONES,
                      UniformValueShape::MatrixArray(u32(4), u32(4), usize(1), usize(256)));
    if (bones.is_err()) return Err(rstd::move(bones).unwrap_err_unchecked());
    return Bind(sink,
                PuppetUniformOutput::BlendMap,
                G_BLENDMAP,
                UniformValueShape::FloatRange(u32(4), u32(1024)));
}

auto PuppetUniformSource::Version(ref<dyn<UniformUpdateContext>> context) const -> u64 {
    return context->Frame()->revision;
}

auto PuppetUniformSource::Evaluate(ref<dyn<UniformUpdateContext>> context,
                                   mut_ref<dyn<UniformValueSink>> sink) const
    -> Result<empty, UniformError> {
    UniformWriter writer(sink);
    const double  time = context->Frame()->elapsed.to_primitive();
    if (writer.Wants(PuppetUniformOutput::Bones)) {
        auto matrices = m_layer->genFrame(time);
        if (! matrices.is_empty()) {
            auto value = UniformValue::fromMatrixArray(matrices[usize()].data(),
                                                       u32(4),
                                                       u32(4),
                                                       matrices.len(),
                                                       UniformMatrixStorage::ColumnMajor);
            writer.Write(PuppetUniformOutput::Bones, value);
        }
    }
    if (writer.Wants(PuppetUniformOutput::BlendMap)) {
        auto blend_map = m_layer->TextureChannelBlendMap(time);
        if (! blend_map.is_empty())
            writer.Write(PuppetUniformOutput::BlendMap, UniformValue::fromZeroExtended(blend_map));
    }
    return writer.Finish();
}

} // namespace owe
