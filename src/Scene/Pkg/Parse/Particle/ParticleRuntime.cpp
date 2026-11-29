module;

#include <rstd/macro.hpp>

module wescene.pkg.parse;

import eigen;
import rstd;
import rstd.log;
import wescene.core;
import wescene.particle;
import wescene.particle.program;
import wescene.scene;
import wescene.utils;

using namespace rstd::prelude;
using rstd::slice_::copy_from_slice;
using rstd::slice_::sort_unstable_by;
using namespace rstd::literals;
using namespace owe;
using rstd::sync::Arc;

namespace
{

auto ControlpointRotation(const Eigen::Vector3f& angles) -> Eigen::Matrix3d {
    return (Eigen::AngleAxisd(static_cast<double>(angles.z()), Eigen::Vector3d::UnitZ()) *
            Eigen::AngleAxisd(static_cast<double>(angles.y()), Eigen::Vector3d::UnitY()) *
            Eigen::AngleAxisd(static_cast<double>(angles.x()), Eigen::Vector3d::UnitX()))
        .toRotationMatrix();
}

template<typename Attribute, typename... Args>
auto RegisterAttribute(particle::ParticleSchemaBuilder& builder, ref<str> name, ref<str> owner,
                       Args&&... args) -> particle::ParticleAttributeKey<Attribute> {
    auto result = builder.Register<Attribute>(name, owner, rstd::forward<Args>(args)...);
    if (result.is_err()) rstd::panic { "failed to register particle attribute" };
    return result.unwrap();
}

class LifecycleProgram {
public:
    explicit LifecycleProgram(ParticleAttributes attributes): m_attributes(attributes) {}

    void Compile(particle::ParticleViewCompiler& compiler) {
        m_age      = compiler.Write(m_attributes.age);
        m_lifetime = compiler.Write(m_attributes.lifetime);
    }

    void Update(particle::ParticleLifecycleContext& context) {
        using Float4           = rstd::simd::Simd<f32, 4>;
        auto         ages      = context.view.Write(m_age);
        auto         lifetimes = context.view.Write(m_lifetime);
        auto*        age       = ages.as_raw_ptr();
        auto*        lifetime  = lifetimes.as_raw_ptr();
        const auto   len       = ages.len().to_primitive();
        const auto   delta     = rstd::as_cast<float>(context.delta);
        const auto   step      = Float4::splat(f32(delta));
        const Float4 zero;
        auto         expire = [&](size_t index) {
            lifetime[index] = 0.0f;
            context.Kill(particle::ParticleSlot { .index = usize(index) });
        };
        size_t index = 0;
        for (; len - index >= 4; index += 4) {
            Float4 limit;
            Float4 next;
            [[unsafe]] {
                limit = Float4::load_unaligned(reinterpret_cast<const f32*>(lifetime + index));
                auto* start = reinterpret_cast<f32*>(age + index);
                next        = Float4::load_unaligned(start) + step;
                next.store_unaligned(start);
            }
            auto expired = next.simd_gt(limit) & limit.simd_ne(zero);
            if (expired.any()) {
                for (usize lane {}; lane < Float4::LANES; ++lane) {
                    if (expired[lane]) expire(index + lane.to_primitive());
                }
            }
        }
        for (; index < len; ++index) {
            age[index] += delta;
            if (lifetime[index] != 0.0f && age[index] > lifetime[index]) expire(index);
        }
    }

private:
    ParticleAttributes                                        m_attributes;
    particle::ParticleWriteIndex<particle::AgeAttribute>      m_age;
    particle::ParticleWriteIndex<particle::LifetimeAttribute> m_lifetime;
};

class ResetAppearanceProgram {
public:
    explicit ResetAppearanceProgram(const ParticleAttributes& attributes)
        : m_attributes(attributes) {}

    void Compile(particle::ParticleViewCompiler& compiler) {
        m_size         = compiler.Write(m_attributes.size);
        m_initial_size = compiler.Read(m_attributes.initial_size);
        if (m_attributes.alpha.id != m_attributes.initial_alpha.id) {
            m_alpha         = compiler.Write(m_attributes.alpha);
            m_initial_alpha = Some(compiler.Read(m_attributes.initial_alpha));
        }
        if (m_attributes.color.id != m_attributes.initial_color.id) {
            m_color         = compiler.Write(m_attributes.color);
            m_initial_color = Some(compiler.Read(m_attributes.initial_color));
        }
    }

    void Update(particle::ParticleUpdateContext& context) {
        auto view = context.view;
        copy_from_slice(view.Write(m_size), view.Read(m_initial_size));
        if (m_initial_alpha) copy_from_slice(view.Write(m_alpha), view.Read(*m_initial_alpha));
        if (m_initial_color) {
            auto  colors         = view.Write(m_color);
            auto  initial_colors = view.Read(*m_initial_color);
            auto* source         = initial_colors.as_raw_ptr();
            auto* target         = colors.as_raw_ptr();
            for (size_t index = 0, len = colors.len().to_primitive(); index < len; ++index)
                target[index] = source[index];
        }
    }

private:
    const ParticleAttributes&                                     m_attributes;
    particle::ParticleWriteIndex<particle::SizeAttribute>         m_size;
    particle::ParticleReadIndex<particle::InitialSizeAttribute>   m_initial_size;
    particle::ParticleWriteIndex<particle::AlphaAttribute>        m_alpha;
    Option<particle::ParticleReadIndex<particle::AlphaAttribute>> m_initial_alpha;
    particle::ParticleWriteIndex<particle::ColorAttribute>        m_color;
    Option<particle::ParticleReadIndex<particle::ColorAttribute>> m_initial_color;
};

class ChildEventProgram {
public:
    explicit ChildEventProgram(ParticleSubSystem& subsystem): m_subsystem(&subsystem) {}

    void Compile(particle::ParticleViewCompiler& compiler) {
        m_subsystem->CompileRuntimeView(compiler);
    }
    void Process(particle::ParticleEventContext& context) {
        m_subsystem->ProcessChildEvents(context);
    }

private:
    ParticleSubSystem* m_subsystem;
};

class TrailUpdateProgram {
public:
    TrailUpdateProgram(ParticleAttributes                                    attributes,
                       particle::ParticleAttributeKey<TrailHistoryAttribute> trail)
        : m_attributes(attributes), m_trail(trail) {}

    void Compile(particle::ParticleViewCompiler& compiler) {
        compiler.ReadBase(m_attributes.position);
        m_trail_object = compiler.WriteObject(m_trail);
    }

    void Update(particle::ParticleUpdateContext& context) {
        auto frame = ParticleFrameFrom(context.frame);
        if (frame->warming_up) return;
        auto positions = context.view.Positions();
        auto trail     = context.view.WriteObject(m_trail_object);

        for (auto slot : context.ActiveSlots()) {
            if (trail->State(slot).sample_count == usize()) {
                trail->Initialize(slot, positions[slot.index]);
            } else if (frame->sample_trail) {
                trail->Push(slot, positions[slot.index]);
            }
        }
    }

private:
    ParticleAttributes                                        m_attributes;
    particle::ParticleAttributeKey<TrailHistoryAttribute>     m_trail;
    particle::ParticleWriteObjectIndex<TrailHistoryAttribute> m_trail_object;
};

} // namespace

auto ParticleAttributes::Register(particle::ParticleSchemaBuilder& builder) -> ParticleAttributes {
    const Eigen::Vector3f zero = Eigen::Vector3f::Zero();
    const Eigen::Vector3f one  = Eigen::Vector3f::Ones();
    auto color = RegisterAttribute<particle::ColorAttribute>(builder, "color"_str, "we"_str, one);
    auto alpha = RegisterAttribute<particle::AlphaAttribute>(builder, "alpha"_str, "we"_str, 1.0f);
    return {
        .position = builder.PositionKey(),
        .velocity =
            RegisterAttribute<particle::VelocityAttribute>(builder, "velocity"_str, "we"_str, zero),
        .acceleration = RegisterAttribute<particle::AccelerationAttribute>(
            builder, "acceleration"_str, "we"_str, zero),
        .rotation =
            RegisterAttribute<particle::RotationAttribute>(builder, "rotation"_str, "we"_str, zero),
        .angular_velocity = RegisterAttribute<particle::AngularVelocityAttribute>(
            builder, "angular_velocity"_str, "we"_str, zero),
        .angular_acceleration = RegisterAttribute<particle::AngularAccelerationAttribute>(
            builder, "angular_acceleration"_str, "we"_str, zero),
        .color = color,
        .alpha = alpha,
        .size  = RegisterAttribute<particle::SizeAttribute>(builder, "size"_str, "we"_str, 20.0f),
        .age   = RegisterAttribute<particle::AgeAttribute>(builder, "age"_str, "we"_str, 0.0f),
        .lifetime =
            RegisterAttribute<particle::LifetimeAttribute>(builder, "lifetime"_str, "we"_str, 0.0f),
        .random =
            RegisterAttribute<particle::RandomAttribute>(builder, "random"_str, "we"_str, 0.0f),
        .initial_color = color,
        .initial_alpha = alpha,
        .initial_size  = RegisterAttribute<particle::InitialSizeAttribute>(
            builder, "initial_size"_str, "we"_str, 20.0f),
    };
}

TrailHistoryAttribute::TrailHistoryAttribute(particle::ParticleAttributeDescriptor descriptor,
                                             usize                                 sample_capacity)
    : m_descriptor(rstd::move(descriptor)), m_sample_capacity(sample_capacity) {}

auto TrailHistoryAttribute::Descriptor() const -> ref<particle::ParticleAttributeDescriptor> {
    return ref<particle::ParticleAttributeDescriptor>::from_raw_parts(
        rstd::addressof(m_descriptor));
}

auto TrailHistoryAttribute::ConcreteType() const noexcept -> rstd::any::TypeId {
    return m_descriptor.concrete_type;
}

auto TrailHistoryAttribute::ValueType() const noexcept -> rstd::any::TypeId {
    return m_descriptor.value_type;
}

auto TrailHistoryAttribute::Len() const noexcept -> usize { return m_states.len(); }
auto TrailHistoryAttribute::Capacity() const noexcept -> usize { return m_states.capacity(); }

void TrailHistoryAttribute::Reserve(usize total_slots) {
    if (total_slots <= m_states.capacity()) return;
    if (m_sample_capacity != usize() && total_slots > usize::MAX / m_sample_capacity) {
        rstd::panic { "particle trail capacity overflow" };
    }
    m_states.reserve(total_slots - m_states.len());
    auto total_samples = total_slots * m_sample_capacity;
    if (total_samples > m_positions.capacity()) {
        m_positions.reserve(total_samples - m_positions.len());
    }
}

void TrailHistoryAttribute::AppendDefaults(usize count) {
    for (usize slot {}; slot < count; ++slot) {
        m_states.emplace_back();
        for (usize index {}; index < m_sample_capacity; ++index) {
            m_positions.emplace_back(Eigen::Vector3f::Zero());
        }
    }
}

void TrailHistoryAttribute::ResetSlots(slice<particle::ParticleSlot> slots) {
    for (auto slot : slots) {
        m_states[slot.index] = {};
        auto begin           = slot.index * m_sample_capacity;
        for (usize index {}; index < m_sample_capacity; ++index) {
            m_positions[begin + index] = Eigen::Vector3f::Zero();
        }
    }
}

void TrailHistoryAttribute::Clear() {
    m_states.clear();
    m_positions.clear();
}

auto TrailHistoryAttribute::CloneEmpty() const -> TrailHistoryAttribute {
    return TrailHistoryAttribute(m_descriptor.Clone(), m_sample_capacity);
}

void TrailHistoryAttribute::Push(particle::ParticleSlot slot, const Eigen::Vector3f& position) {
    if (m_sample_capacity == usize()) return;
    auto& state        = m_states[slot.index];
    state.head         = (state.head + usize(1)) % m_sample_capacity;
    state.sample_count = rstd::cmp::min(state.sample_count + usize(1), m_sample_capacity);
    m_positions[slot.index * m_sample_capacity + state.head] = position;
    if (state.len < m_sample_capacity) ++state.len;
}

void TrailHistoryAttribute::Initialize(particle::ParticleSlot slot,
                                       const Eigen::Vector3f& position) {
    if (m_sample_capacity == usize()) return;
    auto& state        = m_states[slot.index];
    state              = {};
    state.len          = m_sample_capacity;
    state.sample_count = usize(1);
    const auto begin   = slot.index * m_sample_capacity;
    for (usize index {}; index < m_sample_capacity; ++index) {
        m_positions[begin + index] = position;
    }
}

auto TrailHistoryAttribute::At(particle::ParticleSlot slot, usize logical_index) const
    -> Eigen::Vector3f {
    const auto state = m_states[slot.index];
    if (logical_index >= state.len) rstd::panic { "particle trail index out of bounds" };
    auto index = (state.head + m_sample_capacity - (state.len - usize(1) - logical_index)) %
                 m_sample_capacity;
    return m_positions[slot.index * m_sample_capacity + index];
}

auto TrailHistoryAttribute::State(particle::ParticleSlot slot) const -> TrailSlotState {
    return m_states[slot.index];
}

auto owe::ParticleFrameFrom(ref<dyn<rstd::any::Any>> frame) -> ref<ParticleFrame> {
    auto value = rstd::any::downcast_ref<ParticleFrame>(frame);
    if (value.is_none()) rstd::panic { "unexpected particle frame context" };
    return *value;
}

void ParticleSpawnPipeline::Compile(particle::ParticleViewCompiler& compiler) {
    if (m_compiled) return;
    compiler.WriteBase(m_attributes.position);
    m_velocity         = compiler.Write(m_attributes.velocity);
    m_rotation         = compiler.Write(m_attributes.rotation);
    m_angular_velocity = compiler.Write(m_attributes.angular_velocity);
    m_color            = compiler.Write(m_attributes.color);
    m_alpha            = compiler.Write(m_attributes.alpha);
    m_size             = compiler.Write(m_attributes.size);
    m_age              = compiler.Write(m_attributes.age);
    m_lifetime         = compiler.Write(m_attributes.lifetime);
    m_random           = compiler.Write(m_attributes.random);
    if (m_attributes.color.id != m_attributes.initial_color.id)
        m_initial_color = Some(compiler.Write(m_attributes.initial_color));
    if (m_attributes.alpha.id != m_attributes.initial_alpha.id)
        m_initial_alpha = Some(compiler.Write(m_attributes.initial_alpha));
    m_initial_size = compiler.Write(m_attributes.initial_size);
    m_compiled     = true;
}

auto ParticleSpawnPipeline::Bind(particle::ParticleWriteView view) -> ParticleSpawnColumns {
    if (! m_compiled) rstd::panic { "particle spawn pipeline is not compiled" };
    return {
        .states             = view.States(),
        .positions          = view.PositionsMut(),
        .velocities         = view.Write(m_velocity),
        .rotations          = view.Write(m_rotation),
        .angular_velocities = view.Write(m_angular_velocity),
        .colors             = view.Write(m_color),
        .alphas             = view.Write(m_alpha),
        .sizes              = view.Write(m_size),
        .ages               = view.Write(m_age),
        .lifetimes          = view.Write(m_lifetime),
        .randoms            = view.Write(m_random),
        .base_colors        = m_initial_color.map([&](auto index) {
            return view.Write(index);
        }),
        .base_alphas = m_initial_alpha.map([&](auto index) {
            return view.Write(index);
        }),
        .base_sizes = view.Write(m_initial_size),
    };
}

void ParticleSpawnPipeline::Initialize(ParticleSpawnColumns&          columns,
                                       particle::ParticleSpawnRequest request,
                                       ref<dyn<rstd::any::Any>>       frame) {
    const auto index         = request.slot.index;
    columns.randoms[index]   = Random::get(0.0f, 1.0f);
    columns.ages[index]      = 0.0f;
    columns.lifetimes[index] = 1.0f;
    for (auto& instruction : m_instructions) instruction.Initialize(columns, request, frame);
    if (columns.lifetimes[index] == 0.0f) {
        // Zero is reserved for available slots.
        columns.lifetimes[index] = f32::MIN_POSITIVE.to_primitive();
    }
    if (columns.base_colors) (*columns.base_colors)[index] = columns.colors[index];
    if (columns.base_alphas) (*columns.base_alphas)[index] = columns.alphas[index];
    columns.base_sizes[index] = columns.sizes[index];
    if (! m_world_space) return;
    auto            wp_frame = ParticleFrameFrom(frame);
    Eigen::Vector3f local_position =
        columns.positions[index] +
        wp_frame->subsystem->InstanceState(wp_frame->instance_index).bounded.position;
    Eigen::Vector4d world_position =
        wp_frame->world_from_spawn_space *
        Eigen::Vector4d(local_position.x(), local_position.y(), local_position.z(), 1.0);
    columns.positions.Set(index, world_position.head<3>().cast<float>());
    columns.velocities.Set(index,
                           (wp_frame->world_from_spawn_space.block<3, 3>(0, 0) *
                            columns.velocities[index].cast<double>())
                               .cast<float>());
}

ParticleSubSystem::ParticleSubSystem(Scene& scene, Arc<SceneMesh> mesh, u32 max_count, f64 rate,
                                     u32 max_instance_count, f64 probability, SpawnType spawn_type,
                                     ParticleAnimationSpec animation_spec,
                                     ParticleFollowAnchor follow_anchor, u32 trail_length,
                                     f64 trail_duration, f64 start_time, bool world_space,
                                     Option<Arc<ParticleTrailUniformState>> trail_uniform_state)
    : m_scene(scene),
      m_mesh(rstd::move(mesh)),
      m_attributes(ParticleAttributes::Register(m_schema_builder)),
      m_spawn_pipeline(m_attributes),
      m_animation_spec(animation_spec),
      m_follow_anchor(follow_anchor),
      m_max_count(max_count),
      m_rate(rate),
      m_start_time(start_time),
      m_world_space(world_space),
      m_max_instance_count(EffectiveInstanceCapacity(max_instance_count, spawn_type)),
      m_probability(probability),
      m_spawn_type(spawn_type),
      m_trail_length(trail_length),
      m_trail_sample_interval(trail_length == u32()
                                  ? f64()
                                  : f64(trail_duration.to_primitive() /
                                        static_cast<double>(trail_length.to_primitive()))),
      m_trail_sample_remaining(m_trail_sample_interval),
      m_trail_uniform_state(rstd::move(trail_uniform_state)) {
    m_program.AddUpdate(
        Box<dyn<particle::ParticleUpdateProgram>>::make(ResetAppearanceProgram(m_attributes)));
    if (m_trail_length != u32()) {
        m_trail_key =
            Some(RegisterAttribute<TrailHistoryAttribute>(m_schema_builder,
                                                          "trail_history"_str,
                                                          "we.rope"_str,
                                                          rstd::as_cast<usize>(m_trail_length)));
        // Sample before moving so the current head is not also the newest history point.
        m_program.AddUpdate(Box<dyn<particle::ParticleUpdateProgram>>::make(
            TrailUpdateProgram(m_attributes, *m_trail_key)));
    }
}

ParticleSubSystem::~ParticleSubSystem() = default;

void ParticleSubSystem::Finalize() {
    if (m_system.is_some()) return;
    if (m_world_space) m_spawn_pipeline.EnableWorldSpace();
    m_program.AddLifecycle(
        Box<dyn<particle::ParticleLifecycleProgram>>::make(LifecycleProgram(m_attributes)));
    if (! m_children.is_empty()) {
        m_program.AddEvent(
            Box<dyn<particle::ParticleEventProgram>>::make(ChildEventProgram(*this)));
    }
    m_program.AddExtractor(
        Box<dyn<particle::ParticleExtractProgram>>::make(ParticleRawGenerator(*this)));

    auto definition = particle::ParticleDefinition::Prepare(rstd::move(m_schema_builder).Build(),
                                                            rstd::move(m_program),
                                                            rstd::as_cast<usize>(m_max_count));
    if (definition.is_err()) {
        auto error = rstd::move(definition).unwrap_err();
        rstd_error("particle definition prepare failed: {}", error.message.as_str());
        rstd::panic { "particle definition prepare failed" };
    }
    m_system = Some(Box<particle::ParticleSystem>::make(rstd::move(definition).unwrap()));
}

void ParticleSubSystem::AddEmitter(Box<dyn<particle::ParticleEmitterProgram>> emitter) {
    m_program.AddEmitter(rstd::move(emitter));
}

void ParticleSubSystem::AddInitializer(ParticleSpawnInstruction initializer) {
    m_spawn_pipeline.Add(rstd::move(initializer));
}

void ParticleSubSystem::AddOperator(Box<dyn<particle::ParticleUpdateProgram>> update) {
    m_program.AddUpdate(rstd::move(update));
}

void ParticleSubSystem::EnableAlphaUpdate() {
    if (m_attributes.initial_alpha.id != m_attributes.alpha.id) return;
    m_attributes.initial_alpha = RegisterAttribute<particle::AlphaAttribute>(
        m_schema_builder, "initial_alpha"_str, "we"_str, 1.0f);
}

void ParticleSubSystem::EnableColorUpdate() {
    if (m_attributes.initial_color.id != m_attributes.color.id) return;
    m_attributes.initial_color = RegisterAttribute<particle::ColorAttribute>(
        m_schema_builder, "initial_color"_str, "we"_str, Eigen::Vector3f::Ones().eval());
}

void ParticleSubSystem::AddChild(Box<ParticleSubSystem> child) {
    if (m_system.is_some()) rstd::panic { "cannot add a child to a finalized particle subsystem" };
    m_children.push(rstd::move(child));
}

auto ParticleSubSystem::System() noexcept -> particle::ParticleSystem& {
    if (m_system.is_none()) rstd::panic { "particle subsystem not finalized" };
    return *m_system->get();
}

auto ParticleSubSystem::TakePendingEmitCount() noexcept -> u32 {
    if (m_playback_state.is_none()) return u32();
    return (*m_playback_state)
        ->pending_emit_count.exchange(u32(), rstd::sync::atomic::Ordering::AcqRel);
}

auto ParticleSubSystem::QueryNewInstance() -> Option<ParticleInstanceRef> {
    if (Random::get(0.0, 1.0) > m_probability.to_primitive()) return None();

    auto& system = System();
    for (usize index {}; index < system.InstanceCount(); ++index) {
        auto& state = m_instance_states[index];
        if (! state.death || ! state.no_live_particle) continue;
        system.Instance(index).Reset();
        state.Reset();
        return Some(ParticleInstanceRef {
            .instance = rstd::addressof(system.Instance(index)),
            .state    = rstd::addressof(state),
            .index    = index,
        });
    }

    if (system.InstanceCount() >= rstd::as_cast<usize>(m_max_instance_count)) return None();
    auto  index    = system.InstanceCount();
    auto& instance = system.CreateInstance();
    m_instance_states.emplace_back();
    return Some(ParticleInstanceRef {
        .instance = rstd::addressof(instance),
        .state    = rstd::addressof(m_instance_states[index]),
        .index    = index,
    });
}

void ParticleSubSystem::CompileRuntimeView(particle::ParticleViewCompiler& compiler) {
    compiler.ReadBase(m_attributes.position);
    m_follow_velocity = compiler.Read(m_attributes.velocity);
    m_follow_size     = compiler.Read(m_attributes.size);
}

auto ParticleSubSystem::FollowWorldPosition(particle::ParticleInstance& instance,
                                            usize                       parent_instance_index,
                                            particle::ParticleSlot slot) const -> Eigen::Vector3f {
    auto       view       = instance.Binding().Read();
    const auto positions  = view.Positions();
    const auto velocities = view.Read(m_follow_velocity);
    const auto sizes      = view.Read(m_follow_size);
    auto       pos        = RenderPosition(parent_instance_index, positions[slot.index]);
    if (! m_follow_anchor.trail_renderer) return m_world_space ? pos : OwnerLocalToWorld(pos);

    const auto velocity = velocities[slot.index];
    float      speed    = velocity.norm();
    if (speed <= 1e-6f) return m_world_space ? pos : OwnerLocalToWorld(pos);
    float trail_length = rstd::cmp::max(
        rstd::cmp::min(m_follow_anchor.max_length, speed * m_follow_anchor.length), 0.0f);
    if (trail_length <= 0.0f) return m_world_space ? pos : OwnerLocalToWorld(pos);
    float visual_half_length =
        (sizes[slot.index] * 0.5f) * m_follow_anchor.texture_ratio * trail_length * 0.5f;
    pos += velocity.normalized() * visual_half_length;
    return m_world_space ? pos : OwnerLocalToWorld(pos);
}

bool ParticleSubSystem::ParticleAlive(particle::ParticleInstance& instance,
                                      particle::ParticleSlot      slot) const {
    return instance.Binding().Read().States()[slot.index].active;
}

auto ParticleSubSystem::RenderPosition(usize instance_index, const Eigen::Vector3f& position) const
    -> Eigen::Vector3f {
    if (m_world_space) return position;
    return m_instance_states[instance_index].bounded.position + position;
}

auto ParticleSubSystem::SimulationControlpoint(usize index) const
    -> ParticleSimulationControlpoint {
    const auto& controlpoint = m_controlpoints[index];
    if (! m_world_space) {
        return {
            .center = controlpoint.offset,
            .basis  = controlpoint.rotation,
        };
    }

    const auto&     world_from_local = m_frame.world_from_spawn_space;
    Eigen::Vector4d center           = world_from_local * Eigen::Vector4d(controlpoint.offset.x(),
                                                                          controlpoint.offset.y(),
                                                                          controlpoint.offset.z(),
                                                                          1.0);
    return {
        .center = center.head<3>(),
        .basis  = world_from_local.block<3, 3>(0, 0) * controlpoint.rotation,
    };
}

auto ParticleSubSystem::OwnerLocalToWorld(const Eigen::Vector3f& position) const
    -> Eigen::Vector3f {
    if (m_owner_node == nullptr) return position;
    m_owner_node->UpdateTrans();
    Eigen::Vector4d world =
        m_owner_node->ModelTrans() * Eigen::Vector4d(position.x(), position.y(), position.z(), 1.0);
    return world.head<3>().cast<float>();
}

auto ParticleSubSystem::OwnerWorldToLocal(const Eigen::Vector3f& position) const
    -> Eigen::Vector3f {
    if (m_owner_node == nullptr) return position;
    m_owner_node->UpdateTrans();
    Eigen::Vector4d local = m_owner_node->ModelTrans().inverse() *
                            Eigen::Vector4d(position.x(), position.y(), position.z(), 1.0);
    return local.head<3>().cast<float>();
}

void ParticleSubSystem::UpdateFrameInput(f64 frame_time) {
    const auto            pointer                = m_scene.PointerPosition();
    const Eigen::Vector3d mouse_world            = m_scene.ScreenToWorld(pointer);
    Eigen::Vector3d       mouse_local            = mouse_world;
    Eigen::Matrix4d       local_from_world       = Eigen::Matrix4d::Identity();
    Eigen::Matrix4d       world_from_spawn_space = Eigen::Matrix4d::Identity();
    if (m_owner_node != nullptr) {
        m_owner_node->UpdateTrans();
        const auto model       = m_owner_node->ModelTrans();
        world_from_spawn_space = model;
        local_from_world       = model.inverse();
        Eigen::Vector4d value =
            local_from_world * Eigen::Vector4d(mouse_world.x(), mouse_world.y(), 0.0, 1.0);
        mouse_local = value.head<3>();
    }
    m_frame.subsystem              = this;
    m_frame.mouse_local            = mouse_local;
    m_frame.mouse_in_window        = m_scene.PointerInWindow();
    m_frame.world_from_spawn_space = world_from_spawn_space;
    m_frame.local_from_world       = local_from_world;
    m_frame.world_space            = m_world_space;
    m_frame.time                   = m_time;
    m_frame.delta                  = frame_time;
    m_frame.emitter_delta          = frame_time;
    m_frame.sample_trail           = false;
    if (m_trail_key.is_some()) {
        if (frame_time > f64()) {
            m_trail_sample_remaining -= frame_time;
            if (m_trail_sample_remaining <= f64()) {
                // WE records at most one position per update, even after a long simulation step.
                m_trail_sample_remaining = m_trail_sample_interval;
                m_frame.sample_trail     = true;
            }
        }
        if (m_trail_uniform_state.is_some()) {
            const auto interval  = m_trail_sample_interval.to_primitive();
            const auto remaining = m_trail_sample_remaining.to_primitive();
            (*m_trail_uniform_state)->render_var[usize(2)] =
                interval > 0.0 ? static_cast<float>(1.0 - remaining / interval) : 1.0f;
        }
    }
    for (usize index {}; index < m_frame.audio_average.len(); ++index) {
        m_frame.audio_average[index] = m_scene.AudioAverage(index).to_primitive();
    }
}

void ParticleSubSystem::UpdateControlpoints(ParticleInstanceRef current) {
    for (usize index {}; index < m_controlpoints.len(); ++index) {
        auto&           controlpoint = m_controlpoints[index];
        Eigen::Vector3f angles { Eigen::Vector3f::Zero() };
        controlpoint.offset = controlpoint.base_offset;
        if (m_instance_modifiers.is_some() && (*m_instance_modifiers).ControlpointsEnabled()) {
            const auto& position_override = (*m_instance_modifiers).Controlpoint(index);
            if (position_override.is_some()) {
                Eigen::Vector3d position =
                    Eigen::Vector3f { position_override->data() }.cast<double>();
                if (controlpoint.worldspace) {
                    Eigen::Vector4d local =
                        m_frame.local_from_world *
                        Eigen::Vector4d(position.x(), position.y(), position.z(), 1.0);
                    controlpoint.offset = local.head<3>();
                } else {
                    controlpoint.offset = position;
                }
            }
            angles = Eigen::Vector3f { (*m_instance_modifiers).ControlpointAngle(index).data() };
        }
        controlpoint.mouse_driven = controlpoint.link_mouse;
        if (controlpoint.mouse_driven) controlpoint.offset += m_frame.mouse_local;
        if (controlpoint.angle_track) {
            angles = controlpoint.angle_track->EvaluateVec3(angles);
        }
        controlpoint.rotation = ControlpointRotation(angles);
    }

    if (m_spawn_type != SpawnType::STATIC_CONTROLPOINT ||
        m_parent_controlpoint_start_index.is_none()) {
        return;
    }
    auto& bounded = current.state->bounded;
    if (bounded.parent == nullptr || bounded.parent_subsystem == nullptr) return;

    auto       view   = bounded.parent->Binding().Read();
    auto       states = view.States();
    Vec<usize> slots;
    slots.reserve(states.len());
    for (usize index {}; index < states.len(); ++index) {
        if (states[index].active) slots.emplace_back(index);
    }
    sort_unstable_by(slots.deref_mut(), [&](usize lhs, usize rhs) {
        return states[lhs].spawn_sequence < states[rhs].spawn_sequence;
    });

    auto controlpoint_index =
        rstd::as_cast<usize>(rstd::cmp::max(*m_parent_controlpoint_start_index, i32()));
    for (auto slot_index : slots) {
        if (controlpoint_index >= m_controlpoints.len()) break;
        particle::ParticleSlot slot { .index = slot_index };
        auto position = OwnerWorldToLocal(bounded.parent_subsystem->FollowWorldPosition(
            *bounded.parent, bounded.parent_instance_index, slot));
        m_controlpoints[controlpoint_index].offset =
            (position - current.state->bounded.position).cast<double>();
        m_controlpoints[controlpoint_index].mouse_driven = false;
        ++controlpoint_index;
    }
}

void ParticleSubSystem::UpdateBoundedState(ParticleInstanceRef current) {
    auto& bounded = current.state->bounded;
    if (bounded.parent == nullptr || bounded.parent_subsystem == nullptr) return;

    bool type_has_death = m_spawn_type == SpawnType::EVENT_SPAWN ||
                          m_spawn_type == SpawnType::EVENT_FOLLOW ||
                          m_spawn_type == SpawnType::STATIC_CONTROLPOINT;

    auto& parent_storage = bounded.parent->Storage();
    if (bounded.particle_index >= isize() &&
        rstd::as_cast<usize>(bounded.particle_index) < parent_storage.Len()) {
        particle::ParticleSlot slot { .index = rstd::as_cast<usize>(bounded.particle_index) };
        if (m_spawn_type != SpawnType::STATIC_CONTROLPOINT) {
            bounded.position = OwnerWorldToLocal(bounded.parent_subsystem->FollowWorldPosition(
                *bounded.parent, bounded.parent_instance_index, slot));
        }
        if (m_spawn_type == SpawnType::EVENT_DEATH) bounded.particle_index = isize(-1);

        if (! current.state->death && type_has_death) {
            bool lifetime_ok     = bounded.parent_subsystem->ParticleAlive(*bounded.parent, slot);
            current.state->death = ! lifetime_ok && bounded.previous_lifetime_ok;
            bounded.previous_lifetime_ok = lifetime_ok;
        }
    }

    if (! current.state->death && type_has_death) {
        current.state->death =
            bounded.parent_subsystem->InstanceState(bounded.parent_instance_index).death;
    }
}

void ParticleSubSystem::Advance(f64 frame_time, f64 child_frame_time, bool update_mesh) {
    m_time += frame_time;
    UpdateFrameInput(frame_time);
    const float render_delta = rstd::as_cast<float>(child_frame_time);
    m_frame.drag_time_scale =
        render_delta > 0.025f ? f32(0.025f / render_delta).powf(f32(0.7f)).to_primitive() : 1.0f;
    m_spawn_pipeline.Refresh();
    if (m_spawn_type == SpawnType::STATIC && System().InstanceCount() == usize()) {
        (void)System().CreateInstance();
        m_instance_states.emplace_back();
    }

    auto frame_ref = rstd::dyn<rstd::any::Any>::from_ref(m_frame).as_ref();
    for (usize index {}; index < System().InstanceCount(); ++index) {
        ParticleInstanceRef current {
            .instance = rstd::addressof(System().Instance(index)),
            .state    = rstd::addressof(m_instance_states[index]),
            .index    = index,
        };
        UpdateBoundedState(current);
        if (current.state->death && m_spawn_type == SpawnType::STATIC_CONTROLPOINT) {
            current.instance->Storage().Clear();
        }

        m_frame.instance_index = index;
        UpdateControlpoints(current);
        Warmup(current, frame_ref);
        System().Advance(*current.instance, frame_ref, frame_time, m_time);
        current.state->no_live_particle = current.instance->Storage().AliveCount() == usize();
        if (m_spawn_type == SpawnType::EVENT_DEATH) current.state->death = true;
    }

    if (update_mesh) {
        m_frame.instance_index = usize();
        System().Extract(frame_ref);
        m_mesh->SetDirty();
    }
    for (auto& child : m_children) {
        child->Tick(child_frame_time, update_mesh);
    }
}

void ParticleSubSystem::Warmup(ParticleInstanceRef current, ref<dyn<rstd::any::Any>> frame_ref) {
    if (! current.state->warmup_pending) return;
    current.state->warmup_pending = false;
    const auto target             = rstd::as_cast<f32>(m_start_time);
    if (target <= f32() || ! target.is_finite()) return;

    const auto step       = m_max_count < u32(500) ? f32(0.05f) : f32(0.2f);
    const auto frame_time = rstd::as_cast<f64>(step);

    auto saved_time          = m_frame.time;
    auto saved_delta         = m_frame.delta;
    auto saved_emitter_delta = m_frame.emitter_delta;
    auto warmup_start        = rstd::cmp::max(m_time - m_start_time, f64());
    m_frame.delta            = frame_time;
    m_frame.emitter_delta    = frame_time;
    m_frame.warming_up       = true;
    for (f32 elapsed {}; elapsed < target;) {
        const auto next = elapsed + step;
        if (next <= elapsed) break;
        elapsed      = next;
        m_frame.time = warmup_start + rstd::as_cast<f64>(elapsed);
        System().Advance(*current.instance, frame_ref, frame_time, m_frame.time);
    }
    m_frame.warming_up    = false;
    m_frame.time          = saved_time;
    m_frame.delta         = saved_delta;
    m_frame.emitter_delta = saved_emitter_delta;

    // The warmup establishes live particles, not a visible trail before time zero.
    if (m_trail_key.is_some()) {
        auto positions = current.instance->Binding().Read().Positions();
        auto trail     = current.instance->Storage().AttributeMut(*m_trail_key);
        for (auto slot : current.instance->ActiveSlots()) {
            trail->Initialize(slot, positions[slot.index]);
        }
    }
}

bool ParticleSubSystem::SyncPlayback() {
    if (m_playback_state.is_none()) return false;
    const auto sequence =
        (*m_playback_state)->reset_sequence.load(rstd::sync::atomic::Ordering::Acquire);
    if (sequence == m_seen_reset_sequence) return false;

    m_seen_reset_sequence    = sequence;
    m_time                   = f64();
    m_trail_sample_remaining = m_trail_sample_interval;
    for (usize index {}; index < System().InstanceCount(); ++index) {
        System().Instance(index).Reset();
        m_instance_states[index].Reset();
    }
    return true;
}

void ParticleSubSystem::ExtractCurrentMesh() {
    UpdateFrameInput(f64());
    auto frame_ref = rstd::dyn<rstd::any::Any>::from_ref(m_frame).as_ref();
    System().Extract(frame_ref);
    m_mesh->SetDirty();
}

void ParticleSubSystem::Tick(f64 frame_time, bool update_mesh) {
    // Conditional particle layers stay parsed so user properties can reactivate them.
    // Their simulation must remain paused while the render graph elides the owner node.
    if (m_owner_node != nullptr && ! m_owner_node->Visible()) return;

    const bool reset = SyncPlayback();
    if (m_playback_state.is_some() &&
        ! (*m_playback_state)->playing.load(rstd::sync::atomic::Ordering::Acquire)) {
        if (reset && update_mesh) ExtractCurrentMesh();
        for (auto& child : m_children) child->Tick(f64(), update_mesh);
        return;
    }
    auto rate =
        m_instance_modifiers.is_some() ? (*m_instance_modifiers).Rate() : m_rate.to_primitive();
    Advance(frame_time * f64(rstd::cmp::max(0.0, rate)), frame_time, update_mesh);
}

void ParticleSubSystem::SpawnChild(ParticleInstanceRef parent, ParticleSubSystem& child,
                                   particle::ParticleSlot slot, Eigen::Vector3f position,
                                   bool fixed) {
    if (child.Type() == SpawnType::STATIC_CONTROLPOINT)
        position = OwnerLocalToWorld(parent.state->bounded.position);
    else if (! fixed)
        position = FollowWorldPosition(*parent.instance, parent.index, slot);
    position      = child.OwnerWorldToLocal(position);
    auto instance = child.QueryNewInstance();
    if (instance.is_none()) return;
    instance->state->bounded = {
        .parent                = parent.instance,
        .parent_subsystem      = this,
        .parent_instance_index = parent.index,
        .particle_index =
            fixed ? isize(-1) : isize(static_cast<rstd::intptr_t>(slot.index.to_primitive())),
        .previous_lifetime_ok = true,
        .position             = position,
    };
}

void ParticleSubSystem::ReleaseBoundInstances(ParticleInstanceRef    parent,
                                              particle::ParticleSlot slot) {
    for (usize index {}; index < System().InstanceCount(); ++index) {
        auto& state   = m_instance_states[index];
        auto& bounded = state.bounded;
        if (bounded.parent != parent.instance || bounded.parent_instance_index != parent.index ||
            bounded.particle_index !=
                isize(static_cast<rstd::intptr_t>(slot.index.to_primitive()))) {
            continue;
        }
        state.death = true;
        if (m_spawn_type == SpawnType::EVENT_FOLLOW) {
            // Retain living particles at the last anchor without following a reused parent slot.
            bounded.particle_index = isize(-1);
        } else if (m_spawn_type == SpawnType::STATIC_CONTROLPOINT) {
            System().Instance(index).Storage().Clear();
            state.no_live_particle = true;
        }
    }
}

void ParticleSubSystem::ProcessChildEvents(particle::ParticleEventContext& context) {
    auto                frame = ParticleFrameFrom(context.frame);
    ParticleInstanceRef parent {
        .instance = rstd::addressof(System().Instance(frame->instance_index)),
        .state    = rstd::addressof(m_instance_states[frame->instance_index]),
        .index    = frame->instance_index,
    };

    if (context.phase == particle::ParticleEventPhase::BeforeEmit) {
        for (auto slot : context.events->died) {
            for (auto& child : m_children) {
                switch (child->Type()) {
                case SpawnType::EVENT_DEATH:
                    SpawnChild(parent,
                               *child,
                               slot,
                               FollowWorldPosition(*parent.instance, parent.index, slot),
                               true);
                    break;
                case SpawnType::EVENT_FOLLOW:
                case SpawnType::EVENT_SPAWN:
                case SpawnType::STATIC_CONTROLPOINT:
                    child->ReleaseBoundInstances(parent, slot);
                    break;
                case SpawnType::STATIC: break;
                }
            }
        }
        return;
    }

    for (auto slot : context.events->spawned) {
        for (auto& child : m_children) {
            if (child->Type() != SpawnType::EVENT_FOLLOW &&
                child->Type() != SpawnType::EVENT_SPAWN &&
                child->Type() != SpawnType::STATIC_CONTROLPOINT) {
                continue;
            }
            SpawnChild(parent, *child, slot);
        }
    }
}

void ParticleRuntime::Update(ref<SceneFrame> frame) { Tick(frame->delta); }

void ParticleRuntime::Tick(f64 delta) {
    for (auto& subsystem : m_subsystems) {
        subsystem->Tick(delta);
    }
}
