#include <rstd/test/gtest.hpp>

import rstd;
import rstd.cppstd;
import eigen;
import wescene.json;
import wescene.particle;
import wescene.particle.program;
import wescene.pkg.parse;
import wescene.scene;

using namespace rstd::prelude;
using rstd::sync::Arc;
using namespace rstd::literals;

namespace
{

namespace particle = owe::particle;

template<typename Attribute, typename... Args>
auto Register(particle::ParticleSchemaBuilder& builder, ref<str> name, ref<str> owner,
              Args&&... args) -> particle::ParticleAttributeKey<Attribute> {
    auto result = builder.Register<Attribute>(name, owner, rstd::forward<Args>(args)...);
    if (result.is_err()) rstd::panic { "particle test attribute registration failed" };
    return result.unwrap();
}

struct TemperatureAttribute {
    using Value = float;

    static inline usize values_mut_calls {};
    static inline usize values_calls {};

    TemperatureAttribute(particle::ParticleAttributeDescriptor descriptor, Value default_value)
        : storage(rstd::move(descriptor), default_value) {}

    auto Descriptor() const -> ref<particle::ParticleAttributeDescriptor> {
        return storage.Descriptor();
    }
    auto ConcreteType() const noexcept -> rstd::any::TypeId { return storage.ConcreteType(); }
    auto ValueType() const noexcept -> rstd::any::TypeId { return storage.ValueTypeId(); }
    auto Len() const noexcept -> usize { return storage.Len(); }
    auto Capacity() const noexcept -> usize { return storage.Capacity(); }
    void Reserve(usize total_slots) { storage.Reserve(total_slots); }
    void AppendDefaults(usize count) { storage.AppendDefaults(count); }
    void ResetSlots(slice<particle::ParticleSlot> slots) { storage.ResetSlots(slots); }
    void Clear() { storage.Clear(); }
    auto Values() const noexcept -> slice<Value> {
        ++values_calls;
        return storage.Values();
    }
    auto ValuesMut() noexcept -> mut_ref<Value[]> {
        ++values_mut_calls;
        return storage.ValuesMut();
    }
    auto CloneEmpty() const -> TemperatureAttribute {
        return TemperatureAttribute(storage.CloneDescriptor(), storage.DefaultValue());
    }

    particle::ParticleValueAttributeStorage<Value> storage;
};

struct TraceEmitter {
    rstd::vec::Vec<i32>* trace;

    void Compile(particle::ParticleViewCompiler&) {}
    void Emit(particle::ParticleEmitterContext& context) {
        trace->push(i32(1));
        auto particles = context.Acquire(usize(1), f64());
        if (particles.is_empty()) rstd::panic { "particle test could not acquire slot" };
        context.Initialize(particles);
    }
};

struct TraceSpawn {
    rstd::vec::Vec<i32>*                                 trace;
    particle::ParticleAttributeKey<TemperatureAttribute> temperature;
    particle::ParticleWriteIndex<TemperatureAttribute>   index;

    void Compile(particle::ParticleViewCompiler& compiler) { index = compiler.Write(temperature); }

    void Initialize(particle::ParticleSpawnContext& context) {
        trace->push(i32(2));
        auto values = context.view.Write(index);
        for (auto request : context.particles) values[request.slot.index] = 42.0f;
    }
};

struct TraceLifecycle {
    rstd::vec::Vec<i32>* trace;

    void Compile(particle::ParticleViewCompiler&) {}
    void Update(particle::ParticleLifecycleContext&) { trace->push(i32(3)); }
};

struct TraceParticleSteps {
    Vec<f64>* steps;

    void Compile(particle::ParticleViewCompiler&) {}
    void Update(particle::ParticleUpdateContext& context) { steps->emplace_back(context.delta); }
};

struct LifetimeSpawn {
    particle::ParticleAttributeKey<TemperatureAttribute> lifetime;
    particle::ParticleWriteIndex<TemperatureAttribute>   index;

    void Compile(particle::ParticleViewCompiler& compiler) { index = compiler.Write(lifetime); }

    void Initialize(particle::ParticleSpawnContext& context) {
        auto values = context.view.Write(index);
        for (auto request : context.particles) values[request.slot.index] = 1.0f;
    }
};

struct ContinuousEmitter {
    void Compile(particle::ParticleViewCompiler&) {}
    void Emit(particle::ParticleEmitterContext& context) {
        auto particles = context.Acquire(usize(1), f64());
        context.Initialize(particles);
    }
};

struct ExpiringLifecycle {
    particle::ParticleAttributeKey<TemperatureAttribute> lifetime;
    particle::ParticleWriteIndex<TemperatureAttribute>   index;

    void Compile(particle::ParticleViewCompiler& compiler) { index = compiler.Write(lifetime); }

    void Update(particle::ParticleLifecycleContext& context) {
        auto values = context.view.Write(index);
        for (auto slot : context.ActiveSlots()) {
            values[slot.index] -= context.delta.to_primitive();
            if (values[slot.index] <= 0.0f) context.Kill(slot);
        }
    }
};

struct TransitionTraceEvent {
    rstd::vec::Vec<i32>* trace;

    void Compile(particle::ParticleViewCompiler&) {}
    void Process(particle::ParticleEventContext& context) {
        if (! context.events->died.is_empty()) trace->push(i32(-1));
        if (! context.events->spawned.is_empty()) trace->push(i32(1));
    }
};

struct TraceEvent {
    rstd::vec::Vec<i32>* trace;
    usize*               spawned;

    void Compile(particle::ParticleViewCompiler&) {}
    void Process(particle::ParticleEventContext& context) {
        trace->push(i32(4));
        *spawned = context.events->spawned.len();
    }
};

struct TraceUpdate {
    rstd::vec::Vec<i32>* trace;
    i32                  value;

    void Compile(particle::ParticleViewCompiler&) {}
    void Update(particle::ParticleUpdateContext&) { trace->emplace_back(value); }
};

struct TraceExtract {
    rstd::vec::Vec<i32>* trace;

    void Compile(particle::ParticleViewCompiler&) {}
    void Extract(particle::ParticleExtractContext&) { trace->push(i32(7)); }
};

struct InvalidKeyProgram {
    particle::ParticleAttributeKey<particle::ColorAttribute> key;

    void Compile(particle::ParticleViewCompiler& compiler) { (void)compiler.Read(key); }
    void Update(particle::ParticleUpdateContext&) {}
};

struct EmptyFrame {};

auto MakeTimedParticleSubsystem(owe::Scene& scene, ref<str> emitter_name, i32 controlpoint = i32(),
                                float duration = 0.0f) -> Box<owe::ParticleSubSystem> {
    auto subsystem = Box<owe::ParticleSubSystem>::make(scene,
                                                       owe::SceneRef<owe::SceneMesh>::make(),
                                                       u32(64),
                                                       f64(1.0),
                                                       u32(1),
                                                       f64(1.0),
                                                       owe::ParticleSubSystem::SpawnType::STATIC,
                                                       owe::ParticleAnimationSpec {});
    subsystem->AddInitializer(owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"lifetimerandom","min":0.5,"max":0.5})"_str).unwrap(), u32(64)));
    owe::wpscene::Emitter emitter;
    emitter.name         = String::make(emitter_name);
    emitter.rate         = 64.0f;
    emitter.controlpoint = controlpoint;
    emitter.duration     = duration;
    subsystem->AddEmitter(owe::ParticleParser::GenEmitter(emitter, *subsystem, usize()));
    subsystem->Finalize();
    return subsystem;
}

auto LiveParticleCount(owe::ParticleSubSystem& subsystem) -> usize {
    usize count {};
    for (usize index {}; index < subsystem.System().InstanceCount(); ++index) {
        for (const auto& state : subsystem.System().Instance(index).Binding().Read().States()) {
            if (state.active) ++count;
        }
    }
    return count;
}

} // namespace

TEST(ParticleStorage, OwnsIndependentAttributesAndReusesStableSlots) {
    particle::ParticleSchemaBuilder builder;
    auto                            position = builder.PositionKey();
    auto                            temperature =
        Register<TemperatureAttribute>(builder, "temperature"_str, "test"_str, 18.0f);
    auto schema  = rstd::move(builder).Build();
    auto storage = schema.CreateStorage();

    auto first  = storage.AcquireSlot(usize(4));
    auto second = storage.AcquireSlot(usize(4));
    ASSERT_TRUE(first.is_some());
    ASSERT_TRUE(second.is_some());
    EXPECT_EQ(first->index, usize());
    EXPECT_EQ(second->index, usize(1));
    EXPECT_EQ(storage.Len(), usize(2));
    EXPECT_EQ(storage.AttributeRef(position)->Len(), storage.Len());
    EXPECT_EQ(storage.AttributeRef(temperature)->Len(), storage.Len());

    particle::ParticleSlotWriter first_value(storage, *first);
    first_value.Write(position, Eigen::Vector3f { 1.0f, 2.0f, 3.0f });
    first_value.Write(temperature) = 90.0f;
    storage.ReleaseSlot(*first);

    auto reused = storage.AcquireSlot(usize(4));
    ASSERT_TRUE(reused.is_some());
    EXPECT_EQ(*reused, *first);
    particle::ParticleSlotReader reused_value(storage, *reused);
    EXPECT_EQ(reused_value.Read(position), Eigen::Vector3f::Zero());
    EXPECT_FLOAT_EQ(reused_value.Read(temperature), 18.0f);
    EXPECT_EQ(rstd::cppstd::as_string_view(
                  storage.AttributeRef(temperature)->Descriptor()->owner.as_str()),
              "test");
}

TEST(ParticleSchema, RejectsDuplicateNamesAndMismatchedTypedKeys) {
    particle::ParticleSchemaBuilder duplicate_builder;
    auto                            position = duplicate_builder.PositionKey();
    auto duplicate                           = duplicate_builder.Register<particle::ColorAttribute>(
        "position"_str, "test"_str, Eigen::Vector3f::Ones());
    EXPECT_TRUE(duplicate.is_err());

    auto schema  = rstd::move(duplicate_builder).Build();
    auto storage = schema.CreateStorage();
    (void)storage.AppendSlot();
    particle::ParticleAttributeKey<particle::ColorAttribute> wrong {
        .id          = position.id,
        .schema_slot = position.schema_slot,
    };
    EXPECT_DEATH((void)storage.Values(wrong), "particle attribute key does not match storage");
}

TEST(ParticleSchema, RejectsMissingProgramRequirementsDuringPrepare) {
    particle::ParticleSchemaBuilder builder;
    auto                            position = builder.PositionKey();
    particle::ParticleProgram       program;
    program.AddUpdate(Box<dyn<particle::ParticleUpdateProgram>>::make(InvalidKeyProgram {
        .key =
            particle::ParticleAttributeKey<particle::ColorAttribute> {
                .id          = position.id,
                .schema_slot = position.schema_slot,
            },
    }));

    auto definition = particle::ParticleDefinition::Prepare(
        rstd::move(builder).Build(), rstd::move(program), usize(4));
    EXPECT_TRUE(definition.is_err());
}

TEST(ParticleView, RefreshesBoundColumnsAfterStructuralMutation) {
    particle::ParticleSchemaBuilder builder;
    auto temperature = Register<TemperatureAttribute>(builder, "temperature"_str, "test"_str, 1.0f);
    auto humidity    = Register<TemperatureAttribute>(builder, "humidity"_str, "test"_str, 2.0f);
    auto schema      = rstd::move(builder).Build();
    particle::ParticleViewCompiler compiler(schema);
    auto                           temperature_read   = compiler.Read(temperature);
    auto                           temperature_index  = compiler.Write(temperature);
    auto                           humidity_read      = compiler.Read(humidity);
    auto                           temperature_object = compiler.WriteObject(temperature);
    auto                           humidity_object    = compiler.ReadObject(humidity);
    auto                           layout_result      = rstd::move(compiler).Finish();
    ASSERT_TRUE(layout_result.is_ok());
    auto                          layout  = rstd::move(layout_result).unwrap();
    auto                          storage = schema.CreateStorage();
    particle::ParticleViewBinding binding(layout, storage);
    TemperatureAttribute::values_mut_calls = usize();
    TemperatureAttribute::values_calls     = usize();

    auto slot                                          = *storage.AcquireSlot(usize(1));
    auto view                                          = binding.Write();
    view.Write(temperature_index)[slot.index]          = 4.0f;
    view.PositionsMut().Component(usize())[slot.index] = 3.0f;
    auto  epoch                                        = view.Generation();
    auto* temperature_address = view.WriteObject(temperature_object).as_raw_ptr();
    auto* humidity_address    = binding.Read().ReadObject(humidity_object).as_raw_ptr();
    EXPECT_FLOAT_EQ(binding.Read().Read(temperature_read)[slot.index], 4.0f);
    EXPECT_FLOAT_EQ(binding.Read().Read(humidity_read)[slot.index], 2.0f);
    EXPECT_FLOAT_EQ(binding.Read().Positions()[slot.index].x(), 3.0f);
    EXPECT_TRUE(binding.Read().States()[slot.index].active);
    EXPECT_EQ(TemperatureAttribute::values_mut_calls, usize(1));
    EXPECT_EQ(TemperatureAttribute::values_calls, usize(1));

    storage.ResetSlot(slot);
    EXPECT_EQ(binding.Read().Generation(), epoch);
    EXPECT_FLOAT_EQ(binding.Read().Read(temperature_read)[slot.index], 1.0f);
    EXPECT_FALSE(binding.Read().States()[slot.index].active);
    EXPECT_EQ(TemperatureAttribute::values_mut_calls, usize(1));
    EXPECT_EQ(TemperatureAttribute::values_calls, usize(1));

    storage.Reserve(temperature_address->Capacity() + usize(1));
    EXPECT_NE(binding.Read().Generation(), epoch);
    EXPECT_EQ(binding.Read().Len(), usize(1));
    EXPECT_EQ(binding.Read().ReadObject(humidity_object).as_raw_ptr(), humidity_address);
    EXPECT_EQ(binding.Write().WriteObject(temperature_object).as_raw_ptr(), temperature_address);
    EXPECT_FLOAT_EQ(binding.Read().Read(temperature_read)[slot.index], 1.0f);
    EXPECT_EQ(TemperatureAttribute::values_mut_calls, usize(2));
    EXPECT_EQ(TemperatureAttribute::values_calls, usize(2));

    (void)storage.AppendSlot();
    EXPECT_EQ(binding.Read().Read(temperature_read).len(), usize(2));
    EXPECT_EQ(binding.Read().Positions().len(), usize(2));
    EXPECT_EQ(TemperatureAttribute::values_mut_calls, usize(3));
    EXPECT_EQ(TemperatureAttribute::values_calls, usize(3));

    storage.Clear();
    EXPECT_TRUE(binding.Read().Read(temperature_read).is_empty());
    EXPECT_TRUE(binding.Read().States().is_empty());
    EXPECT_EQ(binding.Read().ReadObject(humidity_object).as_raw_ptr(), humidity_address);
    EXPECT_EQ(TemperatureAttribute::values_mut_calls, usize(4));
    EXPECT_EQ(TemperatureAttribute::values_calls, usize(4));
}

TEST(ParticleSlotEvents, CombinesTransitionsInStableSlotOrder) {
    particle::ParticleSlotEvents events;
    events.RecordDeath(particle::ParticleSlot { .index = usize(2) });
    events.RecordSpawn(particle::ParticleSlot { .index = usize() });
    events.RecordSpawn(particle::ParticleSlot { .index = usize(2) });

    ASSERT_EQ(events.transitions.len(), usize(3));
    EXPECT_EQ(events.transitions[usize()].slot.index, usize());
    EXPECT_TRUE(events.transitions[usize()].spawned);
    EXPECT_FALSE(events.transitions[usize()].died);
    EXPECT_EQ(events.transitions[usize(1)].slot.index, usize(1));
    EXPECT_FALSE(events.transitions[usize(1)].spawned);
    EXPECT_FALSE(events.transitions[usize(1)].died);
    EXPECT_EQ(events.transitions[usize(2)].slot.index, usize(2));
    EXPECT_TRUE(events.transitions[usize(2)].spawned);
    EXPECT_TRUE(events.transitions[usize(2)].died);
}

TEST(ParticleProgram, RunsPreparedProgramsInContractOrder) {
    particle::ParticleSchemaBuilder builder;
    auto temperature = Register<TemperatureAttribute>(builder, "temperature"_str, "test"_str, 0.0f);
    rstd::vec::Vec<i32> trace;
    usize               spawned {};

    particle::ParticleProgram program;
    program.AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(
        TraceEmitter { .trace = rstd::addressof(trace) }));
    program.AddSpawn(Box<dyn<particle::ParticleSpawnProgram>>::make(
        TraceSpawn { .trace = rstd::addressof(trace), .temperature = temperature }));
    program.AddLifecycle(Box<dyn<particle::ParticleLifecycleProgram>>::make(
        TraceLifecycle { .trace = rstd::addressof(trace) }));
    program.AddEvent(Box<dyn<particle::ParticleEventProgram>>::make(
        TraceEvent { .trace = rstd::addressof(trace), .spawned = rstd::addressof(spawned) }));
    program.AddUpdate(Box<dyn<particle::ParticleUpdateProgram>>::make(
        TraceUpdate { .trace = rstd::addressof(trace), .value = i32(5) }));
    program.AddPostUpdate(Box<dyn<particle::ParticleUpdateProgram>>::make(
        TraceUpdate { .trace = rstd::addressof(trace), .value = i32(6) }));
    program.AddExtractor(Box<dyn<particle::ParticleExtractProgram>>::make(
        TraceExtract { .trace = rstd::addressof(trace) }));

    auto definition = particle::ParticleDefinition::Prepare(
        rstd::move(builder).Build(), rstd::move(program), usize(4));
    ASSERT_TRUE(definition.is_ok());
    particle::ParticleSystem system(rstd::move(definition).unwrap());
    auto&                    instance = system.CreateInstance();
    EmptyFrame               frame;
    auto                     frame_ref = rstd::dyn<rstd::any::Any>::from_ref(frame).as_ref();
    system.Advance(instance, frame_ref, f64(1.0 / 60.0), f64(1.0 / 60.0));
    system.Extract(frame_ref);

    const rstd::array<i32, 7> expected {
        i32(3), i32(1), i32(2), i32(4), i32(5), i32(6), i32(7),
    };
    ASSERT_EQ(trace.len(), expected.len());
    for (usize index {}; index < trace.len(); ++index) EXPECT_EQ(trace[index], expected[index]);
    EXPECT_EQ(spawned, usize(1));
    particle::ParticleSlotReader value(instance.Storage(), particle::ParticleSlot {});
    EXPECT_FLOAT_EQ(value.Read(temperature), 42.0f);
}

TEST(ParticleProgram, ReusesExpiredCapacityWithoutAnEmptyFrame) {
    particle::ParticleSchemaBuilder builder;
    auto lifetime = Register<TemperatureAttribute>(builder, "lifetime"_str, "test"_str, 0.0f);
    rstd::vec::Vec<i32> transitions;

    particle::ParticleProgram program;
    program.AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(ContinuousEmitter {}));
    program.AddSpawn(
        Box<dyn<particle::ParticleSpawnProgram>>::make(LifetimeSpawn { .lifetime = lifetime }));
    program.AddLifecycle(Box<dyn<particle::ParticleLifecycleProgram>>::make(
        ExpiringLifecycle { .lifetime = lifetime }));
    program.AddEvent(Box<dyn<particle::ParticleEventProgram>>::make(
        TransitionTraceEvent { .trace = rstd::addressof(transitions) }));

    auto definition = particle::ParticleDefinition::Prepare(
        rstd::move(builder).Build(), rstd::move(program), usize(1));
    ASSERT_TRUE(definition.is_ok());
    particle::ParticleSystem system(rstd::move(definition).unwrap());
    auto&                    instance = system.CreateInstance();
    EmptyFrame               frame;
    auto                     frame_ref = rstd::dyn<rstd::any::Any>::from_ref(frame).as_ref();

    system.Advance(instance, frame_ref, f64(1.0), f64(1.0));
    EXPECT_TRUE(instance.Storage().Values(instance.Storage().SlotStateKey())[usize()].active);
    system.Advance(instance, frame_ref, f64(1.0), f64(2.0));
    EXPECT_TRUE(instance.Storage().Values(instance.Storage().SlotStateKey())[usize()].active);
    EXPECT_FLOAT_EQ(instance.Storage().Values(lifetime)[usize()], 1.0f);

    const rstd::array<i32, 3> expected { i32(1), i32(-1), i32(1) };
    ASSERT_EQ(transitions.len(), expected.len());
    for (usize index {}; index < transitions.len(); ++index) {
        EXPECT_EQ(transitions[index], expected[index]);
    }
}

TEST(ParticleSubSystem, DerivesMeshCapacityFromItsOwnInstancePool) {
    using SubSystem = owe::ParticleSubSystem;
    using SpawnType = SubSystem::SpawnType;

    auto static_capacity = SubSystem::MaxParticleCapacity(u32(500), u32(20), SpawnType::STATIC);
    ASSERT_TRUE(static_capacity.is_some());
    EXPECT_EQ(*static_capacity, u32(500));

    auto event_capacity =
        SubSystem::MaxParticleCapacity(u32(100), u32(20), SpawnType::EVENT_FOLLOW);
    ASSERT_TRUE(event_capacity.is_some());
    EXPECT_EQ(*event_capacity, u32(2000));

    EXPECT_TRUE(
        SubSystem::MaxParticleCapacity(u32::MAX, u32(2), SpawnType::EVENT_FOLLOW).is_none());
}

TEST(ParticleRuntime, RemovesOnlyTheRequestedOwner) {
    owe::Scene           scene;
    owe::ParticleRuntime runtime;
    auto                 first       = owe::SceneRef<owe::SceneNode>::make();
    auto                 second      = owe::SceneRef<owe::SceneNode>::make();
    auto                 first_mesh  = owe::SceneRef<owe::SceneMesh>::Weak {};
    auto                 second_mesh = owe::SceneRef<owe::SceneMesh>::Weak {};
    auto                 add         = [&](const owe::SceneRef<owe::SceneNode>& owner,
                                           owe::SceneRef<owe::SceneMesh>::Weak& weak) {
        auto mesh = owe::SceneRef<owe::SceneMesh>::make();
        weak      = mesh.downgrade();
        auto subsystem =
            Box<owe::ParticleSubSystem>::make(scene,
                                              mesh.clone(),
                                              u32(4),
                                              f64(1.0),
                                              u32(1),
                                              f64(1.0),
                                              owe::ParticleSubSystem::SpawnType::STATIC,
                                              owe::ParticleAnimationSpec {});
        subsystem->SetOwnerNode(owner.as_ptr());
        runtime.Add(rstd::move(subsystem));
    };
    add(first, first_mesh);
    add(second, second_mesh);
    runtime.RemoveOwner(*first);
    EXPECT_FALSE(first_mesh.upgrade());
    EXPECT_TRUE(second_mesh.upgrade());
    runtime.RemoveOwner(*first);
    runtime.RemoveOwner(*second);
    EXPECT_FALSE(second_mesh.upgrade());
}

TEST(ParticleSubSystem, SizeRandomDefaultsFollowSceneUnits) {
    struct Case {
        ref<str> initializer;
        bool     orthographic;
        float    minimum;
        float    maximum;
    };
    const array<Case, 6> cases {
        Case { R"({"name":"sizerandom","min":1})"_str, false, 1.0f, 1.0f },
        Case { R"({"name":"sizerandom"})"_str, false, 0.001f, 1.0f },
        Case { R"({"name":"sizerandom"})"_str, true, 5.0f, 50.0f },
        Case { R"({"name":"sizerandom","max":2})"_str, false, 0.001f, 2.0f },
        Case { R"({"name":"sizerandom","min":2,"max":2})"_str, false, 2.0f, 2.0f },
        Case { R"({"name":"sizerandom","min":2,"max":2})"_str, true, 2.0f, 2.0f },
    };
    for (const auto& value : cases) {
        owe::Scene             scene;
        owe::ParticleSubSystem subsystem(scene,
                                         owe::SceneRef<owe::SceneMesh>::make(),
                                         u32(32),
                                         f64(),
                                         u32(1),
                                         f64(1.0),
                                         owe::ParticleSubSystem::SpawnType::STATIC,
                                         owe::ParticleAnimationSpec {});
        subsystem.AddInitializer(owe::ParticleParser::GenInitializer(
            owe::ParseJson(R"({"name":"lifetimerandom","min":1,"max":1})"_str).unwrap(), u32(32)));
        subsystem.AddInitializer(owe::ParticleParser::GenInitializer(
            owe::ParseJson(value.initializer).unwrap(), u32(32), value.orthographic));
        subsystem.AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(
            owe::SphereEmitterProgram(subsystem.SpawnPipeline(),
                                      owe::ParticleSphereEmitterArgs { .instantaneous = u32(32) },
                                      usize())));
        subsystem.Finalize();
        subsystem.Tick(f64(), false);

        auto sizes =
            subsystem.System().Instance(usize()).Storage().Values(subsystem.Attributes().size);
        ASSERT_EQ(sizes.len(), usize(32));
        for (float size : sizes) {
            EXPECT_GE(size, value.minimum);
            EXPECT_LE(size, value.maximum);
        }
    }
}

TEST(ParticleSubSystem, SphereEmittersPreserveSignedDistanceRanges) {
    struct Case {
        ref<str> emitter;
        float    minimum;
        float    maximum;
    };
    const array<Case, 10> cases {
        Case {
            R"({"name":"sphererandom","distancemin":0,"distancemax":-30,"directions":"1 1.5 2"})"_str,
            0.0f,
            30.0f },
        Case {
            R"({"name":"sphererandom","distancemin":-30,"distancemax":0,"directions":"1 1.5 2"})"_str,
            0.0f,
            30.0f },
        Case {
            R"({"name":"sphererandom","distancemin":-30,"distancemax":-10,"directions":"1 1.5 2"})"_str,
            10.0f,
            30.0f },
        Case {
            R"({"name":"sphererandom","distancemin":30,"distancemax":10,"directions":"1 1.5 2"})"_str,
            10.0f,
            30.0f },
        Case {
            R"({"name":"sphererandom","distancemin":10,"distancemax":30,"directions":"1 1.5 2"})"_str,
            10.0f,
            30.0f },
        Case {
            R"({"name":"sphererandom","distancemin":30,"distancemax":30,"directions":"1 1.5 2"})"_str,
            30.0f,
            30.0f },
        Case {
            R"({"name":"sphererandom","distancemin":0,"distancemax":0,"directions":"1 1.5 2"})"_str,
            0.0f,
            0.0f },
        Case {
            R"({"name":"sphererandom","distancemin":-10,"distancemax":30,"directions":"1 1.5 2"})"_str,
            0.0f,
            30.0f },
        Case {
            R"({"name":"sphererandom","distancemin":0,"distancemax":-30,"directions":"1 1.5 0"})"_str,
            0.0f,
            30.0f },
        Case {
            R"({"name":"sphererandom","distancemin":0,"distancemax":-30,"directions":"1 0 0"})"_str,
            0.0f,
            30.0f },
    };
    const Eigen::Vector3f origin { 7.0f, 11.0f, 13.0f };
    for (const auto& value : cases) {
        owe::wpscene::Emitter emitter;
        ASSERT_TRUE(emitter.FromJson(owe::ParseJson(value.emitter).unwrap()));
        emitter.instantaneous = u32(128);
        emitter.origin        = { origin.x(), origin.y(), origin.z() };
        emitter.speedmin = emitter.speedmax = 0.5f;
        owe::Scene             scene;
        owe::ParticleSubSystem subsystem(scene,
                                         owe::SceneRef<owe::SceneMesh>::make(),
                                         u32(128),
                                         f64(1.0),
                                         u32(1),
                                         f64(1.0),
                                         owe::ParticleSubSystem::SpawnType::STATIC,
                                         owe::ParticleAnimationSpec {});
        subsystem.AddInitializer(owe::ParticleParser::GenInitializer(
            owe::ParseJson(R"({"name":"lifetimerandom","min":10,"max":10})"_str).unwrap(), u32(1)));
        subsystem.AddEmitter(owe::ParticleParser::GenEmitter(emitter, subsystem, usize()));
        subsystem.Finalize();
        subsystem.Tick(f64(), false);
        auto& storage    = subsystem.System().Instance(usize()).Storage();
        auto  positions  = storage.Values(subsystem.Attributes().position);
        auto  velocities = storage.Values(subsystem.Attributes().velocity);
        ASSERT_EQ(positions.len(), usize(128));
        Eigen::Vector3f spread = Eigen::Vector3f::Zero();
        for (usize index {}; index < positions.len(); ++index) {
            Eigen::Vector3f offset     = positions[index] - origin;
            Eigen::Vector3f normalized = offset;
            for (usize axis {}; axis < usize(3); ++axis) {
                auto component = axis.to_primitive();
                if (emitter.directions[axis] == 0.0f) {
                    EXPECT_FLOAT_EQ(offset[component], 0.0f);
                } else {
                    normalized[component] /= emitter.directions[axis];
                }
            }
            EXPECT_TRUE(positions[index].allFinite());
            EXPECT_TRUE(velocities[index].allFinite());
            EXPECT_GE(normalized.norm(), value.minimum - 1e-4f);
            EXPECT_LE(normalized.norm(), value.maximum + 1e-4f);
            if (offset.squaredNorm() > 1e-8f) {
                EXPECT_TRUE(velocities[index].isApprox(0.5f * offset.normalized(), 1e-4f));
            } else {
                EXPECT_TRUE(velocities[index].isZero());
            }
            spread = spread.cwiseMax(offset.cwiseAbs());
        }
        if (value.maximum > 0.0f) {
            for (usize axis {}; axis < usize(3); ++axis) {
                if (emitter.directions[axis] != 0.0f) EXPECT_GT(spread[axis.to_primitive()], 1.0f);
            }
        }
    }
}

TEST(ParticleSubSystem, PlaybackResetClearsAndRestartsIndependentStorage) {
    owe::Scene             scene;
    auto                   mesh = owe::SceneRef<owe::SceneMesh>::make();
    owe::ParticleSubSystem subsystem(scene,
                                     mesh.clone(),
                                     u32(4),
                                     f64(1.0),
                                     u32(1),
                                     f64(1.0),
                                     owe::ParticleSubSystem::SpawnType::STATIC,
                                     owe::ParticleAnimationSpec {});
    auto                   playback = rstd::sync::Arc<owe::ParticlePlaybackState>::make();
    subsystem.SetPlaybackState(playback.clone());
    subsystem.AddInitializer(owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"lifetimerandom","min":10,"max":10})"_str).unwrap(), u32(4)));
    subsystem.AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(
        owe::SphereEmitterProgram(subsystem.SpawnPipeline(),
                                  owe::ParticleSphereEmitterArgs {
                                      .directions    = { 1.0f, 1.0f, 0.0f },
                                      .instantaneous = u32(1),
                                  },
                                  usize())));
    subsystem.Finalize();
    subsystem.Tick(f64(1.0 / 60.0), false);
    ASSERT_EQ(subsystem.System().InstanceCount(), usize(1));
    EXPECT_GT(subsystem.System().Instance(usize()).Storage().Len(), usize());

    playback->playing.store(false, rstd::sync::atomic::Ordering::Release);
    playback->reset_sequence.fetch_add(u32(1), rstd::sync::atomic::Ordering::AcqRel);
    subsystem.Tick(f64(1.0 / 60.0), false);
    EXPECT_EQ(subsystem.System().Instance(usize()).Storage().Len(), usize());

    playback->playing.store(true, rstd::sync::atomic::Ordering::Release);
    playback->reset_sequence.fetch_add(u32(1), rstd::sync::atomic::Ordering::AcqRel);
    subsystem.Tick(f64(1.0 / 60.0), false);
    EXPECT_GT(subsystem.System().Instance(usize()).Storage().Len(), usize());
}

TEST(ParticleSubSystem, CursorEmittersRunWhileStationaryAndStopOutsideTheOutput) {
    for (auto name : { "sphererandom"_str, "boxrandom"_str }) {
        owe::Scene scene;
        scene.SetPointerPosition({ 0.25f, 0.5f });
        auto subsystem                                    = MakeTimedParticleSubsystem(scene, name);
        subsystem->ControlpointsMut()[usize()].link_mouse = true;
        auto owner                                        = owe::SceneRef<owe::SceneNode>::make();
        subsystem->SetOwnerNode(owner.as_ptr());

        // No pointer has entered this output yet.
        subsystem->Tick(f64(1.0 / 64.0), false);
        EXPECT_EQ(LiveParticleCount(*subsystem), usize());
        scene.SetPointerInWindow(true);
        subsystem->Tick(f64(1.0 / 64.0), false);
        ASSERT_EQ(LiveParticleCount(*subsystem), usize(1));

        // A stationary pointer keeps emitting, including above other windows.
        for (int i = 0; i < 10; ++i) {
            scene.SetPointerPosition({ 0.25f, 0.5f });
            owner->SetTranslate({ static_cast<float>(i), 0.0f, 0.0f });
            subsystem->Tick(f64(1.0 / 64.0), false);
            EXPECT_EQ(LiveParticleCount(*subsystem), usize(static_cast<rstd::size_t>(i + 2)));
        }
        // Leaving stops emission while existing particles continue to age.
        scene.SetPointerInWindow(false);
        subsystem->Tick(f64(1.0 / 64.0), false);
        EXPECT_EQ(LiveParticleCount(*subsystem), usize(11));
        for (int i = 0; i < 256; ++i) subsystem->Tick(f64(1.0 / 64.0), false);
        EXPECT_EQ(LiveParticleCount(*subsystem), usize());
        // Re-entering at the same coordinates restarts without a backlog.
        scene.SetPointerInWindow(true);
        subsystem->Tick(f64(1.0 / 64.0), false);
        EXPECT_EQ(LiveParticleCount(*subsystem), usize(1));
        subsystem->Tick(f64(1.0 / 64.0), false);
        EXPECT_EQ(LiveParticleCount(*subsystem), usize(2));
    }
}

TEST(ParticleSubSystem, MouseForceControlpointsDoNotStopIndependentEmitters) {
    for (auto name : { "sphererandom"_str, "boxrandom"_str }) {
        owe::Scene scene;
        auto       subsystem = MakeTimedParticleSubsystem(scene, name);
        // Dust can react to the cursor at point 1 while emitting from point 0.
        subsystem->ControlpointsMut()[usize(1)].link_mouse = true;
        subsystem->Tick(f64(1.0 / 64.0), false);
        EXPECT_EQ(LiveParticleCount(*subsystem), usize(1));
        subsystem->Tick(f64(1.0 / 64.0), false);
        EXPECT_EQ(LiveParticleCount(*subsystem), usize(2));
    }
}

TEST(ParticleSubSystem, ExplicitCursorParticleEmissionsWorkOutsideTheOutput) {
    for (auto name : { "sphererandom"_str, "boxrandom"_str }) {
        owe::Scene scene;
        auto       subsystem = MakeTimedParticleSubsystem(scene, name, i32(2));
        subsystem->ControlpointsMut()[usize(2)].link_mouse = true;
        auto playback = rstd::sync::Arc<owe::ParticlePlaybackState>::make();
        subsystem->SetPlaybackState(playback.clone());
        subsystem->Tick(f64(1.0 / 64.0), false);
        EXPECT_EQ(LiveParticleCount(*subsystem), usize());
        playback->pending_emit_count.store(u32(3));
        subsystem->Tick(f64(1.0 / 64.0), false);
        EXPECT_EQ(LiveParticleCount(*subsystem), usize(3));
        subsystem->Tick(f64(1.0 / 64.0), false);
        EXPECT_EQ(LiveParticleCount(*subsystem), usize(3));
    }
}

TEST(ParticleSubSystem, CursorEmitterDurationElapsesOutsideTheOutput) {
    for (auto name : { "sphererandom"_str, "boxrandom"_str }) {
        owe::Scene scene;
        scene.SetPointerPosition({ 0.25f, 0.5f });
        auto subsystem = MakeTimedParticleSubsystem(scene, name, i32(), 0.125f);
        subsystem->ControlpointsMut()[usize()].link_mouse = true;
        subsystem->Tick(f64(0.25), false);
        scene.SetPointerInWindow(true);
        subsystem->Tick(f64(1.0 / 64.0), false);
        EXPECT_EQ(LiveParticleCount(*subsystem), usize());
    }
}

TEST(ParticleSubSystem, WorldSpaceEmitterOriginDoesNotInheritOwnerBasis) {
    for (auto name : { "sphererandom"_str, "boxrandom"_str }) {
        for (bool world_space : { false, true }) {
            owe::Scene             scene;
            owe::ParticleSubSystem subsystem(scene,
                                             owe::SceneRef<owe::SceneMesh>::make(),
                                             u32(1),
                                             f64(1.0),
                                             u32(1),
                                             f64(1.0),
                                             owe::ParticleSubSystem::SpawnType::STATIC,
                                             {},
                                             {},
                                             u32(),
                                             f64(),
                                             f64(),
                                             world_space);
            auto                   owner =
                owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 1000.0f, 1000.0f, 0.0f },
                                                    Eigen::Vector3f { 2.0f, 3.0f, 1.0f },
                                                    Eigen::Vector3f { 0.0f, 0.0f, 1.5707963f });
            subsystem.SetOwnerNode(owner.as_ptr());
            subsystem.ControlpointsMut()[usize(1)].base_offset = { 4.0, -7.0, 0.0 };

            owe::wpscene::Emitter emitter;
            emitter.name          = String::make(name);
            emitter.origin        = { 100.0f, 50.0f, 0.0f };
            emitter.directions    = { 1.0f, 0.0f, 0.0f };
            emitter.distancemin   = { 5.0f, 0.0f, 0.0f };
            emitter.distancemax   = emitter.distancemin;
            emitter.sign          = { i32(1), i32(), i32() };
            emitter.controlpoint  = i32(1);
            emitter.instantaneous = u32(1);
            subsystem.AddEmitter(owe::ParticleParser::GenEmitter(emitter, subsystem, usize()));
            subsystem.Finalize();
            subsystem.Tick(f64(), false);

            ASSERT_EQ(LiveParticleCount(subsystem), usize(1));
            const auto& position =
                subsystem.System().Instance(usize()).Binding().Read().Positions()[usize()];
            const Eigen::Vector3f expected = world_space
                                                 ? Eigen::Vector3f { 1121.0f, 1068.0f, 0.0f }
                                                 : Eigen::Vector3f { 109.0f, 43.0f, 0.0f };
            EXPECT_TRUE(position.isApprox(expected));
        }
    }
}

TEST(ParticleSubSystem, ConvertsWorldSpaceFollowAnchorsIntoChildLocalSpace) {
    owe::Scene scene;
    auto parent_node = owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 100.0f, 200.0f, 0.0f },
                                                           Eigen::Vector3f { 2.0f, 3.0f, 1.0f },
                                                           Eigen::Vector3f::Zero());
    auto child_node  = owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 10.0f, -20.0f, 0.0f },
                                                           Eigen::Vector3f { 0.5f, 2.0f, 1.0f },
                                                           Eigen::Vector3f::Zero());
    parent_node->AppendChild(child_node.clone());

    owe::ParticleSubSystem parent(scene,
                                  owe::SceneRef<owe::SceneMesh>::make(),
                                  u32(1),
                                  f64(),
                                  u32(1),
                                  f64(1.0),
                                  owe::ParticleSubSystem::SpawnType::STATIC,
                                  owe::ParticleAnimationSpec {},
                                  {},
                                  u32(),
                                  f64(),
                                  f64(),
                                  true);
    parent.SetOwnerNode(parent_node.as_ptr());
    parent.AddInitializer(owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"lifetimerandom","min":10,"max":10})"_str).unwrap(), u32(1)));
    parent.AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(
        owe::SphereEmitterProgram(parent.SpawnPipeline(),
                                  owe::ParticleSphereEmitterArgs {
                                      .origin        = { 5.0f, 6.0f, 0.0f },
                                      .instantaneous = u32(1),
                                  },
                                  usize())));

    auto child = Box<owe::ParticleSubSystem>::make(scene,
                                                   owe::SceneRef<owe::SceneMesh>::make(),
                                                   u32(1),
                                                   f64(),
                                                   u32(1),
                                                   f64(1.0),
                                                   owe::ParticleSubSystem::SpawnType::EVENT_FOLLOW,
                                                   owe::ParticleAnimationSpec {});
    child->SetOwnerNode(child_node.as_ptr());
    child->Finalize();
    auto* child_system = child.get();
    parent.AddChild(rstd::move(child));
    parent.Finalize();

    parent.Tick(f64(), false);

    ASSERT_EQ(parent.System().InstanceCount(), usize(1));
    ASSERT_EQ(child_system->System().InstanceCount(), usize(1));
    auto parent_position = parent.System().Instance(usize()).Binding().Read().Positions()[usize()];
    auto child_anchor    = child_system->InstanceState(usize()).bounded.position;
    EXPECT_TRUE(child_anchor.allFinite());
    child_node->UpdateTrans();
    Eigen::Vector4d resolved =
        child_node->ModelTrans() *
        Eigen::Vector4d(child_anchor.x(), child_anchor.y(), child_anchor.z(), 1.0);
    EXPECT_TRUE(resolved.head<3>().cast<float>().isApprox(parent_position));
}

TEST(ParticleSubSystem, FollowDetachesBeforeAnExpiredSlotIsReused) {
    using SpawnType = owe::ParticleSubSystem::SpawnType;
    owe::Scene             scene;
    owe::ParticleSubSystem parent(scene,
                                  owe::SceneRef<owe::SceneMesh>::make(),
                                  u32(1),
                                  f64(1.0),
                                  u32(1),
                                  f64(1.0),
                                  SpawnType::STATIC,
                                  owe::ParticleAnimationSpec {});
    parent.AddInitializer(owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"lifetimerandom","min":0.25,"max":0.25})"_str).unwrap(), u32(1)));
    parent.AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(owe::SphereEmitterProgram(
        parent.SpawnPipeline(), { .emit_speed = 8.0f, .instantaneous = u32(1) }, usize())));

    auto child = Box<owe::ParticleSubSystem>::make(scene,
                                                   owe::SceneRef<owe::SceneMesh>::make(),
                                                   u32(1),
                                                   f64(1.0),
                                                   u32(2),
                                                   f64(1.0),
                                                   SpawnType::EVENT_FOLLOW,
                                                   owe::ParticleAnimationSpec {});
    child->AddInitializer(owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"lifetimerandom","min":10,"max":10})"_str).unwrap(), u32(1)));
    child->AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(
        owe::SphereEmitterProgram(child->SpawnPipeline(), { .instantaneous = u32(1) }, usize())));
    child->Finalize();
    auto* follow = child.get();
    parent.AddChild(rstd::move(child));
    parent.Finalize();

    parent.Tick(f64(), false);
    ASSERT_EQ(follow->System().InstanceCount(), usize(1));
    auto& storage = parent.System().Instance(usize()).Storage();
    auto  attrs   = parent.Attributes();
    ASSERT_EQ(storage.Len(), usize(1));
    auto state = storage.Values(storage.SlotStateKey())[usize()];
    EXPECT_FLOAT_EQ(storage.Values(attrs.age)[usize()], 0.0f);
    parent.Tick(f64(0.25), false);
    EXPECT_FLOAT_EQ(storage.Values(attrs.age)[usize()], 0.25f);
    EXPECT_EQ(storage.Values(storage.SlotStateKey())[usize()].spawn_sequence, state.spawn_sequence);
    EXPECT_FALSE(follow->InstanceState(usize()).death);

    parent.Tick(f64(0.125), false);
    EXPECT_EQ(storage.Len(), usize(1));
    EXPECT_FLOAT_EQ(storage.Values(attrs.age)[usize()], 0.0f);
    EXPECT_NE(storage.Values(storage.SlotStateKey())[usize()].spawn_sequence, state.spawn_sequence);
    ASSERT_EQ(follow->System().InstanceCount(), usize(2));
    EXPECT_TRUE(follow->InstanceState(usize()).death);
    EXPECT_EQ(follow->InstanceState(usize()).bounded.particle_index, isize(-1));
    EXPECT_EQ(follow->System().Instance(usize()).ActiveSlots().len(), usize(1));
    EXPECT_FALSE(follow->InstanceState(usize(1)).death);
    EXPECT_EQ(follow->InstanceState(usize(1)).bounded.particle_index, isize());
}

TEST(ParticleInstanceOverride, TracksProvidedControlpoints) {
    auto json = owe::ParseJson(R"({"size":2,"controlpoint1":"120 240 0"})"_str).unwrap();
    owe::wpscene::ParticleInstanceoverride override;

    ASSERT_TRUE(override.FromJosn(json));
    EXPECT_TRUE(override.controlpoint[usize(0)].is_none());
    ASSERT_TRUE(override.controlpoint[usize(1)].is_some());
    EXPECT_FLOAT_EQ((*override.controlpoint[usize(1)])[usize(0)], 120.0f);
    EXPECT_FLOAT_EQ((*override.controlpoint[usize(1)])[usize(1)], 240.0f);
    EXPECT_TRUE(override.controlpoint[usize(2)].is_none());
}

TEST(ParticleInstanceModifiers, SharesStateAndFiltersDisabledOverrides) {
    auto state        = owe::SceneRef<owe::wpscene::ParticleInstanceoverride>::make();
    state->enabled    = true;
    state->overColorn = true;
    state->colorn     = { 0.25f, 0.5f, 0.75f };
    state->count      = 2.0f;
    state->lifetime   = 3.0f;
    state->rate       = 4.0f;
    state->size       = 5.0f;
    state->speed      = 6.0f;

    owe::ParticleInstanceModifiers filtered(
        state.clone(), owe::wpscene::Particle::EFlags { 248 }, false);
    EXPECT_TRUE(filtered.Enabled());
    EXPECT_FLOAT_EQ(filtered.Count(), 1.0f);
    EXPECT_FLOAT_EQ(filtered.Lifetime(), 1.0f);
    EXPECT_FLOAT_EQ(filtered.Rate(), 4.0f);
    EXPECT_FLOAT_EQ(filtered.Size(), 1.0f);
    EXPECT_FLOAT_EQ(filtered.Speed(), 1.0f);
    EXPECT_FALSE(filtered.HasColorOverride());
    EXPECT_FALSE(filtered.ControlpointsEnabled());

    owe::ParticleInstanceModifiers unfiltered(
        state.clone(), owe::wpscene::Particle::EFlags { 0 }, true);
    state->size = 7.0f;
    EXPECT_FLOAT_EQ(unfiltered.Size(), 7.0f);
    EXPECT_TRUE(unfiltered.HasColorOverride());
    EXPECT_TRUE(unfiltered.ControlpointsEnabled());
}

TEST(ParticleInstanceModifiers, PreservesNormalizedSpawnColors) {
    for (bool legacy : { false, true }) {
        owe::Scene scene;
        auto       state  = owe::SceneRef<owe::wpscene::ParticleInstanceoverride>::make();
        state->enabled    = true;
        state->overColor  = legacy;
        state->overColorn = ! legacy;
        state->color      = { 127.5f, 63.75f, 31.875f };
        state->colorn     = { 0.5f, 0.25f, 0.125f };
        owe::ParticleSubSystem subsystem(scene,
                                         owe::SceneRef<owe::SceneMesh>::make(),
                                         u32(2),
                                         f64(1.0),
                                         u32(1),
                                         f64(1.0),
                                         owe::ParticleSubSystem::SpawnType::STATIC,
                                         owe::ParticleAnimationSpec {});
        subsystem.AddInitializer(owe::ParticleParser::GenInitializer(
            owe::ParseJson(R"({"name":"lifetimerandom","min":10,"max":10})"_str).unwrap(), u32(1)));
        subsystem.AddInitializer(owe::ParticleParser::GenOverride(owe::ParticleInstanceModifiers(
            state.clone(), owe::wpscene::Particle::EFlags { 0 }, true)));
        subsystem.AddEmitter(
            Box<dyn<particle::ParticleEmitterProgram>>::make(owe::SphereEmitterProgram(
                subsystem.SpawnPipeline(),
                owe::ParticleSphereEmitterArgs { .emit_speed = 1.0f, .instantaneous = u32(1) },
                usize())));
        subsystem.Finalize();
        subsystem.Tick(f64(), false);
        state->color  = { 63.75f, 127.5f, 191.25f };
        state->colorn = { 0.25f, 0.5f, 0.75f };
        subsystem.Tick(f64(1.0), false);
        auto& storage = subsystem.System().Instance(usize()).Storage();
        auto  colors  = storage.Values(subsystem.Attributes().color);
        auto  initial = storage.Values(subsystem.Attributes().initial_color);
        ASSERT_EQ(colors.len(), usize(2));
        auto states = subsystem.System().Instance(usize()).Binding().Read().States();
        for (usize index {}; index < colors.len(); ++index) {
            const auto expected = states[index].spawn_sequence == u64()
                                      ? Eigen::Vector3f { 0.5f, 0.25f, 0.125f }
                                      : Eigen::Vector3f { 0.25f, 0.5f, 0.75f };
            EXPECT_TRUE(colors[index].isApprox(expected));
            EXPECT_TRUE(initial[index].isApprox(expected));
        }
    }
}

TEST(ParticleSubSystem, ResolvesControlpointOverridesInTheirAuthoredSpace) {
    owe::Scene             scene;
    auto                   mesh = owe::SceneRef<owe::SceneMesh>::make();
    owe::ParticleSubSystem subsystem(scene,
                                     mesh.clone(),
                                     u32(1),
                                     f64(),
                                     u32(1),
                                     f64(1.0),
                                     owe::ParticleSubSystem::SpawnType::STATIC,
                                     owe::ParticleAnimationSpec {});

    auto points                  = subsystem.ControlpointsMut();
    points[usize(1)].base_offset = Eigen::Vector3d { 0.0, -450.0, 0.0 };
    points[usize(1)].worldspace  = true;
    points[usize(2)].base_offset = Eigen::Vector3d { 3.0, 4.0, 0.0 };
    points[usize(2)].worldspace  = true;
    points[usize(3)].base_offset = Eigen::Vector3d { 1.0, 2.0, 0.0 };

    auto owner    = owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 100.0f, 200.0f, 0.0f },
                                                        Eigen::Vector3f { 2.0f, 4.0f, 1.0f },
                                                        Eigen::Vector3f::Zero());
    auto override = owe::SceneRef<owe::wpscene::ParticleInstanceoverride>::make();
    override->enabled                = true;
    override->controlpoint[usize(1)] = Some(rstd::array<float, 3> { 120.0f, 240.0f, 0.0f });
    override->controlpoint[usize(3)] = Some(rstd::array<float, 3> { 3.0f, 4.0f, 0.0f });
    subsystem.SetOwnerNode(owner.as_ptr());
    subsystem.SetInstanceModifiers(owe::ParticleInstanceModifiers(
        override.clone(), owe::wpscene::Particle::EFlags { 0 }, true));
    subsystem.Finalize();
    subsystem.Tick(f64(), false);

    auto resolved = subsystem.Controlpoints();
    EXPECT_TRUE(resolved[usize(1)].offset.isApprox(Eigen::Vector3d { 10.0, 10.0, 0.0 }));
    EXPECT_TRUE(resolved[usize(2)].offset.isApprox(Eigen::Vector3d { 3.0, 4.0, 0.0 }));
    EXPECT_TRUE(resolved[usize(3)].offset.isApprox(Eigen::Vector3d { 3.0, 4.0, 0.0 }));

    override->controlpoint[usize(3)] = Some(rstd::array<float, 3> { 0.0f, 0.0f, 0.0f });
    subsystem.Tick(f64(), false);
    EXPECT_TRUE(subsystem.Controlpoints()[usize(3)].offset.isZero());

    override->controlpoint[usize(3)] = None();
    subsystem.Tick(f64(), false);
    EXPECT_TRUE(
        subsystem.Controlpoints()[usize(3)].offset.isApprox(Eigen::Vector3d { 1.0, 2.0, 0.0 }));
}

TEST(ParticleSubSystem, ResolvesWorldSpaceControlpointsForSimulation) {
    owe::Scene             scene;
    auto                   mesh = owe::SceneRef<owe::SceneMesh>::make();
    owe::ParticleSubSystem subsystem(scene,
                                     mesh.clone(),
                                     u32(1),
                                     f64(),
                                     u32(1),
                                     f64(1.0),
                                     owe::ParticleSubSystem::SpawnType::STATIC,
                                     owe::ParticleAnimationSpec {},
                                     {},
                                     u32(),
                                     f64(),
                                     f64(),
                                     true);
    auto owner = owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 100.0f, 200.0f, 0.0f },
                                                     Eigen::Vector3f { 2.0f, 4.0f, 1.0f },
                                                     Eigen::Vector3f::Zero());
    subsystem.SetOwnerNode(owner.as_ptr());
    subsystem.ControlpointsMut()[usize(1)].base_offset = Eigen::Vector3d { 3.0, 4.0, 0.0 };
    subsystem.Finalize();
    subsystem.Tick(f64(), false);

    auto resolved = subsystem.SimulationControlpoint(usize(1));
    EXPECT_TRUE(resolved.center.isApprox(Eigen::Vector3d { 106.0, 216.0, 0.0 }));
    Eigen::Matrix3d expected_basis = Eigen::Vector3d { 2.0, 4.0, 1.0 }.asDiagonal();
    EXPECT_TRUE(resolved.basis.isApprox(expected_basis));
}

TEST(ParticleSubSystem, AppliesVortexAroundWorldSpaceOwner) {
    owe::Scene             scene;
    auto                   mesh = owe::SceneRef<owe::SceneMesh>::make();
    owe::ParticleSubSystem subsystem(scene,
                                     mesh.clone(),
                                     u32(1),
                                     f64(),
                                     u32(1),
                                     f64(1.0),
                                     owe::ParticleSubSystem::SpawnType::STATIC,
                                     owe::ParticleAnimationSpec {},
                                     {},
                                     u32(),
                                     f64(),
                                     f64(),
                                     true);
    auto owner    = owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 1000.0f, 800.0f, 0.0f },
                                                        Eigen::Vector3f::Ones(),
                                                        Eigen::Vector3f::Zero());
    auto override = owe::SceneRef<owe::wpscene::ParticleInstanceoverride>::make();
    override->enabled                     = true;
    override->controlpointangle[usize(1)] = rstd::array<float, 3> { 1.57079632679f, 0.0f, 0.0f };
    subsystem.SetOwnerNode(owner.as_ptr());
    auto modifiers = owe::ParticleInstanceModifiers(
        override.clone(), owe::wpscene::Particle::EFlags { 0 }, true);
    subsystem.SetInstanceModifiers(modifiers.Clone());
    subsystem.AddInitializer(owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"lifetimerandom","min":10,"max":10})"_str).unwrap(), u32(1)));
    subsystem.AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(
        owe::BoxEmitterProgram(subsystem.SpawnPipeline(),
                               owe::ParticleBoxEmitterArgs {
                                   .origin        = { 200.0f, 0.0f, 0.0f },
                                   .instantaneous = u32(1),
                               },
                               usize())));
    subsystem.AddOperator(
        owe::ParticleParser::GenOperator(owe::ParseJson(R"({"name":"movement"})"_str).unwrap(),
                                         modifiers.Clone(),
                                         subsystem,
                                         usize()));
    subsystem.AddOperator(owe::ParticleParser::GenOperator(
        owe::ParseJson(
            R"({"name":"vortex_v2","controlpoint":1,"flags":2,"ringpulldistance":250,"ringradius":256,"ringwidth":5,"speedinner":0,"speedouter":2500})"_str)
            .unwrap(),
        modifiers.Clone(),
        subsystem,
        usize(1)));
    subsystem.Finalize();
    subsystem.Tick(f64(1.0 / 60.0), false);
    subsystem.Tick(f64(1.0 / 60.0), false);

    auto positions = subsystem.System().Instance(usize()).Binding().Read().Positions();
    ASSERT_EQ(positions.len(), usize(1));
    EXPECT_GT(std::abs(positions[usize()].z()), 0.01f);
}

TEST(ParticleSubSystem, MovementDragDoesNotReverseVelocityAtHighRate) {
    owe::Scene             scene;
    owe::ParticleSubSystem subsystem(scene,
                                     owe::SceneRef<owe::SceneMesh>::make(),
                                     u32(1),
                                     f64(30.0),
                                     u32(1),
                                     f64(1.0),
                                     owe::ParticleSubSystem::SpawnType::STATIC,
                                     owe::ParticleAnimationSpec {});
    subsystem.AddInitializer(owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"lifetimerandom","min":10,"max":10})"_str).unwrap(), u32(1)));
    subsystem.AddInitializer(owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"velocityrandom","min":"10 0 0","max":"10 0 0"})"_str).unwrap(),
        u32(1)));
    subsystem.AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(
        owe::BoxEmitterProgram(subsystem.SpawnPipeline(),
                               owe::ParticleBoxEmitterArgs { .instantaneous = u32(1) },
                               usize())));
    subsystem.AddOperator(owe::ParticleParser::GenOperator(
        owe::ParseJson(R"({"name":"movement","drag":5,"gravity":"0 2 0"})"_str).unwrap(),
        owe::ParticleInstanceModifiers(
            owe::SceneRef<owe::wpscene::ParticleInstanceoverride>::make(),
            owe::wpscene::Particle::EFlags { 0 },
            false),
        subsystem,
        usize()));
    subsystem.Finalize();
    subsystem.Tick(f64(1.0 / 30.0), false);

    auto& storage  = subsystem.System().Instance(usize()).Storage();
    auto  position = storage.Values(subsystem.Attributes().position)[usize()];
    auto  velocity = storage.Values(subsystem.Attributes().velocity)[usize()];
    EXPECT_FLOAT_EQ(position.x(), 10.0f);
    EXPECT_FLOAT_EQ(position.y(), 2.0f);
    EXPECT_GE(velocity.x(), 0.0f);
    EXPECT_LT(velocity.x(), 0.00001f);

    subsystem.Tick(f64(1.0 / 30.0), false);
    position = storage.Values(subsystem.Attributes().position)[usize()];
    EXPECT_NEAR(position.x(), 10.0f, 0.00001f);
    EXPECT_NEAR(position.y(), 4.0f, 0.00001f);
}

TEST(ParticleSubSystem, ContinuousKernelsHandleHolesAndScalarTail) {
    owe::Scene             scene;
    owe::ParticleSubSystem subsystem(scene,
                                     owe::SceneRef<owe::SceneMesh>::make(),
                                     u32(9),
                                     f64(1.0),
                                     u32(1),
                                     f64(1.0),
                                     owe::ParticleSubSystem::SpawnType::STATIC,
                                     owe::ParticleAnimationSpec {});
    subsystem.AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(owe::SphereEmitterProgram(
        subsystem.SpawnPipeline(), { .instantaneous = u32(9) }, usize())));
    owe::ParticleInstanceModifiers modifiers(
        owe::SceneRef<owe::wpscene::ParticleInstanceoverride>::make(),
        owe::wpscene::Particle::EFlags { 0 },
        false);
    subsystem.AddOperator(owe::ParticleParser::GenOperator(
        owe::ParseJson(R"({"name":"movement","drag":0.5,"gravity":"2 4 6"})"_str).unwrap(),
        modifiers.Clone(),
        subsystem,
        usize()));
    subsystem.AddOperator(owe::ParticleParser::GenOperator(
        owe::ParseJson(R"({"name":"alphafade","fadeintime":0.5,"fadeouttime":0.75})"_str).unwrap(),
        modifiers.Clone(),
        subsystem,
        usize(1)));
    subsystem.Finalize();
    subsystem.Tick(f64(), false);
    auto& instance = subsystem.System().Instance(usize());
    auto& storage  = instance.Storage();
    auto  attrs    = subsystem.Attributes();
    ASSERT_EQ(storage.Len(), usize(9));
    EXPECT_NE(attrs.alpha.id, attrs.initial_alpha.id);
    EXPECT_EQ(attrs.color.id, attrs.initial_color.id);
    storage.ReleaseSlot(particle::ParticleSlot { usize(1) });
    storage.ReleaseSlot(particle::ParticleSlot { usize(6) });
    for (auto slot : instance.ActiveSlots()) {
        float coord = static_cast<float>(slot.index.to_primitive());
        storage.ValuesMut(attrs.position).Set(slot.index, { coord, coord + 1.0f, coord + 2.0f });
        storage.ValuesMut(attrs.velocity).Set(slot.index, { 1.0f, 2.0f, 3.0f });
    }

    subsystem.Tick(f64(0.125), false);
    ASSERT_EQ(instance.ActiveSlots().len(), usize(7));
    const Eigen::Vector3f velocity { 1.25f, 2.5f, 3.75f };
    const float           retention = 1.0f - 0.0625f * f32(0.2f).powf(f32(0.7f)).to_primitive();
    for (auto slot : instance.ActiveSlots()) {
        float                 coord = static_cast<float>(slot.index.to_primitive());
        const Eigen::Vector3f start { coord, coord + 1.0f, coord + 2.0f };
        EXPECT_TRUE(storage.Values(attrs.position)[slot.index].isApprox(start + velocity * 0.125f));
        EXPECT_TRUE(storage.Values(attrs.velocity)[slot.index].isApprox(velocity * retention));
        EXPECT_FLOAT_EQ(storage.Values(attrs.age)[slot.index], 0.125f);
        EXPECT_NEAR(storage.Values(attrs.alpha)[slot.index], 0.25f, 1e-6f);
    }
}

TEST(ParticleSubSystem, SelectsFixedWarmupStepsByCapacity) {
    auto simulate = [](u32 max_count) {
        owe::Scene             scene;
        Vec<f64>               steps;
        owe::ParticleSubSystem subsystem(scene,
                                         owe::SceneRef<owe::SceneMesh>::make(),
                                         max_count,
                                         f64(1.0),
                                         u32(1),
                                         f64(1.0),
                                         owe::ParticleSubSystem::SpawnType::STATIC,
                                         owe::ParticleAnimationSpec {},
                                         {},
                                         u32(),
                                         f64(),
                                         f64(50.0));
        subsystem.AddOperator(
            Box<dyn<particle::ParticleUpdateProgram>>::make(TraceParticleSteps { &steps }));
        subsystem.Finalize();
        subsystem.Tick(f64(0.03), false);
        return steps;
    };

    auto small = simulate(u32(499));
    ASSERT_EQ(small.len(), usize(1002));
    EXPECT_FLOAT_EQ(small[usize(1000)].to_primitive(), 0.05f);
    EXPECT_EQ(small[usize(1001)], f64(0.03));

    auto large = simulate(u32(500));
    ASSERT_EQ(large.len(), usize(251));
    EXPECT_FLOAT_EQ(large[usize(249)].to_primitive(), 0.2f);
    EXPECT_EQ(large[usize(250)], f64(0.03));
}

TEST(ParticleSubSystem, StartsRopeHistoryAtWarmedPosition) {
    owe::Scene             scene;
    owe::ParticleSubSystem subsystem(scene,
                                     owe::SceneRef<owe::SceneMesh>::make(),
                                     u32(1),
                                     f64(1.0),
                                     u32(1),
                                     f64(1.0),
                                     owe::ParticleSubSystem::SpawnType::STATIC,
                                     owe::ParticleAnimationSpec {},
                                     {},
                                     u32(4),
                                     f64(2.0),
                                     f64(1.0));
    subsystem.AddInitializer(owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"lifetimerandom","min":10,"max":10})"_str).unwrap(), u32(1)));
    subsystem.AddInitializer(owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"velocityrandom","min":"1 0 0","max":"1 0 0"})"_str).unwrap(),
        u32(1)));
    subsystem.AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(
        owe::BoxEmitterProgram(subsystem.SpawnPipeline(),
                               owe::ParticleBoxEmitterArgs { .instantaneous = u32(1) },
                               usize())));
    subsystem.AddOperator(owe::ParticleParser::GenOperator(
        owe::ParseJson(R"({"name":"movement"})"_str).unwrap(),
        owe::ParticleInstanceModifiers(
            owe::SceneRef<owe::wpscene::ParticleInstanceoverride>::make(),
            owe::wpscene::Particle::EFlags { 0 },
            false),
        subsystem,
        usize()));
    subsystem.Finalize();
    subsystem.Tick(f64(0.1), false);

    auto& instance  = subsystem.System().Instance(usize());
    auto  positions = instance.Binding().Read().Positions();
    auto  trail     = instance.Storage().AttributeRef(subsystem.TrailKey().unwrap());
    ASSERT_EQ(positions.len(), usize(1));
    EXPECT_NEAR(positions[usize()].x(), 1.1f, 1e-6f);
    ASSERT_EQ(trail->State(particle::ParticleSlot {}).sample_count, usize(1));
    EXPECT_NEAR(trail->At(particle::ParticleSlot {}, usize(3)).x(), 1.0f, 1e-6f);
}

TEST(ParticleSubSystem, SamplesRopeHistoryOnceWhenAnUpdateSpansMultipleIntervals) {
    owe::Scene             scene;
    auto                   uniforms = owe::SceneRef<owe::ParticleTrailUniformState>::make();
    owe::ParticleSubSystem subsystem(scene,
                                     owe::SceneRef<owe::SceneMesh>::make(),
                                     u32(1),
                                     f64(4.0),
                                     u32(1),
                                     f64(1.0),
                                     owe::ParticleSubSystem::SpawnType::STATIC,
                                     owe::ParticleAnimationSpec {},
                                     {},
                                     u32(4),
                                     f64(0.5),
                                     f64(),
                                     false,
                                     Some(uniforms.clone()));
    subsystem.AddInitializer(owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"lifetimerandom","min":10,"max":10})"_str).unwrap(), u32(1)));
    subsystem.AddInitializer(owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"velocityrandom","min":"1 0 0","max":"1 0 0"})"_str).unwrap(),
        u32(1)));
    subsystem.AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(
        owe::BoxEmitterProgram(subsystem.SpawnPipeline(),
                               owe::ParticleBoxEmitterArgs { .instantaneous = u32(1) },
                               usize())));
    subsystem.AddOperator(owe::ParticleParser::GenOperator(
        owe::ParseJson(R"({"name":"movement"})"_str).unwrap(),
        owe::ParticleInstanceModifiers(
            owe::SceneRef<owe::wpscene::ParticleInstanceoverride>::make(),
            owe::wpscene::Particle::EFlags { 0 },
            false),
        subsystem,
        usize()));
    subsystem.Finalize();
    subsystem.Tick(f64(1.0 / 64.0), false);

    auto& instance = subsystem.System().Instance(usize());
    auto  trail    = instance.Storage().AttributeRef(subsystem.TrailKey().unwrap());
    const particle::ParticleSlot slot {};
    ASSERT_EQ(trail->State(slot).sample_count, usize(1));
    auto       first       = trail->At(slot, usize(3));
    const auto before_move = instance.Binding().Read().Positions()[usize()];

    subsystem.Tick(f64(7.0 / 128.0), false);
    EXPECT_EQ(trail->State(slot).sample_count, usize(2));
    EXPECT_EQ(trail->At(slot, usize(2)), first);
    EXPECT_EQ(trail->At(slot, usize(3)), before_move);
    EXPECT_GT(instance.Binding().Read().Positions()[usize()].x(), before_move.x());
    EXPECT_FLOAT_EQ(uniforms->render_var[usize(2)], 0.0f);

    subsystem.Tick(f64(1.0 / 64.0), false);
    EXPECT_EQ(trail->State(slot).sample_count, usize(2));
    EXPECT_FLOAT_EQ(uniforms->render_var[usize(2)], 0.5f);
    subsystem.Tick(f64(1.0 / 64.0), false);
    EXPECT_EQ(trail->State(slot).sample_count, usize(3));
    EXPECT_FLOAT_EQ(uniforms->render_var[usize(2)], 0.0f);
}

TEST(ParticleSubSystem, AppliesTurbulenceMaskAsAxisWeights) {
    auto simulate = [](ref<str> config, bool orthographic_scene = true) -> Eigen::Vector3f {
        owe::Scene             scene;
        auto                   mesh = owe::SceneRef<owe::SceneMesh>::make();
        owe::ParticleSubSystem subsystem(scene,
                                         mesh.clone(),
                                         u32(1),
                                         f64(1.0),
                                         u32(1),
                                         f64(1.0),
                                         owe::ParticleSubSystem::SpawnType::STATIC,
                                         owe::ParticleAnimationSpec {});
        subsystem.AddInitializer(owe::ParticleParser::GenInitializer(
            owe::ParseJson(R"({"name":"lifetimerandom","min":10,"max":10})"_str).unwrap(), u32(1)));
        subsystem.AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(
            owe::BoxEmitterProgram(subsystem.SpawnPipeline(),
                                   owe::ParticleBoxEmitterArgs {
                                       .origin        = { 31.25f, 73.5f, 17.75f },
                                       .instantaneous = u32(1),
                                   },
                                   usize())));
        subsystem.AddOperator(owe::ParticleParser::GenOperator(
            owe::ParseJson(config).unwrap(),
            owe::ParticleInstanceModifiers(
                owe::SceneRef<owe::wpscene::ParticleInstanceoverride>::make(),
                owe::wpscene::Particle::EFlags { 0 },
                false),
            subsystem,
            usize(),
            orthographic_scene));
        subsystem.Finalize();
        subsystem.Tick(f64(1.0 / 60.0), false);
        subsystem.Tick(f64(1.0 / 60.0), false);
        auto&                        storage = subsystem.System().Instance(usize()).Storage();
        particle::ParticleSlotReader value(storage, particle::ParticleSlot {});
        return value.Read(subsystem.Attributes().velocity);
    };
    auto full =
        simulate(R"({"name":"turbulence","mask":"1 1 1","speedmin":100,"speedmax":100})"_str);
    ASSERT_GT(full.norm(), 0.01f);
    ASSERT_GT(f32(full.y()).abs().to_primitive(), 0.001f);
    auto fractional =
        simulate(R"({"name":"turbulence","mask":"0 0.01 0","speedmin":100,"speedmax":100})"_str);
    EXPECT_FLOAT_EQ(fractional.x(), 0.0f);
    EXPECT_NEAR(fractional.y(), full.y() * 0.01f, 1e-6f);
    EXPECT_FLOAT_EQ(fractional.z(), 0.0f);
    auto scaled =
        simulate(R"({"name":"turbulence","mask":"0.5 2 -1","speedmin":100,"speedmax":100})"_str);
    EXPECT_NEAR(scaled.x(), full.x() * 0.5f, 1e-6f);
    EXPECT_NEAR(scaled.y(), full.y() * 2.0f, 1e-6f);
    EXPECT_NEAR(scaled.z(), -full.z(), 1e-6f);
    auto defaults = simulate(R"({"name":"turbulence","speedmin":100,"speedmax":100})"_str);
    EXPECT_FLOAT_EQ(defaults.x(), full.x());
    EXPECT_FLOAT_EQ(defaults.y(), full.y());
    EXPECT_FLOAT_EQ(defaults.z(), 0.0f);

    constexpr auto speed_only        = R"({"name":"turbulence","speedmin":100,"speedmax":100})"_str;
    auto           perspective       = simulate(speed_only, false);
    auto           explicit_defaults = simulate(
        R"({"name":"turbulence","speedmin":100,"speedmax":100,"timescale":1,"scale":0.5,"mask":"1 1 1"})"_str);
    ASSERT_GT(f32(explicit_defaults.z()).abs().to_primitive(), 0.001f);
    EXPECT_FLOAT_EQ(perspective.x(), explicit_defaults.x());
    EXPECT_FLOAT_EQ(perspective.y(), explicit_defaults.y());
    EXPECT_FLOAT_EQ(perspective.z(), explicit_defaults.z());
}

TEST(ParticleSubSystem, UsesEmitterPeriodLimitForImplicitControlpointSequenceCount) {
    owe::Scene             scene;
    auto                   mesh = owe::SceneRef<owe::SceneMesh>::make();
    owe::ParticleSubSystem subsystem(scene,
                                     mesh.clone(),
                                     u32(4),
                                     f64(),
                                     u32(1),
                                     f64(1.0),
                                     owe::ParticleSubSystem::SpawnType::STATIC,
                                     owe::ParticleAnimationSpec {});

    subsystem.ControlpointsMut()[usize(1)].base_offset = Eigen::Vector3d { 300.0, 0.0, 0.0 };
    subsystem.AddInitializer(owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"lifetimerandom","min":1,"max":1})"_str).unwrap(), u32(4)));
    auto sequence = owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"mapsequencebetweencontrolpoints"})"_str).unwrap(), u32(4));
    ASSERT_EQ(sequence.SequenceCount(), Some(u32(4)));
    subsystem.SetRopeSequenceCount(*sequence.SequenceCount());
    subsystem.AddInitializer(rstd::move(sequence));
    auto explicit_sequence = owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"mapsequencebetweencontrolpoints","count":3})"_str).unwrap(),
        u32(4));
    EXPECT_EQ(explicit_sequence.SequenceCount(), Some(u32(3)));
    EXPECT_EQ(subsystem.RopeSequenceCount(), Some(u32(4)));
    subsystem.AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(
        owe::SphereEmitterProgram(subsystem.SpawnPipeline(),
                                  owe::ParticleSphereEmitterArgs {
                                      .directions    = { 1.0f, 1.0f, 0.0f },
                                      .instantaneous = u32(4),
                                  },
                                  usize())));
    subsystem.Finalize();
    subsystem.Tick(f64(), false);

    auto positions = subsystem.System().Instance(usize()).Binding().Read().Positions();
    ASSERT_EQ(positions.len(), usize(4));
    EXPECT_TRUE(positions[usize()].isApprox(Eigen::Vector3f { 0.0f, 0.0f, 0.0f }));
    EXPECT_TRUE(positions[usize(1)].isApprox(Eigen::Vector3f { 100.0f, 0.0f, 0.0f }));
    EXPECT_TRUE(positions[usize(2)].isApprox(Eigen::Vector3f { 200.0f, 0.0f, 0.0f }));
    EXPECT_TRUE(positions[usize(3)].isApprox(Eigen::Vector3f { 300.0f, 0.0f, 0.0f }));
}

TEST(ParticleSubSystem, MapsParentParticlesIntoStaticChildControlpoints) {
    owe::Scene             scene;
    auto                   parent_mesh = owe::SceneRef<owe::SceneMesh>::make();
    owe::ParticleSubSystem parent(scene,
                                  parent_mesh.clone(),
                                  u32(1),
                                  f64(),
                                  u32(1),
                                  f64(1.0),
                                  owe::ParticleSubSystem::SpawnType::STATIC,
                                  owe::ParticleAnimationSpec {});
    parent.AddInitializer(owe::ParticleParser::GenInitializer(
        owe::ParseJson(R"({"name":"lifetimerandom","min":1,"max":1})"_str).unwrap(), u32(2)));
    parent.AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(
        owe::SphereEmitterProgram(parent.SpawnPipeline(),
                                  owe::ParticleSphereEmitterArgs {
                                      .origin        = { 50.0f, 0.0f, 0.0f },
                                      .instantaneous = u32(1),
                                  },
                                  usize())));

    auto child =
        Box<owe::ParticleSubSystem>::make(scene,
                                          owe::SceneRef<owe::SceneMesh>::make(),
                                          u32(1),
                                          f64(),
                                          u32(1),
                                          f64(1.0),
                                          owe::ParticleSubSystem::SpawnType::STATIC_CONTROLPOINT,
                                          owe::ParticleAnimationSpec {});
    child->SetParentControlpointStartIndex(i32(1));
    child->Finalize();
    auto* child_system = child.get();
    parent.AddChild(rstd::move(child));
    parent.Finalize();

    parent.Tick(f64(1.0 / 60.0), false);

    ASSERT_EQ(child_system->System().InstanceCount(), usize(1));
    EXPECT_TRUE(child_system->Controlpoints()[usize()].offset.isZero());
    EXPECT_TRUE(child_system->Controlpoints()[usize(1)].offset.isApprox(
        Eigen::Vector3d { 50.0, 0.0, 0.0 }));
}

TEST(ParticleSubSystem, ParentOverriddenMouseControlpointKeepsEmittingOutside) {
    for (auto name : { "sphererandom"_str, "boxrandom"_str }) {
        owe::Scene scene;
        scene.SetPointerPosition({ 0.25f, 0.5f });
        ASSERT_FALSE(scene.PointerInWindow());
        owe::ParticleSubSystem parent(scene,
                                      owe::SceneRef<owe::SceneMesh>::make(),
                                      u32(1),
                                      f64(),
                                      u32(1),
                                      f64(1.0),
                                      owe::ParticleSubSystem::SpawnType::STATIC,
                                      owe::ParticleAnimationSpec {});
        parent.AddInitializer(owe::ParticleParser::GenInitializer(
            owe::ParseJson(R"({"name":"lifetimerandom","min":1,"max":1})"_str).unwrap(), u32(1)));
        parent.AddEmitter(Box<dyn<particle::ParticleEmitterProgram>>::make(
            owe::SphereEmitterProgram(parent.SpawnPipeline(),
                                      owe::ParticleSphereEmitterArgs {
                                          .origin        = { 50.0f, 0.0f, 0.0f },
                                          .instantaneous = u32(1),
                                      },
                                      usize())));
        auto child = Box<owe::ParticleSubSystem>::make(
            scene,
            owe::SceneRef<owe::SceneMesh>::make(),
            u32(64),
            f64(1.0),
            u32(1),
            f64(1.0),
            owe::ParticleSubSystem::SpawnType::STATIC_CONTROLPOINT,
            owe::ParticleAnimationSpec {});
        child->SetParentControlpointStartIndex(i32());
        child->ControlpointsMut()[usize()].link_mouse = true;
        child->AddInitializer(owe::ParticleParser::GenInitializer(
            owe::ParseJson(R"({"name":"lifetimerandom","min":0.5,"max":0.5})"_str).unwrap(),
            u32(64)));
        owe::wpscene::Emitter emitter;
        emitter.name         = String::make(name);
        emitter.rate         = 64.0f;
        emitter.controlpoint = i32();
        child->AddEmitter(owe::ParticleParser::GenEmitter(emitter, *child, usize()));
        child->Finalize();
        auto* child_system = child.get();
        parent.AddChild(rstd::move(child));
        parent.Finalize();

        parent.Tick(f64(1.0 / 64.0), false);
        ASSERT_EQ(child_system->System().InstanceCount(), usize(1));
        ASSERT_TRUE(child_system->Controlpoints()[usize()].offset.isApprox(
            Eigen::Vector3d { 50.0, 0.0, 0.0 }));
        EXPECT_EQ(LiveParticleCount(*child_system), usize(1));
        parent.Tick(f64(1.0 / 64.0), false);
        EXPECT_EQ(LiveParticleCount(*child_system), usize(2));

        // Once this point is no longer parent-overridden, it must obey the
        // absent pointer again; moving the override back enables emission.
        child_system->SetParentControlpointStartIndex(i32(1));
        parent.Tick(f64(1.0 / 64.0), false);
        EXPECT_EQ(LiveParticleCount(*child_system), usize(2));
        child_system->SetParentControlpointStartIndex(i32());
        parent.Tick(f64(1.0 / 64.0), false);
        EXPECT_EQ(LiveParticleCount(*child_system), usize(3));
    }
}

TEST(ParticleInstanceModifiers, CloneRetainsReadOnlyBindingsAfterSourceReplacement) {
    owe::wpscene::ParticleInstanceoverride source;
    auto                                   json = rstd::json::from_str(R"({
        "controlpointangle0":{"animation":{"c0":[{"frame":0,"value":7}]}}
    })"_str)
                                                      .unwrap();
    ASSERT_TRUE(source.FromJosn(json));
    auto copy = source.clone();
    ASSERT_NE(copy.FieldBindingsView(), nullptr);
    EXPECT_EQ(copy.FieldBindingsView(), source.FieldBindingsView());
    auto identity = copy.FieldBindingsView()->Get("controlpointangle0"_str).unwrap()->identity;
    ASSERT_TRUE(source.FromJosn(owe::Json::Object(rstd::json::Map::make())));
    EXPECT_NE(copy.FieldBindingsView(), source.FieldBindingsView());
    EXPECT_TRUE(source.FieldBindingsView()->IsEmpty());
    auto binding = copy.FieldBindingsView()->Get("controlpointangle0"_str).unwrap();
    EXPECT_EQ(binding->identity, identity);
    ASSERT_TRUE(binding->animation.is_some());
    EXPECT_FLOAT_EQ(binding->animation->c0[usize()].value, 7.0f);
}
