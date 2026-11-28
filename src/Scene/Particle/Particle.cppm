export module wescene.particle;

import eigen;
import rstd;

using rstd::trait_call;
using rstd::any::TypeId;
using rstd::collections::HashMap;
using rstd::mtp::same_as;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace owe::particle
{

struct ParticleAttributeId {
    u64 value {};

    bool        Valid() const noexcept { return value != u64(); }
    friend bool operator==(ParticleAttributeId, ParticleAttributeId) = default;
};

struct ParticleSlot {
    usize index {};

    friend bool operator==(ParticleSlot, ParticleSlot) = default;
};

enum class ParticleAttributeResetPolicy : rstd::uint8_t
{
    DefaultValue,
    Custom,
};

struct ParticleAttributeDescriptor {
    ParticleAttributeId          id;
    String                       debug_name;
    String                       owner;
    TypeId                       concrete_type;
    TypeId                       value_type;
    usize                        value_size {};
    usize                        value_alignment {};
    ParticleAttributeResetPolicy reset_policy { ParticleAttributeResetPolicy::DefaultValue };

    auto Clone() const -> ParticleAttributeDescriptor {
        return {
            .id              = id,
            .debug_name      = debug_name.clone(),
            .owner           = owner.clone(),
            .concrete_type   = concrete_type,
            .value_type      = value_type,
            .value_size      = value_size,
            .value_alignment = value_alignment,
            .reset_policy    = reset_policy,
        };
    }
};

struct ParticleAttribute {
    using Trait                  = ParticleAttribute;
    static constexpr bool direct = false;

    template<typename Self, typename = void>
    struct Api {
        using Trait = ParticleAttribute;

        auto Descriptor() const -> ref<ParticleAttributeDescriptor> { return trait_call<0>(this); }
        auto ConcreteType() const noexcept -> TypeId { return trait_call<1>(this); }
        auto ValueType() const noexcept -> TypeId { return trait_call<2>(this); }
        auto Len() const noexcept -> usize { return trait_call<3>(this); }
        auto Capacity() const noexcept -> usize { return trait_call<4>(this); }
        void Reserve(usize total_slots) { trait_call<5>(this, total_slots); }
        void AppendDefaults(usize count) { trait_call<6>(this, count); }
        void ResetSlots(slice<ParticleSlot> slots) { trait_call<7>(this, slots); }
        void Clear() { trait_call<8>(this); }
    };

    template<typename T>
    using Funcs = TraitFuncs<&T::Descriptor, &T::ConcreteType, &T::ValueType, &T::Len, &T::Capacity,
                             &T::Reserve, &T::AppendDefaults, &T::ResetSlots, &T::Clear>;
};

struct ParticleAttributeFactory {
    using Trait                  = ParticleAttributeFactory;
    static constexpr bool direct = false;

    template<typename Self, typename = void>
    struct Api {
        using Trait = ParticleAttributeFactory;

        auto Descriptor() const -> ref<ParticleAttributeDescriptor> { return trait_call<0>(this); }
        auto Create() const -> Box<dyn<ParticleAttribute>> { return trait_call<1>(this); }
    };

    template<typename T>
    using Funcs = TraitFuncs<&T::Descriptor, &T::Create>;
};

template<typename Attribute>
struct ParticleAttributeKey {
    using AttributeType = Attribute;
    using Value         = typename Attribute::Value;

    ParticleAttributeId id;
    usize               schema_slot { usize::MAX };

    bool Valid() const noexcept { return id.Valid() && schema_slot != usize::MAX; }
};

struct ParticleAttributeRequirement {
    ParticleAttributeId id;
    usize               schema_slot { usize::MAX };
    TypeId              concrete_type;
};

template<typename Attribute>
auto RequireParticleAttribute(ParticleAttributeKey<Attribute> key) -> ParticleAttributeRequirement {
    return {
        .id            = key.id,
        .schema_slot   = key.schema_slot,
        .concrete_type = TypeId::of<Attribute>(),
    };
}

struct ParticleSchemaError {
    String message;
};

template<typename ValueType>
class ParticleValueAttributeStorage {
public:
    using Value = ValueType;

    ParticleValueAttributeStorage(ParticleAttributeDescriptor descriptor, Value default_value)
        : m_descriptor(rstd::move(descriptor)), m_default(rstd::move(default_value)) {}

    auto Descriptor() const -> ref<ParticleAttributeDescriptor> {
        return ref<ParticleAttributeDescriptor>::from_raw_parts(rstd::addressof(m_descriptor));
    }
    auto ConcreteType() const noexcept -> TypeId { return m_descriptor.concrete_type; }
    auto ValueTypeId() const noexcept -> TypeId { return m_descriptor.value_type; }
    auto Len() const noexcept -> usize { return m_values.len(); }
    auto Capacity() const noexcept -> usize { return m_values.capacity(); }
    void Reserve(usize total_slots) {
        if (total_slots > m_values.capacity()) m_values.reserve(total_slots - m_values.len());
    }
    void AppendDefaults(usize count) {
        for (usize index {}; index < count; ++index) m_values.emplace_back(m_default);
    }
    void ResetSlots(slice<ParticleSlot> slots) {
        for (auto slot : slots) m_values[slot.index] = m_default;
    }
    void Clear() { m_values.clear(); }

    auto Values() const noexcept -> slice<Value> { return m_values.as_slice(); }
    auto ValuesMut() noexcept -> mut_ref<Value[]> { return m_values.deref_mut(); }
    auto CloneDescriptor() const -> ParticleAttributeDescriptor { return m_descriptor.Clone(); }
    const Value& DefaultValue() const noexcept { return m_default; }

private:
    ParticleAttributeDescriptor m_descriptor;
    Value                       m_default;
    Vec<Value>                  m_values;
};

template<typename Scalar>
class ParticleVectorView {
public:
    ParticleVectorView() = default;
    ParticleVectorView(Scalar* x, Scalar* y, Scalar* z, usize len)
        : m_components { x, y, z }, m_len(len) {}

    auto len() const noexcept -> usize { return m_len; }
    bool is_empty() const noexcept { return m_len == usize(); }

    auto Component(usize component) const {
        if (component >= usize(3)) rstd::panic { "particle vector component out of bounds" };
        auto* values = m_components[component.to_primitive()];
        if constexpr (same_as<Scalar, float>)
            return mut_ref<float[]>::from_raw_parts(values, m_len);
        else
            return slice<float>::from_raw_parts(values, m_len);
    }

    auto operator[](usize slot) const -> Eigen::Vector3f {
        if (slot >= m_len) rstd::panic { "particle slot out of bounds" };
        auto index = slot.to_primitive();
        return { m_components[0][index], m_components[1][index], m_components[2][index] };
    }

    void Set(usize slot, const Eigen::Vector3f& value) const
        requires same_as<Scalar, float>
    {
        if (slot >= m_len) rstd::panic { "particle slot out of bounds" };
        auto index             = slot.to_primitive();
        m_components[0][index] = value.x();
        m_components[1][index] = value.y();
        m_components[2][index] = value.z();
    }

private:
    Scalar* m_components[3] {};
    usize   m_len {};
};

using ParticleVectorReadView  = ParticleVectorView<const float>;
using ParticleVectorWriteView = ParticleVectorView<float>;

template<typename Tag>
class ParticleVectorAttribute {
public:
    using Value = Eigen::Vector3f;

    ParticleVectorAttribute(ParticleAttributeDescriptor descriptor, Value default_value)
        : m_descriptor(rstd::move(descriptor)), m_default(rstd::move(default_value)) {}

    auto Descriptor() const -> ref<ParticleAttributeDescriptor> {
        return ref<ParticleAttributeDescriptor>::from_raw_parts(rstd::addressof(m_descriptor));
    }
    auto ConcreteType() const noexcept -> TypeId { return m_descriptor.concrete_type; }
    auto ValueType() const noexcept -> TypeId { return m_descriptor.value_type; }
    auto Len() const noexcept -> usize { return m_components[0].len(); }
    auto Capacity() const noexcept -> usize { return m_components[0].capacity(); }

    void Reserve(usize total_slots) {
        for (auto& component : m_components) {
            if (total_slots > component.capacity()) component.reserve(total_slots - Len());
        }
    }
    void AppendDefaults(usize count) {
        for (rstd::int32_t axis = 0; axis < 3; ++axis) {
            for (usize index {}; index < count; ++index)
                m_components[axis].emplace_back(m_default[axis]);
        }
    }
    void ResetSlots(slice<ParticleSlot> slots) {
        auto values = ValuesMut();
        for (auto slot : slots) values.Set(slot.index, m_default);
    }
    void Clear() {
        for (auto& component : m_components) component.clear();
    }
    auto Values() const noexcept -> ParticleVectorReadView {
        return { m_components[0].as_ptr().as_raw_ptr(),
                 m_components[1].as_ptr().as_raw_ptr(),
                 m_components[2].as_ptr().as_raw_ptr(),
                 Len() };
    }
    auto ValuesMut() noexcept -> ParticleVectorWriteView {
        return { m_components[0].as_mut_ptr().as_raw_ptr(),
                 m_components[1].as_mut_ptr().as_raw_ptr(),
                 m_components[2].as_mut_ptr().as_raw_ptr(),
                 Len() };
    }
    auto CloneEmpty() const -> ParticleVectorAttribute {
        return ParticleVectorAttribute(m_descriptor.Clone(), m_default);
    }

private:
    ParticleAttributeDescriptor m_descriptor;
    Value                       m_default;
    Vec<float>                  m_components[3];
};

struct ParticlePositionTag;
struct ParticleVelocityTag;
using PositionAttribute = ParticleVectorAttribute<ParticlePositionTag>;
using VelocityAttribute = ParticleVectorAttribute<ParticleVelocityTag>;

template<typename Attribute>
concept ParticleComponentAttribute =
    same_as<Attribute, PositionAttribute> || same_as<Attribute, VelocityAttribute>;

#define OWE_PARTICLE_VALUE_ATTRIBUTE(Name, Type)                                        \
    struct Name {                                                                       \
        using Value = Type;                                                             \
                                                                                        \
        Name(ParticleAttributeDescriptor descriptor, Value default_value)               \
            : storage(rstd::move(descriptor), rstd::move(default_value)) {}             \
                                                                                        \
        auto Descriptor() const -> ref<ParticleAttributeDescriptor> {                   \
            return storage.Descriptor();                                                \
        }                                                                               \
        auto ConcreteType() const noexcept -> TypeId { return storage.ConcreteType(); } \
        auto ValueType() const noexcept -> TypeId { return storage.ValueTypeId(); }     \
        auto Len() const noexcept -> usize { return storage.Len(); }                    \
        auto Capacity() const noexcept -> usize { return storage.Capacity(); }          \
        void Reserve(usize total_slots) { storage.Reserve(total_slots); }               \
        void AppendDefaults(usize count) { storage.AppendDefaults(count); }             \
        void ResetSlots(slice<ParticleSlot> slots) { storage.ResetSlots(slots); }       \
        void Clear() { storage.Clear(); }                                               \
        auto Values() const noexcept -> slice<Value> { return storage.Values(); }       \
        auto ValuesMut() noexcept -> mut_ref<Value[]> { return storage.ValuesMut(); }   \
        auto CloneEmpty() const -> Name {                                               \
            return Name(storage.CloneDescriptor(), storage.DefaultValue());             \
        }                                                                               \
                                                                                        \
        ParticleValueAttributeStorage<Value> storage;                                   \
    }

struct ParticleSlotState {
    bool active { false };
    u64  spawn_sequence {};
};

OWE_PARTICLE_VALUE_ATTRIBUTE(SlotStateAttribute, ParticleSlotState);
OWE_PARTICLE_VALUE_ATTRIBUTE(AccelerationAttribute, Eigen::Vector3f);
OWE_PARTICLE_VALUE_ATTRIBUTE(RotationAttribute, Eigen::Vector3f);
OWE_PARTICLE_VALUE_ATTRIBUTE(AngularVelocityAttribute, Eigen::Vector3f);
OWE_PARTICLE_VALUE_ATTRIBUTE(AngularAccelerationAttribute, Eigen::Vector3f);
OWE_PARTICLE_VALUE_ATTRIBUTE(ColorAttribute, Eigen::Vector3f);
OWE_PARTICLE_VALUE_ATTRIBUTE(AlphaAttribute, float);
OWE_PARTICLE_VALUE_ATTRIBUTE(SizeAttribute, float);
OWE_PARTICLE_VALUE_ATTRIBUTE(AgeAttribute, float);
OWE_PARTICLE_VALUE_ATTRIBUTE(LifetimeAttribute, float);
OWE_PARTICLE_VALUE_ATTRIBUTE(RandomAttribute, float);
OWE_PARTICLE_VALUE_ATTRIBUTE(InitialSizeAttribute, float);

#undef OWE_PARTICLE_VALUE_ATTRIBUTE

template<typename Attribute>
class ConcreteParticleAttributeFactory {
public:
    explicit ConcreteParticleAttributeFactory(Attribute prototype)
        : m_prototype(rstd::move(prototype)) {}

    auto Descriptor() const -> ref<ParticleAttributeDescriptor> { return m_prototype.Descriptor(); }
    auto Create() const -> Box<dyn<ParticleAttribute>> {
        return Box<dyn<ParticleAttribute>>::make(m_prototype.CloneEmpty());
    }

private:
    Attribute m_prototype;
};

class ParticleStorage;
class ParticleViewCompiler;
class ParticleViewBinding;

class ParticleSchema {
public:
    ParticleSchema(const ParticleSchema&)                = delete;
    ParticleSchema& operator=(const ParticleSchema&)     = delete;
    ParticleSchema(ParticleSchema&&) noexcept            = default;
    ParticleSchema& operator=(ParticleSchema&&) noexcept = default;

    auto Len() const noexcept -> usize { return m_factories.len(); }
    auto Descriptor(usize slot) const -> ref<ParticleAttributeDescriptor> {
        return m_factories[slot]->Descriptor();
    }
    auto Find(ParticleAttributeId id) const -> Option<usize> {
        auto slot = m_id_slots.get(id.value);
        if (slot.is_none()) return None();
        auto value = usize((**slot).to_primitive());
        return Some(rstd::move(value));
    }
    auto SlotStateKey() const noexcept -> ParticleAttributeKey<SlotStateAttribute> {
        return m_slot_state_key;
    }
    auto PositionKey() const noexcept -> ParticleAttributeKey<PositionAttribute> {
        return m_position_key;
    }

    auto Validate(ParticleAttributeRequirement requirement) const
        -> Result<bool, ParticleSchemaError> {
        if (! requirement.id.Valid() || requirement.schema_slot >= m_factories.len()) {
            return Err(ParticleSchemaError {
                .message = "required particle attribute is missing"_Str,
            });
        }
        auto descriptor = m_factories[requirement.schema_slot]->Descriptor();
        if (descriptor->id != requirement.id ||
            descriptor->concrete_type != requirement.concrete_type) {
            return Err(ParticleSchemaError {
                .message = "required particle attribute does not match schema"_Str,
            });
        }
        return Ok(true);
    }

    auto CreateStorage() const -> ParticleStorage;

private:
    friend class ParticleSchemaBuilder;
    friend class ParticleStorage;

    ParticleSchema(Vec<Box<dyn<ParticleAttributeFactory>>> factories, HashMap<u64, usize> id_slots,
                   ParticleAttributeKey<SlotStateAttribute> slot_state_key,
                   ParticleAttributeKey<PositionAttribute>  position_key)
        : m_factories(rstd::move(factories)),
          m_id_slots(rstd::move(id_slots)),
          m_slot_state_key(slot_state_key),
          m_position_key(position_key) {}

    Vec<Box<dyn<ParticleAttributeFactory>>>  m_factories;
    HashMap<u64, usize>                      m_id_slots;
    ParticleAttributeKey<SlotStateAttribute> m_slot_state_key;
    ParticleAttributeKey<PositionAttribute>  m_position_key;
};

class ParticleSchemaBuilder {
public:
    ParticleSchemaBuilder();

    template<typename Attribute, typename... Args>
    auto Register(ref<str> name, ref<str> owner, ParticleAttributeResetPolicy reset_policy,
                  Args&&... args) -> Result<ParticleAttributeKey<Attribute>, ParticleSchemaError> {
        for (const auto& factory : m_factories) {
            if (factory->Descriptor()->debug_name == name) {
                return Err(ParticleSchemaError {
                    .message = "duplicate particle attribute name"_Str,
                });
            }
        }

        ParticleAttributeId         id { .value = m_next_id++ };
        ParticleAttributeDescriptor descriptor {
            .id              = id,
            .debug_name      = String::make(name),
            .owner           = String::make(owner),
            .concrete_type   = TypeId::of<Attribute>(),
            .value_type      = TypeId::of<typename Attribute::Value>(),
            .value_size      = usize(sizeof(typename Attribute::Value)),
            .value_alignment = usize(alignof(typename Attribute::Value)),
            .reset_policy    = reset_policy,
        };
        Attribute prototype(rstd::move(descriptor), rstd::forward<Args>(args)...);
        auto      slot    = m_factories.len();
        auto      factory = ConcreteParticleAttributeFactory<Attribute>(rstd::move(prototype));
        m_factories.push(Box<dyn<ParticleAttributeFactory>>::make(rstd::move(factory)));
        (void)m_id_slots.insert(id.value, slot);
        return Ok(ParticleAttributeKey<Attribute> { .id = id, .schema_slot = slot });
    }

    template<typename Attribute, typename... Args>
    auto Register(ref<str> name, ref<str> owner, Args&&... args)
        -> Result<ParticleAttributeKey<Attribute>, ParticleSchemaError> {
        return Register<Attribute>(
            name, owner, ParticleAttributeResetPolicy::DefaultValue, rstd::forward<Args>(args)...);
    }

    auto Build() && -> ParticleSchema {
        return ParticleSchema(
            rstd::move(m_factories), rstd::move(m_id_slots), m_slot_state_key, m_position_key);
    }

    auto SlotStateKey() const noexcept -> ParticleAttributeKey<SlotStateAttribute> {
        return m_slot_state_key;
    }
    auto PositionKey() const noexcept -> ParticleAttributeKey<PositionAttribute> {
        return m_position_key;
    }

private:
    u64                                      m_next_id { 1 };
    Vec<Box<dyn<ParticleAttributeFactory>>>  m_factories;
    HashMap<u64, usize>                      m_id_slots;
    ParticleAttributeKey<SlotStateAttribute> m_slot_state_key;
    ParticleAttributeKey<PositionAttribute>  m_position_key;
};

class ParticleStorage {
public:
    ParticleStorage(const ParticleStorage&)                = delete;
    ParticleStorage& operator=(const ParticleStorage&)     = delete;
    ParticleStorage(ParticleStorage&&) noexcept            = default;
    ParticleStorage& operator=(ParticleStorage&&) noexcept = default;

    auto Len() const noexcept -> usize { return m_len; }
    auto AliveCount() const noexcept -> usize { return m_alive_count; }
    auto StructureVersion() const noexcept -> u64 { return m_structure_version; }
    auto ActivityVersion() const noexcept -> u64 { return m_activity_version; }
    auto SlotStateKey() const noexcept -> ParticleAttributeKey<SlotStateAttribute> {
        return m_slot_state_key;
    }

    void Reserve(usize total_slots) {
        bool needs_reserve { false };
        for (const auto& attribute : m_attributes) {
            if (attribute->Capacity() < total_slots) {
                needs_reserve = true;
                break;
            }
        }
        if (! needs_reserve) return;
        for (auto& attribute : m_attributes) attribute->Reserve(total_slots);
        BumpStructureVersion();
        CheckInvariant();
    }

    auto AppendSlots(usize count) -> Vec<ParticleSlot> {
        auto slots = Vec<ParticleSlot>::with_capacity(count);
        auto first = m_len;
        AppendDefaults(count);
        for (auto index = first; index < m_len; ++index) {
            slots.emplace_back(ParticleSlot { .index = index });
        }
        return slots;
    }

    auto AppendSlot() -> ParticleSlot {
        auto slots = AppendSlots(usize(1));
        return slots.first().unwrap().get();
    }

    void ResetSlots(slice<ParticleSlot> slots) {
        auto states = MutableStates();
        auto count  = m_alive_count;
        for (auto slot : slots) {
            auto& state = states[slot.index];
            if (! state.active) continue;
            state.active = false;
            --count;
        }
        ResetAttributeSlots(slots);
        if (m_alive_count != count) {
            m_alive_count = count;
            ++m_activity_version;
        }
    }

    void ResetSlot(ParticleSlot slot) {
        ResetSlots(slice<ParticleSlot>::from_raw_parts(rstd::addressof(slot), usize(1)));
    }

    void Clear() {
        for (auto& attribute : m_attributes) attribute->Clear();
        m_len                 = usize();
        m_alive_count         = usize();
        m_next_spawn_sequence = u64();
        ++m_activity_version;
        BumpStructureVersion();
        CheckInvariant();
    }

    auto AcquireSlots(usize count, usize max_slots) -> Vec<ParticleSlot> {
        Vec<ParticleSlot> acquired;
        AcquireSlots(count, max_slots, acquired);
        return acquired;
    }

    void AcquireSlots(usize count, usize max_slots, Vec<ParticleSlot>& acquired) {
        usize next_slot {};
        AcquireSlots(count, max_slots, acquired, next_slot);
    }

    void AcquireSlots(usize count, usize max_slots, Vec<ParticleSlot>& acquired, usize& next_slot) {
        acquired.clear();
        if (count == usize()) return;
        acquired.reserve(rstd::cmp::min(count, rstd::cmp::max(m_len, max_slots)));

        if (m_alive_count == m_len) next_slot = m_len;
        auto states = States();
        while (next_slot < states.len() && acquired.len() < count) {
            auto index = next_slot++;
            if (states[index].active) continue;
            acquired.emplace_back(ParticleSlot { .index = index });
        }
        if (! acquired.is_empty()) ResetAttributeSlots(acquired.as_slice());

        auto available    = max_slots > m_len ? max_slots - m_len : usize();
        auto append_count = rstd::cmp::min(count - acquired.len(), available);
        if (append_count != usize()) {
            auto first = m_len;
            AppendDefaults(append_count);
            for (auto index = first; index < m_len; ++index) {
                acquired.emplace_back(ParticleSlot { .index = index });
            }
            next_slot = m_len;
        }

        if (acquired.is_empty()) return;
        auto current = MutableStates();
        for (auto slot : acquired) {
            current[slot.index] = {
                .active         = true,
                .spawn_sequence = m_next_spawn_sequence++,
            };
        }
        m_alive_count += acquired.len();
        ++m_activity_version;
    }

    auto AcquireSlot(usize max_slots) -> Option<ParticleSlot> {
        auto slots = AcquireSlots(usize(1), max_slots);
        return slots.first().map([](ref<ParticleSlot> slot) {
            return slot.get();
        });
    }

    void ReleaseSlot(ParticleSlot slot) {
        auto& state = MutableStates()[slot.index];
        if (state.active) {
            --m_alive_count;
            ++m_activity_version;
        }
        state = {};
    }

    bool DeactivateSlot(ParticleSlot slot) {
        auto& state = MutableStates()[slot.index];
        if (! state.active) return false;
        state.active = false;
        --m_alive_count;
        ++m_activity_version;
        return true;
    }

    template<typename Attribute>
    auto AttributeRef(ParticleAttributeKey<Attribute> key) const -> ref<Attribute> {
        ValidateKey(key);
        auto erased = m_attributes[key.schema_slot].as_ref();
        return ref<Attribute>::from_raw_parts(static_cast<const Attribute*>(erased.as_raw_ptr()));
    }

    template<typename Attribute>
    auto AttributeMut(ParticleAttributeKey<Attribute> key) -> mut_ref<Attribute>
        requires(! same_as<Attribute, SlotStateAttribute>)
    {
        ValidateKey(key);
        auto erased = m_attributes[key.schema_slot].as_mut_ptr();
        return mut_ref<Attribute>::from_raw_parts(static_cast<Attribute*>(erased.as_raw_ptr()));
    }

    template<typename Attribute>
    auto Values(ParticleAttributeKey<Attribute> key) const {
        return AttributeRef(key)->Values();
    }

    template<typename Attribute>
    auto ValuesMut(ParticleAttributeKey<Attribute> key)
        requires(! same_as<Attribute, SlotStateAttribute>)
    {
        return AttributeMut(key)->ValuesMut();
    }

private:
    friend class ParticleSchema;
    friend class ParticleViewCompiler;
    friend class ParticleViewBinding;

    ParticleStorage(Vec<Box<dyn<ParticleAttribute>>>         attributes,
                    ParticleAttributeKey<SlotStateAttribute> slot_state_key,
                    ParticleAttributeKey<PositionAttribute>  position_key)
        : m_attributes(rstd::move(attributes)),
          m_slot_state_key(slot_state_key),
          m_position_key(position_key),
          m_state_attribute(static_cast<SlotStateAttribute*>(
              m_attributes[m_slot_state_key.schema_slot].as_mut_ptr().as_raw_ptr())) {
        CheckInvariant();
    }

    auto States() const noexcept -> slice<ParticleSlotState> { return m_state_attribute->Values(); }
    auto MutableStates() noexcept -> mut_ref<ParticleSlotState[]> {
        return m_state_attribute->ValuesMut();
    }

    void AppendDefaults(usize count) {
        if (count == usize()) return;
        Reserve(m_len + count);
        for (auto& attribute : m_attributes) attribute->AppendDefaults(count);
        m_len += count;
        BumpStructureVersion();
        CheckInvariant();
    }

    void ResetAttributeSlots(slice<ParticleSlot> slots) {
        for (auto& attribute : m_attributes) attribute->ResetSlots(slots);
        CheckInvariant();
    }

    template<typename Attribute>
    void ValidateKey(ParticleAttributeKey<Attribute> key) const {
        if (! key.Valid() || key.schema_slot >= m_attributes.len()) {
            rstd::panic { "invalid particle attribute key" };
        }
        auto descriptor = m_attributes[key.schema_slot]->Descriptor();
        if (descriptor->id != key.id || descriptor->concrete_type != TypeId::of<Attribute>()) {
            rstd::panic { "particle attribute key does not match storage" };
        }
    }

    void CheckInvariant() const {
        for (const auto& attribute : m_attributes) {
            if (attribute->Len() != m_len) rstd::panic { "particle attribute length mismatch" };
        }
    }

    void BumpStructureVersion() noexcept {
        ++m_structure_version;
        if (m_structure_version == u64()) m_structure_version = u64(1);
    }

    usize                                    m_len {};
    usize                                    m_alive_count {};
    u64                                      m_next_spawn_sequence {};
    u64                                      m_structure_version { 1 };
    u64                                      m_activity_version { 1 };
    Vec<Box<dyn<ParticleAttribute>>>         m_attributes;
    ParticleAttributeKey<SlotStateAttribute> m_slot_state_key;
    ParticleAttributeKey<PositionAttribute>  m_position_key;
    SlotStateAttribute*                      m_state_attribute;
};

template<typename Attribute>
class ParticleReadIndex {
public:
    ParticleReadIndex() = default;
    bool Valid() const noexcept { return m_value != usize::MAX; }

private:
    explicit ParticleReadIndex(usize value): m_value(value) {}

    friend class ParticleViewCompiler;
    friend class ParticleReadView;
    friend class ParticleWriteView;

    usize m_value { usize::MAX };
};

template<typename Attribute>
class ParticleWriteIndex {
public:
    ParticleWriteIndex() = default;
    bool Valid() const noexcept { return m_value != usize::MAX; }

private:
    explicit ParticleWriteIndex(usize value): m_value(value) {}

    friend class ParticleViewCompiler;
    friend class ParticleWriteView;

    usize m_value { usize::MAX };
};

template<typename Attribute>
class ParticleReadObjectIndex {
public:
    ParticleReadObjectIndex() = default;
    bool Valid() const noexcept { return m_value != usize::MAX; }

private:
    explicit ParticleReadObjectIndex(usize value): m_value(value) {}

    friend class ParticleViewCompiler;
    friend class ParticleReadView;
    friend class ParticleWriteView;

    usize m_value { usize::MAX };
};

template<typename Attribute>
class ParticleWriteObjectIndex {
public:
    ParticleWriteObjectIndex() = default;
    bool Valid() const noexcept { return m_value != usize::MAX; }

private:
    explicit ParticleWriteObjectIndex(usize value): m_value(value) {}

    friend class ParticleViewCompiler;
    friend class ParticleWriteView;

    usize m_value { usize::MAX };
};

class ParticleBoundAddress {
public:
    ParticleBoundAddress() = default;

    static auto ReadOnly(const void* address) -> ParticleBoundAddress {
        return ParticleBoundAddress(address, false);
    }
    static auto Writable(void* address) -> ParticleBoundAddress {
        return ParticleBoundAddress(address, true);
    }

    inline auto Read() const noexcept -> const void* { return m_address; }
    inline auto Write() const noexcept -> void* {
        if (! m_writable) rstd::panic { "particle binding is read-only" };
        return const_cast<void*>(m_address);
    }

private:
    ParticleBoundAddress(const void* address, bool writable)
        : m_address(address), m_writable(writable) {}

    const void* m_address { nullptr };
    bool        m_writable { false };
};

struct ParticleBoundColumn {
    void* object;
    ParticleBoundAddress (*fetch)(void*);
    ParticleBoundAddress address {};

    void Refresh() { address = fetch(object); }
};

struct ParticleViewObjectLayout {
    usize schema_slot;
    bool  writable;
};

struct ParticleViewColumnLayout {
    usize schema_slot;
    bool  writable;
    ParticleBoundColumn (*bind)(ParticleStorage&, usize, bool);
};

class ParticleViewLayout {
public:
    ParticleViewLayout(const ParticleViewLayout&)                = delete;
    ParticleViewLayout& operator=(const ParticleViewLayout&)     = delete;
    ParticleViewLayout(ParticleViewLayout&&) noexcept            = default;
    ParticleViewLayout& operator=(ParticleViewLayout&&) noexcept = default;

    auto ColumnCount() const noexcept -> usize { return m_columns.len(); }
    auto ObjectCount() const noexcept -> usize { return m_objects.len(); }

private:
    friend class ParticleViewCompiler;
    friend class ParticleViewBinding;

    ParticleViewLayout(ParticleViewColumnLayout state, ParticleViewColumnLayout position)
        : m_state(rstd::move(state)), m_position(rstd::move(position)) {}

    ParticleViewColumnLayout      m_state;
    ParticleViewColumnLayout      m_position;
    Vec<ParticleViewColumnLayout> m_columns;
    Vec<ParticleViewObjectLayout> m_objects;
};

class ParticleViewCompiler {
public:
    explicit ParticleViewCompiler(const ParticleSchema& schema)
        : m_schema(rstd::addressof(schema)),
          m_layout(MakeColumnLayout(schema.SlotStateKey(), false),
                   MakeColumnLayout(schema.PositionKey(), true)) {}

    void ReadBase(ParticleAttributeKey<SlotStateAttribute> key) {
        ValidateBase(key, m_schema->SlotStateKey());
    }
    void ReadBase(ParticleAttributeKey<PositionAttribute> key) {
        ValidateBase(key, m_schema->PositionKey());
    }
    void WriteBase(ParticleAttributeKey<PositionAttribute> key) { ReadBase(key); }

    template<typename Attribute>
    auto Read(ParticleAttributeKey<Attribute> key) -> ParticleReadIndex<Attribute> {
        auto index = CompileColumn(key, false);
        return ParticleReadIndex<Attribute>(index);
    }

    template<typename Attribute>
    auto Write(ParticleAttributeKey<Attribute> key) -> ParticleWriteIndex<Attribute> {
        auto index = CompileColumn(key, true);
        return ParticleWriteIndex<Attribute>(index);
    }

    template<typename Attribute>
    auto ReadObject(ParticleAttributeKey<Attribute> key) -> ParticleReadObjectIndex<Attribute> {
        auto index = CompileObject(key, false);
        return ParticleReadObjectIndex<Attribute>(index);
    }

    template<typename Attribute>
    auto WriteObject(ParticleAttributeKey<Attribute> key) -> ParticleWriteObjectIndex<Attribute> {
        auto index = CompileObject(key, true);
        return ParticleWriteObjectIndex<Attribute>(index);
    }

    auto Finish() && -> Result<ParticleViewLayout, ParticleSchemaError> {
        if (m_error.is_some()) return Err(rstd::move(m_error).unwrap());
        return Ok(rstd::move(m_layout));
    }

private:
    template<typename Attribute>
    static auto ReadValues(void* object) -> ParticleBoundAddress {
        if constexpr (ParticleComponentAttribute<Attribute>)
            return ParticleBoundAddress::ReadOnly(object);
        else
            return ParticleBoundAddress::ReadOnly(
                static_cast<const Attribute*>(object)->Values().as_raw_ptr());
    }

    template<typename Attribute>
    static auto WriteValues(void* object) -> ParticleBoundAddress {
        if constexpr (ParticleComponentAttribute<Attribute>)
            return ParticleBoundAddress::Writable(object);
        else
            return ParticleBoundAddress::Writable(
                static_cast<Attribute*>(object)->ValuesMut().as_raw_ptr());
    }

    template<typename Attribute>
    static auto BindColumn(ParticleStorage& storage, usize schema_slot, bool writable)
        -> ParticleBoundColumn {
        auto erased = storage.m_attributes[schema_slot].as_mut_ptr();
        return ParticleBoundColumn {
            .object = erased.as_raw_ptr(),
            .fetch  = writable ? &WriteValues<Attribute> : &ReadValues<Attribute>,
        };
    }

    template<typename Attribute>
    static auto MakeColumnLayout(ParticleAttributeKey<Attribute> key, bool writable)
        -> ParticleViewColumnLayout {
        return {
            .schema_slot = key.schema_slot,
            .writable    = writable,
            .bind        = &BindColumn<Attribute>,
        };
    }

    template<typename Attribute>
    void Validate(ParticleAttributeKey<Attribute> key) {
        if (m_error.is_some()) return;
        auto result = m_schema->Validate(RequireParticleAttribute(key));
        if (result.is_err()) m_error = Some(rstd::move(result).unwrap_err());
    }

    template<typename Attribute>
    void ValidateBase(ParticleAttributeKey<Attribute> key,
                      ParticleAttributeKey<Attribute> expected) {
        Validate(key);
        if (m_error.is_some()) return;
        if (key.id != expected.id || key.schema_slot != expected.schema_slot) {
            SetError("particle base attribute does not match schema"_str);
            return;
        }
    }

    bool IsBaseSlot(usize schema_slot) const noexcept {
        return schema_slot == m_layout.m_state.schema_slot ||
               schema_slot == m_layout.m_position.schema_slot;
    }

    template<typename Attribute>
    auto CompileColumn(ParticleAttributeKey<Attribute> key, bool write) -> usize {
        Validate(key);
        if (m_error.is_some()) return usize::MAX;
        if (IsBaseSlot(key.schema_slot)) {
            SetError("particle base attribute must use base view access"_str);
            return usize::MAX;
        }
        return AddBinding(m_layout.m_columns, MakeColumnLayout(key, write));
    }

    template<typename Attribute>
    auto CompileObject(ParticleAttributeKey<Attribute> key, bool write) -> usize {
        Validate(key);
        if (m_error.is_some()) return usize::MAX;
        if (write && key.schema_slot == m_layout.m_state.schema_slot) {
            SetError("particle slot activity must be changed through storage"_str);
            return usize::MAX;
        }
        return AddBinding(m_layout.m_objects,
                          ParticleViewObjectLayout {
                              .schema_slot = key.schema_slot,
                              .writable    = write,
                          });
    }

    template<typename Entry>
    static auto AddBinding(Vec<Entry>& entries, Entry entry) -> usize {
        for (usize index {}; index < entries.len(); ++index) {
            auto& current = entries[index];
            if (current.schema_slot != entry.schema_slot) continue;
            current.writable |= entry.writable;
            return index;
        }
        auto index = entries.len();
        entries.emplace_back(entry);
        return index;
    }

    void SetError(ref<str> message) {
        if (m_error.is_none()) {
            m_error = Some(ParticleSchemaError { .message = String::make(message) });
        }
    }

    const ParticleSchema*       m_schema;
    ParticleViewLayout          m_layout;
    Option<ParticleSchemaError> m_error;
};

class ParticleReadView {
public:
    auto Len() const noexcept -> usize { return m_len; }
    auto Generation() const noexcept -> u64 { return m_generation; }
    auto States() const noexcept -> slice<ParticleSlotState> {
        return slice<ParticleSlotState>::from_raw_parts(m_states, m_len);
    }
    auto Positions() const noexcept -> ParticleVectorReadView { return m_positions->Values(); }

    template<typename Attribute>
    auto Read(ParticleReadIndex<Attribute> index) const {
        if (! index.Valid() || index.m_value >= m_columns.len()) {
            rstd::panic { "invalid particle read index" };
        }
        auto* data = m_columns[index.m_value].address.Read();
        if constexpr (ParticleComponentAttribute<Attribute>)
            return static_cast<const Attribute*>(data)->Values();
        else
            return slice<typename Attribute::Value>::from_raw_parts(
                static_cast<const typename Attribute::Value*>(data), m_len);
    }

    template<typename Attribute>
    auto ReadObject(ParticleReadObjectIndex<Attribute> index) const -> ref<Attribute> {
        if (! index.Valid() || index.m_value >= m_objects.len()) {
            rstd::panic { "invalid particle object read index" };
        }
        return ref<Attribute>::from_raw_parts(
            static_cast<const Attribute*>(m_objects[index.m_value].Read()));
    }

private:
    friend class ParticleViewBinding;

    ParticleReadView(usize len, u64 generation, const ParticleSlotState* states,
                     const PositionAttribute* positions, slice<ParticleBoundColumn> columns,
                     slice<ParticleBoundAddress> objects)
        : m_len(len),
          m_generation(generation),
          m_states(states),
          m_positions(positions),
          m_columns(columns),
          m_objects(objects) {}

    usize                       m_len {};
    u64                         m_generation {};
    const ParticleSlotState*    m_states { nullptr };
    const PositionAttribute*    m_positions { nullptr };
    slice<ParticleBoundColumn>  m_columns;
    slice<ParticleBoundAddress> m_objects;
};

class ParticleWriteView {
public:
    auto Len() const noexcept -> usize { return m_len; }
    auto Generation() const noexcept -> u64 { return m_generation; }
    auto States() const noexcept -> slice<ParticleSlotState> {
        return slice<ParticleSlotState>::from_raw_parts(m_states, m_len);
    }
    auto Positions() const noexcept -> ParticleVectorReadView { return m_positions->Values(); }
    auto PositionsMut() const noexcept -> ParticleVectorWriteView {
        return m_positions->ValuesMut();
    }

    template<typename Attribute>
    auto Read(ParticleReadIndex<Attribute> index) const {
        if (! index.Valid() || index.m_value >= m_columns.len()) {
            rstd::panic { "invalid particle read index" };
        }
        auto* data = m_columns[index.m_value].address.Read();
        if constexpr (ParticleComponentAttribute<Attribute>)
            return static_cast<const Attribute*>(data)->Values();
        else
            return slice<typename Attribute::Value>::from_raw_parts(
                static_cast<const typename Attribute::Value*>(data), m_len);
    }

    template<typename Attribute>
    auto Write(ParticleWriteIndex<Attribute> index) const {
        if (! index.Valid() || index.m_value >= m_columns.len()) {
            rstd::panic { "invalid particle write index" };
        }
        auto* data = m_columns[index.m_value].address.Write();
        if constexpr (ParticleComponentAttribute<Attribute>)
            return static_cast<Attribute*>(data)->ValuesMut();
        else
            return mut_ref<typename Attribute::Value[]>::from_raw_parts(
                static_cast<typename Attribute::Value*>(data), m_len);
    }

    template<typename Attribute>
    auto ReadObject(ParticleReadObjectIndex<Attribute> index) const -> ref<Attribute> {
        if (! index.Valid() || index.m_value >= m_objects.len()) {
            rstd::panic { "invalid particle object read index" };
        }
        return ref<Attribute>::from_raw_parts(
            static_cast<const Attribute*>(m_objects[index.m_value].Read()));
    }

    template<typename Attribute>
    auto WriteObject(ParticleWriteObjectIndex<Attribute> index) const -> mut_ref<Attribute> {
        if (! index.Valid() || index.m_value >= m_objects.len()) {
            rstd::panic { "invalid particle object write index" };
        }
        return mut_ref<Attribute>::from_raw_parts(
            static_cast<Attribute*>(m_objects[index.m_value].Write()));
    }

private:
    friend class ParticleViewBinding;

    ParticleWriteView(usize len, u64 generation, const ParticleSlotState* states,
                      PositionAttribute* positions, slice<ParticleBoundColumn> columns,
                      slice<ParticleBoundAddress> objects)
        : m_len(len),
          m_generation(generation),
          m_states(states),
          m_positions(positions),
          m_columns(columns),
          m_objects(objects) {}

    usize                       m_len {};
    u64                         m_generation {};
    const ParticleSlotState*    m_states { nullptr };
    PositionAttribute*          m_positions { nullptr };
    slice<ParticleBoundColumn>  m_columns;
    slice<ParticleBoundAddress> m_objects;
};

class ParticleViewBinding {
public:
    ParticleViewBinding(const ParticleViewLayout& layout, ParticleStorage& storage)
        : m_storage(rstd::addressof(storage)),
          m_state(BindColumn(layout.m_state)),
          m_position(BindColumn(layout.m_position)),
          m_columns(Vec<ParticleBoundColumn>::with_capacity(layout.m_columns.len())),
          m_objects(Vec<ParticleBoundAddress>::with_capacity(layout.m_objects.len())) {
        for (const auto& column : layout.m_columns) {
            m_columns.emplace_back(BindColumn(column));
        }
        for (const auto& object : layout.m_objects) {
            auto& attribute = storage.m_attributes[object.schema_slot];
            m_objects.emplace_back(
                object.writable
                    ? ParticleBoundAddress::Writable(attribute.as_mut_ptr().as_raw_ptr())
                    : ParticleBoundAddress::ReadOnly(attribute.as_ref().as_raw_ptr()));
        }
        Refresh();
    }

    auto Read() -> ParticleReadView {
        Refresh();
        return ParticleReadView(m_len,
                                m_version,
                                static_cast<const ParticleSlotState*>(m_state.address.Read()),
                                static_cast<const PositionAttribute*>(m_position.address.Read()),
                                m_columns.as_slice(),
                                m_objects.as_slice());
    }

    auto Write() -> ParticleWriteView {
        Refresh();
        return ParticleWriteView(m_len,
                                 m_version,
                                 static_cast<const ParticleSlotState*>(m_state.address.Read()),
                                 static_cast<PositionAttribute*>(m_position.address.Write()),
                                 m_columns.as_slice(),
                                 m_objects.as_slice());
    }

private:
    auto BindColumn(const ParticleViewColumnLayout& column) -> ParticleBoundColumn {
        return column.bind(*m_storage, column.schema_slot, column.writable);
    }

    void Refresh() {
        auto version = m_storage->StructureVersion();
        if (m_version == version) return;

        m_state.Refresh();
        m_position.Refresh();
        for (auto& column : m_columns) column.Refresh();
        m_len     = m_storage->Len();
        m_version = version;
    }

    ParticleStorage*          m_storage;
    ParticleBoundColumn       m_state;
    ParticleBoundColumn       m_position;
    Vec<ParticleBoundColumn>  m_columns;
    Vec<ParticleBoundAddress> m_objects;
    u64                       m_version {};
    usize                     m_len {};
};

class ParticleSlotReader {
public:
    ParticleSlotReader(const ParticleStorage& storage, ParticleSlot slot)
        : m_storage(rstd::addressof(storage)), m_slot(slot), m_version(storage.StructureVersion()) {
        if (slot.index >= storage.Len()) rstd::panic { "particle slot out of bounds" };
    }

    template<typename Attribute>
    decltype(auto) Read(ParticleAttributeKey<Attribute> key) const {
        CheckVersion();
        return m_storage->Values(key)[m_slot.index];
    }

    auto Slot() const noexcept -> ParticleSlot { return m_slot; }

private:
    void CheckVersion() const {
        if (m_storage->StructureVersion() != m_version) {
            rstd::panic { "particle slot reader used after structural mutation" };
        }
    }

    const ParticleStorage* m_storage;
    ParticleSlot           m_slot;
    u64                    m_version;
};

class ParticleSlotWriter {
public:
    ParticleSlotWriter(ParticleStorage& storage, ParticleSlot slot)
        : m_storage(rstd::addressof(storage)), m_slot(slot), m_version(storage.StructureVersion()) {
        if (slot.index >= storage.Len()) rstd::panic { "particle slot out of bounds" };
    }

    template<typename Attribute>
    decltype(auto) Read(ParticleAttributeKey<Attribute> key) const {
        CheckVersion();
        return m_storage->Values(key)[m_slot.index];
    }

    template<typename Attribute>
    auto Write(ParticleAttributeKey<Attribute> key) -> typename Attribute::Value&
        requires(! ParticleComponentAttribute<Attribute> &&
                 ! same_as<Attribute, SlotStateAttribute>)
    {
        CheckVersion();
        return m_storage->ValuesMut(key)[m_slot.index];
    }

    template<ParticleComponentAttribute Attribute>
    void Write(ParticleAttributeKey<Attribute> key, const Eigen::Vector3f& value) {
        CheckVersion();
        m_storage->ValuesMut(key).Set(m_slot.index, value);
    }

    auto Slot() const noexcept -> ParticleSlot { return m_slot; }

private:
    void CheckVersion() const {
        if (m_storage->StructureVersion() != m_version) {
            rstd::panic { "particle slot writer used after structural mutation" };
        }
    }

    ParticleStorage* m_storage;
    ParticleSlot     m_slot;
    u64              m_version;
};

inline ParticleSchemaBuilder::ParticleSchemaBuilder() {
    auto state =
        Register<SlotStateAttribute>("slot_state"_str, "framework"_str, ParticleSlotState {});
    if (state.is_err()) rstd::panic { "failed to register particle slot state" };
    m_slot_state_key = state.unwrap();

    auto position =
        Register<PositionAttribute>("position"_str, "framework"_str, Eigen::Vector3f::Zero());
    if (position.is_err()) rstd::panic { "failed to register particle position" };
    m_position_key = position.unwrap();
}

inline auto ParticleSchema::CreateStorage() const -> ParticleStorage {
    auto attributes = Vec<Box<dyn<ParticleAttribute>>>::with_capacity(m_factories.len());
    for (const auto& factory : m_factories) attributes.push(factory->Create());
    return ParticleStorage(rstd::move(attributes), m_slot_state_key, m_position_key);
}

} // namespace owe::particle

export namespace rstd
{

template<>
struct Impl<fmt::Display, owe::particle::ParticleSchemaError>
    : ImplBase<owe::particle::ParticleSchemaError> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        return formatter.write_fmt(fmt::Arguments::make("{}", this->self().message));
    }
};

template<>
struct Impl<fmt::Debug, owe::particle::ParticleSchemaError>
    : ImplBase<owe::particle::ParticleSchemaError> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        return formatter.write_fmt(
            fmt::Arguments::make("ParticleSchemaError({})", this->self().message));
    }
};

template<>
struct Impl<error::Error, owe::particle::ParticleSchemaError>
    : DefaultInImpl<error::Error, owe::particle::ParticleSchemaError> {};

} // namespace rstd

static_assert(rstd::Impled<owe::particle::ParticleSchemaError, rstd::error::Error>);
