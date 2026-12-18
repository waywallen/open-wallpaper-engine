module;
#include <rstd/enum.hpp>

export module wescene.scene;
export import vrento;
import eigen;
import rstd;
import wescene.core;
import wescene.json;
import wescene.types;
import wescene.spec_names;

// SceneLight + SceneLightType live in this partition. Re-exported here so
// existing `import wescene.scene` consumers see them transparently.
export import :visibility;
export import :lighting;
export import :id;
export import :runtime;
export import :uniform;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::any::Any;
using rstd::collections::BTreeMap;
using rstd::collections::BTreeSet;
using rstd::collections::HashMap;
using rstd::collections::HashSet;
using rstd::hash::DefaultHasher;
using rstd::hash::hash_into;
using rstd::sync::Arc;
using rstd::sync::atomic::Atomic;
using rstd::sync::atomic::Ordering;

export namespace owe
{

// Share of a texture's width and height that stays visible when it covers a layer.
inline auto CoverUvExtent(rstd::array<float, 2> layer, rstd::array<float, 2> texture)
    -> rstd::array<float, 2> {
    const float lw = layer[usize()], lh = layer[usize(1)];
    const float tw = texture[usize()], th = texture[usize(1)];
    if (lw <= 0.0f || lh <= 0.0f || tw <= 0.0f || th <= 0.0f) return { 1.0f, 1.0f };
    const float ratio = (lw * th) / (lh * tw);
    if (ratio < 1.0f) return { ratio, 1.0f };
    return { 1.0f, 1.0f / ratio };
}

// ============================================================================
// SceneShader.h
// ============================================================================

struct ShaderAttribute {
public:
    String          name;
    u32             location;
    ShaderAttribute clone() const { return { .name = name.clone(), .location = location }; }
    void            clone_from(const ShaderAttribute& other) { *this = other.clone(); }
};

struct SceneSamplerBinding {
    rstd::size_t texture_slot { 0 };
    String       shader_member;

    bool                operator==(const SceneSamplerBinding&) const = default;
    SceneSamplerBinding clone() const {
        return { .texture_slot = texture_slot, .shader_member = shader_member.clone() };
    }
    void clone_from(const SceneSamplerBinding& other) { *this = other.clone(); }
};

enum class SceneShaderUniformBlockScope : rstd::uint8_t
{
    Shared,
    Local,
};

struct SceneShaderUniformBlockInterface {
    String                       name;
    u32                          set {};
    u32                          binding {};
    SceneShaderUniformBlockScope scope { SceneShaderUniformBlockScope::Local };
    u64                          identity {};

    bool operator==(const SceneShaderUniformBlockInterface&) const = default;
    SceneShaderUniformBlockInterface clone() const {
        return { .name     = name.clone(),
                 .set      = set,
                 .binding  = binding,
                 .scope    = scope,
                 .identity = identity };
    }
    void clone_from(const SceneShaderUniformBlockInterface& other) { *this = other.clone(); }
};

struct SceneShaderDescriptorBindingInterface {
    String name;
    u32    binding {};
    u32    descriptor_type {};
    u32    descriptor_count { u32(1) };
    u32    stage_flags {};

    bool operator==(const SceneShaderDescriptorBindingInterface&) const = default;
    SceneShaderDescriptorBindingInterface clone() const {
        return { .name             = name.clone(),
                 .binding          = binding,
                 .descriptor_type  = descriptor_type,
                 .descriptor_count = descriptor_count,
                 .stage_flags      = stage_flags };
    }
    void clone_from(const SceneShaderDescriptorBindingInterface& other) { *this = other.clone(); }
};

struct SceneShaderDescriptorSetInterface {
    u32                                        set {};
    bool                                       push_descriptor { false };
    u64                                        identity {};
    Vec<SceneShaderDescriptorBindingInterface> bindings;

    bool operator==(const SceneShaderDescriptorSetInterface&) const = default;
    SceneShaderDescriptorSetInterface clone() const {
        return { .set             = set,
                 .push_descriptor = push_descriptor,
                 .identity        = identity,
                 .bindings        = bindings.clone() };
    }
    void clone_from(const SceneShaderDescriptorSetInterface& other) { *this = other.clone(); }
};

struct SceneShaderStage {
    String     entry_point;
    ShaderType stage;
    ShaderCode spirv;
};

class SceneShaderReflection {
public:
    SceneShaderReflection(Vec<SceneShaderStage> stages, vrento::vulkan::ShaderReflected reflected)
        : m_stages(rstd::move(stages)), m_reflected(rstd::move(reflected)) {}

    auto Stages() const -> slice<SceneShaderStage> { return m_stages.as_slice(); }
    auto Reflected() const -> const vrento::vulkan::ShaderReflected& { return m_reflected; }

    bool Matches(slice<ShaderCode> codes) const {
        if (codes.len() != m_stages.len()) return false;
        for (usize i {}; i < codes.len(); ++i) {
            if (codes[i] != m_stages[i].spirv) return false;
        }
        return true;
    }

private:
    const Vec<SceneShaderStage>           m_stages;
    const vrento::vulkan::ShaderReflected m_reflected;
};

struct SceneShaderDesc {
    u32                    id { 0 };
    String                 name;
    ShaderMatrixConvention matrix_convention { ShaderMatrixConvention::ColumnVector };
    ShaderMatrixAbi        matrix_abi { ShaderMatrixAbi::NativeSpirv };

    Vec<ShaderCode>                    codes;
    Option<Arc<SceneShaderReflection>> reflection;

    Vec<ShaderAttribute>                   attrs;
    Vec<SceneSamplerBinding>               sampler_bindings;
    Vec<SceneShaderUniformBlockInterface>  uniform_blocks;
    Vec<SceneShaderDescriptorSetInterface> descriptor_sets;
    SceneShaderDefaults                    default_uniforms;
};

class SceneShader {
public:
    explicit SceneShader(SceneShaderDesc desc = {});

    const u32                                    id;
    const String                                 name;
    const ShaderMatrixConvention                 matrix_convention;
    const ShaderMatrixAbi                        matrix_abi;
    const Vec<ShaderCode>                        codes;
    const Option<Arc<SceneShaderReflection>>     reflection;
    const Vec<ShaderAttribute>                   attrs;
    const Vec<SceneSamplerBinding>               sampler_bindings;
    const Vec<SceneShaderUniformBlockInterface>  uniform_blocks;
    const Vec<SceneShaderDescriptorSetInterface> descriptor_sets;
    SceneShaderDefaults                          default_uniforms;

    auto ContentVersion() const -> u64 { return m_content_version; }

    ref<str> SamplerMember(rstd::size_t texture_slot) const {
        for (const auto& binding : sampler_bindings) {
            if (binding.texture_slot == texture_slot) return binding.shader_member.as_str();
        }
        return ""_str;
    }

private:
    auto      ComputeContentVersion() const -> u64;
    const u64 m_content_version;
};

inline usize SceneShaderStageCodeHash(const ShaderCode& code) {
    return rstd::as_cast<usize>(code.content_hash());
}

inline usize SceneShaderCodeHash(slice<ShaderCode> codes) {
    DefaultHasher seed;
    hash_into(codes.len().to_primitive(), seed);
    for (const auto& code : codes) {
        hash_into(SceneShaderStageCodeHash(code).to_primitive(), seed);
    }
    return rstd::as_cast<usize>(seed.finish());
}

inline auto SceneShader::ComputeContentVersion() const -> u64 {
    DefaultHasher seed;
    hash_into(SceneShaderCodeHash(codes.as_slice()), seed);
    hash_into(static_cast<unsigned>(matrix_convention), seed);
    hash_into(static_cast<unsigned>(matrix_abi), seed);
    hash_into(descriptor_sets.len(), seed);
    for (const auto& set : descriptor_sets) {
        hash_into(set.set.to_primitive(), seed);
        hash_into(set.identity.to_primitive(), seed);
        hash_into(set.push_descriptor, seed);
        hash_into(set.bindings.len(), seed);
        for (const auto& binding : set.bindings) {
            hash_into(binding.name, seed);
            hash_into(binding.binding, seed);
            hash_into(binding.descriptor_type, seed);
            hash_into(binding.descriptor_count, seed);
            hash_into(binding.stage_flags, seed);
        }
    }
    hash_into(uniform_blocks.len(), seed);
    for (const auto& block : uniform_blocks) {
        hash_into(block.name, seed);
        hash_into(block.set.to_primitive(), seed);
        hash_into(block.binding.to_primitive(), seed);
        hash_into(block.identity.to_primitive(), seed);
        hash_into(static_cast<unsigned>(block.scope), seed);
    }
    return rstd::as_cast<u64>(rstd::as_cast<usize>(seed.finish()));
}

inline SceneShader::SceneShader(SceneShaderDesc desc)
    : id(desc.id),
      name(rstd::move(desc.name)),
      matrix_convention(desc.matrix_convention),
      matrix_abi(desc.matrix_abi),
      codes(rstd::move(desc.codes)),
      reflection(rstd::move(desc.reflection)),
      attrs(rstd::move(desc.attrs)),
      sampler_bindings(rstd::move(desc.sampler_bindings)),
      uniform_blocks(rstd::move(desc.uniform_blocks)),
      descriptor_sets(rstd::move(desc.descriptor_sets)),
      default_uniforms(rstd::move(desc.default_uniforms)),
      m_content_version(ComputeContentVersion()) {}

struct SceneShaderTextureCompileInfo {
    bool                 enabled { false };
    rstd::array<bool, 4> components { false, false, false, false };
};

struct SceneShaderVariantStage {
    ShaderType               stage { ShaderType::VERTEX };
    String                   source_key;
    String                   source;
    BTreeSet<u32>            active_texture_slots;
    BTreeMap<String, String> uniforms;
    usize                    code_hash { 0 };
    SceneShaderVariantStage  clone() const {
        return { .stage                = stage,
                 .source_key           = source_key.clone(),
                 .source               = source.clone(),
                 .active_texture_slots = active_texture_slots.clone(),
                 .uniforms             = uniforms.clone(),
                 .code_hash            = code_hash };
    }
    void clone_from(const SceneShaderVariantStage& other) { *this = other.clone(); }
};

struct SceneShaderDefaultTexture {
    i32                       slot {};
    String                    texture;
    SceneShaderDefaultTexture clone() const { return { .slot = slot, .texture = texture.clone() }; }
    void clone_from(const SceneShaderDefaultTexture& other) { *this = other.clone(); }
};

// Compilation owns this draft; materials retain only the frozen SceneShaderVariant.
struct SceneShaderVariantDesc {
    String scene_id;
    String shader_name;

    BTreeMap<String, String>               input_combos;
    BTreeMap<String, String>               resolved_combos;
    BTreeMap<String, String>               uniform_aliases;
    SceneShaderDefaults                    default_uniforms;
    Vec<SceneShaderDefaultTexture>         default_textures;
    Vec<String>                            texture_slots;
    Vec<SceneSamplerBinding>               sampler_bindings;
    Vec<SceneShaderUniformBlockInterface>  uniform_blocks;
    Vec<SceneShaderDescriptorSetInterface> descriptor_sets;

    Vec<SceneShaderTextureCompileInfo> texture_infos;
    Vec<SceneShaderVariantStage>       stages;
    usize                              descriptor_layout_hash { 0 };
    bool                               geometry_shader_enabled { false };

    SceneShaderVariantDesc clone() const {
        return {
            .scene_id                = scene_id.clone(),
            .shader_name             = shader_name.clone(),
            .input_combos            = input_combos.clone(),
            .resolved_combos         = resolved_combos.clone(),
            .uniform_aliases         = uniform_aliases.clone(),
            .default_uniforms        = default_uniforms.clone(),
            .default_textures        = default_textures.clone(),
            .texture_slots           = texture_slots.clone(),
            .sampler_bindings        = sampler_bindings.clone(),
            .uniform_blocks          = uniform_blocks.clone(),
            .descriptor_sets         = descriptor_sets.clone(),
            .texture_infos           = texture_infos.clone(),
            .stages                  = stages.clone(),
            .descriptor_layout_hash  = descriptor_layout_hash,
            .geometry_shader_enabled = geometry_shader_enabled,
        };
    }
    void clone_from(const SceneShaderVariantDesc& other) { *this = other.clone(); }

    bool Valid() const { return ! shader_name.is_empty() && ! stages.is_empty(); }
};

class SceneShaderVariant {
    struct Storage {
        explicit Storage(SceneShaderVariantDesc desc): description(rstd::move(desc)) {}
        const SceneShaderVariantDesc description;
    };

public:
    SceneShaderVariant() = default;
    SceneShaderVariant(SceneShaderVariant&& other) noexcept: m_storage(other.m_storage.take()) {}
    auto operator=(SceneShaderVariant&& other) noexcept -> SceneShaderVariant& {
        if (this != &other) m_storage = other.m_storage.take();
        return *this;
    }

    static auto from(SceneShaderVariantDesc desc) -> SceneShaderVariant {
        return SceneShaderVariant(Arc<Storage>::make(rstd::move(desc)));
    }

    auto Description() const -> const SceneShaderVariantDesc& {
        if (m_storage.is_some()) return (**m_storage).description;
        static const SceneShaderVariantDesc empty;
        return empty;
    }

    bool Valid() const { return m_storage.is_some() && Description().Valid(); }
    auto clone() const -> SceneShaderVariant {
        return m_storage.is_some() ? SceneShaderVariant(m_storage->clone()) : SceneShaderVariant();
    }
    void clone_from(const SceneShaderVariant& other) { *this = other.clone(); }

private:
    explicit SceneShaderVariant(Arc<Storage> storage): m_storage(Some(rstd::move(storage))) {}
    Option<Arc<Storage>> m_storage;
};

// ============================================================================
// SceneTexture.h
// ============================================================================

struct SceneTexture {
    String                               url;
    TextureSample                        sample;
    bool                                 isSprite { false };
    bool                                 isVideo { false };
    SpriteAnimation                      spriteAnim;
    vrento::resource::TextureResourceRef resource;
    auto                                 clone() const -> SceneTexture {
        return { url.clone(), sample, isSprite, isVideo, spriteAnim.clone(), resource.clone() };
    }
};

// ============================================================================
// SceneRenderTarget.h
// ============================================================================

enum class SceneRenderTargetKind
{
    Color,
    DepthSampled,
};

struct SceneRenderTarget {
    struct Bind {
        bool   enable { false };
        String name;
        bool   screen { false };
        double scale { 1.0 };
        auto   clone() const -> Bind { return { enable, name.clone(), screen, scale }; }
    };

    i32 width {};
    i32 height {};
    // Keep authored layout dimensions separate from backend-limited allocation dimensions.
    i32                   physical_width {};
    i32                   physical_height {};
    bool                  allowReuse { false };
    bool                  withDepth { false };
    bool                  sample_depth { false };
    SceneRenderTargetKind kind { SceneRenderTargetKind::Color };
    float                 depth_clear_value { 1.0f };
    bool                  has_mipmap { false };
    unsigned              mipmap_level { 1 };
    // 1 disables MSAA; only screen RT is opted-in by VulkanRender at init.
    unsigned      sample_count { 1 };
    TextureFormat format { TextureFormat::RGBA8 };
    TextureSample sample { TextureWrap::CLAMP_TO_EDGE,
                           TextureWrap::CLAMP_TO_EDGE,
                           TextureFilter::LINEAR,
                           TextureFilter::LINEAR };
    Bind          bind {};

    // Force VK_ATTACHMENT_LOAD_OP_CLEAR with transparent clear color on
    // every pass that writes to this RT. Needed for per-layer compose RTs
    // where the only writer is a Translucent draw and so the default
    // load-op (LOAD) would leak the previous frame's pixels through —
    // visible as ghosting when the rendered string changes (e.g. clock
    // text "12:00" → "12:01" leaves "12:00"'s glyphs underneath).
    bool force_clear { false };
    bool clear_on_first_write { false };
    bool initialize_transparent { false };
    // Later graph versions of this RT keep earlier color content. Use this
    // for composition targets, not transient effect outputs.
    bool preserve_on_write { false };
    // Blended draws may preserve backdrop alpha; replacement draws still initialize RGBA.
    Option<bool> blend_alpha_write;

    vrento::resource::TextureResourceRef resource, msaa_resource, depth_resource;
    auto request(ref<str>                             name,
                 vrento::resource::TextureRequestKind type =
                     vrento::resource::TextureRequestKind::RenderTarget,
                 u32 samples = u32(1)) const -> vrento::resource::TextureRequest {
        const bool depth = type == vrento::resource::TextureRequestKind::DepthAttachment ||
                           kind == SceneRenderTargetKind::DepthSampled;
        vrento::resource::TextureDefinition definition {
            .width      = PhysicalWidth(),
            .height     = PhysicalHeight(),
            .usage      = depth ? vrento::resource::TextureUsage::DepthAttachment
                                : vrento::resource::TextureUsage::Color,
            .format     = depth ? TextureFormat::D32F : format,
            .sample     = type == vrento::resource::TextureRequestKind::DepthAttachment
                              ? TextureSample { TextureWrap::CLAMP_TO_EDGE,
                                                TextureWrap::CLAMP_TO_EDGE,
                                                TextureFilter::NEAREST,
                                                TextureFilter::NEAREST }
                              : sample,
            .mip_levels = type == vrento::resource::TextureRequestKind::DepthAttachment
                              ? u32(1)
                              : u32(mipmap_level),
            .samples    = samples
        };
        if ((kind == SceneRenderTargetKind::DepthSampled &&
             type == vrento::resource::TextureRequestKind::RenderTarget) ||
            (sample_depth && type == vrento::resource::TextureRequestKind::DepthAttachment))
            definition.usage = definition.usage | vrento::resource::TextureUsage::Sampled;
        auto content =
            vrento::resource::TextureContentFlag(vrento::resource::TextureContent::SourceDefined);
        if (initialize_transparent && type == vrento::resource::TextureRequestKind::RenderTarget)
            content |= vrento::resource::TextureContentFlag(
                vrento::resource::TextureContent::InitializeTransparent);
        return { .kind       = type,
                 .name       = String::make(name),
                 .definition = Some(definition),
                 .lifetime   = type == vrento::resource::TextureRequestKind::RenderTargetMsaa
                                   ? vrento::resource::TextureLifetimeClass::Dedicated
                               : allowReuse ? vrento::resource::TextureLifetimeClass::FrameLocal
                                            : vrento::resource::TextureLifetimeClass::Retained,
                 .content    = content };
    }
    auto clone() const -> SceneRenderTarget {
        return { .width                  = width,
                 .height                 = height,
                 .physical_width         = physical_width,
                 .physical_height        = physical_height,
                 .allowReuse             = allowReuse,
                 .withDepth              = withDepth,
                 .sample_depth           = sample_depth,
                 .kind                   = kind,
                 .depth_clear_value      = depth_clear_value,
                 .has_mipmap             = has_mipmap,
                 .mipmap_level           = mipmap_level,
                 .sample_count           = sample_count,
                 .format                 = format,
                 .sample                 = sample,
                 .bind                   = bind.clone(),
                 .force_clear            = force_clear,
                 .clear_on_first_write   = clear_on_first_write,
                 .initialize_transparent = initialize_transparent,
                 .preserve_on_write      = preserve_on_write,
                 .blend_alpha_write      = blend_alpha_write,
                 .resource               = resource.clone(),
                 .msaa_resource          = msaa_resource.clone(),
                 .depth_resource         = depth_resource.clone() };
    }

    i32 PhysicalWidth() const { return physical_width > i32() ? physical_width : width; }
    i32 PhysicalHeight() const { return physical_height > i32() ? physical_height : height; }
};

// ============================================================================
// SceneIndexArray.h
// ============================================================================

using SceneIndexArray        = vrento::IndexArray;
using SceneVertexWriter      = vrento::VertexWriter;
using SceneVertexWriteResult = vrento::VertexWriteResult;

class SceneVertexArray : public vrento::VertexArray {
public:
    using vrento::VertexArray::VertexArray;
    using SceneVertexAttribute = vrento::VertexArray::VertexAttribute;
    bool GetOption(ref<str> name) const {
        auto found = m_options.get(name);
        return found.is_some() && **found;
    }
    void SetOption(ref<str> name, bool value) { (void)m_options.insert(rstd::into(name), value); }

private:
    HashMap<String, bool> m_options;
};

// Build a SceneVertexAttribute vector from compile-time VertexAttrSpec literals.
// Lets callsites write `MakeAttrSet({VAttr::Position, VAttr::TexCoord})` instead
// of hand-typing string/type pairs.
inline Vec<SceneVertexArray::SceneVertexAttribute> MakeAttrSet(slice<VertexAttrSpec> specs) {
    auto out = Vec<SceneVertexArray::SceneVertexAttribute>::with_capacity(specs.len());
    for (const auto& s : specs) out.push({ rstd::into(s.name), s.type, s.padding });
    return out;
}

inline Vec<SceneVertexArray::SceneVertexAttribute>
MakeAttrSet(initializer_list<VertexAttrSpec> specs) {
    return MakeAttrSet(slice<VertexAttrSpec>::from_raw_parts(specs.begin(), usize(specs.size())));
}

// ============================================================================
// SceneMaterial.h
// ============================================================================

struct SceneAnimationCurve;
struct SceneAnimationTrack;
class SceneAnimationPlayback;
class SceneNode;

struct SceneShaderValueAnimation {
    ShaderValue                      base;
    Option<Arc<SceneAnimationTrack>> track;

    auto Share() const -> SceneShaderValueAnimation;
};

using SceneShaderValueAnimationMap = BTreeMap<String, SceneShaderValueAnimation>;

struct SceneMaterialCustomShader {
    Option<Arc<SceneShader>>     shader;
    ShaderValues                 constValues;
    SceneShaderValueAnimationMap valueAnimations;
    Vec<String>                  owned_parameters;
    Option<SceneShaderVariant>   variant;
    u64                          value_version { 1 };

    auto Clone() const -> SceneMaterialCustomShader;
    bool OwnsParameter(ref<str> name) const {
        for (const auto& parameter : owned_parameters)
            if (parameter.as_str() == name) return true;
        return false;
    }
};

struct SceneMaterialTextureMetadata {
    bool                  has_extent { false };
    rstd::array<float, 2> source_extent { 0.0f, 0.0f };
    rstd::array<float, 2> sample_extent { 0.0f, 0.0f };
};

enum class SceneMaterialTextureDependency
{
    Empty,
    Imported,
    RenderTarget,
    LinkRenderTarget,
    MipMappedFramebuffer,
};

enum class SceneMaterialTextureSourceKind
{
    Empty,
    Imported,
    SceneSurface,
    LayerPrevious,
    LayerStage,
    LayerOutput,
    EffectLocal,
    DepthAttachment,
    MipMappedFramebuffer,
    UnsupportedSpecial,
};

struct SceneMaterialTextureSource {
    SceneMaterialTextureSource() = default;
    SceneMaterialTextureSource(const SceneMaterialTextureSource& other)
        : kind(other.kind),
          key(other.key.clone()),
          binding_key(other.binding_key.clone()),
          layer(other.layer),
          effect(other.effect),
          wallpaper_layer(other.wallpaper_layer) {}
    SceneMaterialTextureSource(SceneMaterialTextureSource&&) noexcept = default;
    SceneMaterialTextureSource& operator=(const SceneMaterialTextureSource& other) {
        if (this == &other) return *this;
        kind            = other.kind;
        key             = other.key.clone();
        binding_key     = other.binding_key.clone();
        layer           = other.layer;
        effect          = other.effect;
        wallpaper_layer = other.wallpaper_layer;
        return *this;
    }
    SceneMaterialTextureSource& operator=(SceneMaterialTextureSource&&) noexcept = default;

    SceneMaterialTextureSourceKind kind { SceneMaterialTextureSourceKind::Empty };
    String                         key;
    String                         binding_key;
    Option<SceneNodeId>            layer;
    Option<SceneEffectId>          effect;
    i32                            wallpaper_layer { -1 };
};

inline SceneMaterialTextureDependency ClassifySceneMaterialTexture(ref<str> texture) {
    if (texture.is_empty()) return SceneMaterialTextureDependency::Empty;
    auto text = texture;
    if (IsSpecLinkTex(text)) return SceneMaterialTextureDependency::LinkRenderTarget;
    if (text.starts_with(WE_MIP_MAPPED_FRAME_BUFFER))
        return SceneMaterialTextureDependency::MipMappedFramebuffer;
    if (IsSpecTex(text)) return SceneMaterialTextureDependency::RenderTarget;
    return SceneMaterialTextureDependency::Imported;
}

inline bool IsLocalSceneMaterialTextureDependency(SceneMaterialTextureDependency dep) {
    return dep == SceneMaterialTextureDependency::Empty ||
           dep == SceneMaterialTextureDependency::Imported;
}

inline bool CanRefreshSceneMaterialTextureBinding(ref<str> old_texture, ref<str> new_texture,
                                                  ref<str> pass_output = ""_str) {
    if (old_texture == new_texture) return true;
    if ((! old_texture.is_empty() && old_texture == pass_output) ||
        (! new_texture.is_empty() && new_texture == pass_output))
        return false;
    auto old_dep = ClassifySceneMaterialTexture(old_texture);
    auto new_dep = ClassifySceneMaterialTexture(new_texture);
    return IsLocalSceneMaterialTextureDependency(old_dep) &&
           IsLocalSceneMaterialTextureDependency(new_dep);
}

using SceneMaterialDirtyFlags = rstd::uint32_t;

enum class SceneMaterialDirty : SceneMaterialDirtyFlags
{
    Resources       = 1u << 0u,
    Pipeline        = 1u << 1u,
    Graph           = 1u << 2u,
    TextureBindings = 1u << 3u,
};

inline constexpr SceneMaterialDirtyFlags SceneMaterialDirtyNone { 0u };
inline constexpr SceneMaterialDirtyFlags SceneMaterialDirtyResources {
    static_cast<SceneMaterialDirtyFlags>(SceneMaterialDirty::Resources),
};
inline constexpr SceneMaterialDirtyFlags SceneMaterialDirtyPipeline {
    static_cast<SceneMaterialDirtyFlags>(SceneMaterialDirty::Pipeline),
};
inline constexpr SceneMaterialDirtyFlags SceneMaterialDirtyGraph {
    static_cast<SceneMaterialDirtyFlags>(SceneMaterialDirty::Graph),
};
inline constexpr SceneMaterialDirtyFlags SceneMaterialDirtyTextureBindings {
    static_cast<SceneMaterialDirtyFlags>(SceneMaterialDirty::TextureBindings),
};
inline constexpr SceneMaterialDirtyFlags SceneMaterialDirtyAll {
    SceneMaterialDirtyResources | SceneMaterialDirtyPipeline | SceneMaterialDirtyGraph |
        SceneMaterialDirtyTextureBindings,
};

inline bool SceneShaderVariantHasActiveTextureMetadata(const SceneShaderVariantDesc& desc) {
    for (const auto& stage : desc.stages) {
        if (! stage.active_texture_slots.is_empty()) return true;
    }
    return false;
}

inline BTreeSet<u32> SceneShaderVariantActiveTextureSlots(const SceneShaderVariantDesc& desc) {
    BTreeSet<u32> slots;
    for (const auto& stage : desc.stages) {
        for (const auto slot : stage.active_texture_slots.iter()) (void)slots.insert(*slot);
    }
    return slots;
}

inline BTreeMap<String, String>
SceneShaderVariantUniformLayout(const SceneShaderVariantDesc& desc) {
    BTreeMap<String, String> uniforms;
    for (const auto& stage : desc.stages) {
        for (const auto& [name, ty] : stage.uniforms.iter())
            (void)uniforms.insert(name->clone(), ty->clone());
    }
    return uniforms;
}

inline bool SameSceneShaderVariantStageSet(const SceneShaderVariantDesc& lhs,
                                           const SceneShaderVariantDesc& rhs) {
    if (lhs.stages.len() != rhs.stages.len()) return false;
    for (usize i {}; i < lhs.stages.len(); ++i) {
        if (lhs.stages[i].stage != rhs.stages[i].stage) return false;
    }
    return true;
}

inline bool SameSceneShaderVariantUniformShape(const SceneShaderVariantDesc& lhs,
                                               const SceneShaderVariantDesc& rhs) {
    auto lhs_layout = SceneShaderVariantUniformLayout(lhs);
    auto rhs_layout = SceneShaderVariantUniformLayout(rhs);
    if (! lhs_layout.is_empty() || ! rhs_layout.is_empty()) return lhs_layout == rhs_layout;

    if (lhs.default_uniforms.len() != rhs.default_uniforms.len()) return false;
    for (const auto& [name, value] : lhs.default_uniforms.iter()) {
        auto it = rhs.default_uniforms.get(name->as_str());
        if (it.is_none() || (**it).size() != value->size()) return false;
    }
    return true;
}

inline bool SceneShaderVariantHasCodeHashes(const SceneShaderVariantDesc& desc) {
    for (const auto& stage : desc.stages) {
        if (stage.code_hash != usize()) return true;
    }
    return false;
}

inline bool SameSceneShaderVariantCodeHashes(const SceneShaderVariantDesc& lhs,
                                             const SceneShaderVariantDesc& rhs) {
    const bool lhs_has_hashes = SceneShaderVariantHasCodeHashes(lhs);
    const bool rhs_has_hashes = SceneShaderVariantHasCodeHashes(rhs);
    if (! lhs_has_hashes && ! rhs_has_hashes) return true;
    if (lhs.stages.len() != rhs.stages.len()) return false;
    for (usize i {}; i < lhs.stages.len(); ++i) {
        if (lhs.stages[i].code_hash != rhs.stages[i].code_hash) return false;
    }
    return true;
}

inline bool SameSceneShaderVariantDescriptorLayout(const SceneShaderVariantDesc& lhs,
                                                   const SceneShaderVariantDesc& rhs) {
    if (lhs.descriptor_layout_hash == usize() && rhs.descriptor_layout_hash == usize()) return true;
    return lhs.descriptor_layout_hash == rhs.descriptor_layout_hash;
}

inline SceneMaterialDirtyFlags
ClassifySceneShaderVariantMutation(const SceneShaderVariantDesc& current,
                                   const SceneShaderVariantDesc& next) {
    if (! current.Valid() || ! next.Valid()) return SceneMaterialDirtyGraph;
    if (current.shader_name != next.shader_name) return SceneMaterialDirtyGraph;
    if (SceneShaderVariantHasActiveTextureMetadata(current) ||
        SceneShaderVariantHasActiveTextureMetadata(next)) {
        auto current_slots = SceneShaderVariantActiveTextureSlots(current);
        auto next_slots    = SceneShaderVariantActiveTextureSlots(next);
        if (current_slots.len() != next_slots.len() || current_slots.iter().any([&](auto slot) {
                return ! next_slots.contains(*slot);
            }))
            return SceneMaterialDirtyGraph;
    }

    SceneMaterialDirtyFlags flags = SceneMaterialDirtyNone;
    if (! SameSceneShaderVariantStageSet(current, next)) flags |= SceneMaterialDirtyPipeline;
    if (! SameSceneShaderVariantUniformShape(current, next)) {
        flags |= SceneMaterialDirtyResources | SceneMaterialDirtyPipeline;
    }
    if (current.default_uniforms != next.default_uniforms) flags |= SceneMaterialDirtyResources;
    if (current.resolved_combos != next.resolved_combos ||
        current.input_combos != next.input_combos ||
        current.texture_infos.len() != next.texture_infos.len() ||
        current.geometry_shader_enabled != next.geometry_shader_enabled) {
        flags |= SceneMaterialDirtyResources | SceneMaterialDirtyPipeline;
    }
    if (current.sampler_bindings != next.sampler_bindings) {
        flags |= SceneMaterialDirtyResources;
    }
    if (! SameSceneShaderVariantCodeHashes(current, next)) flags |= SceneMaterialDirtyPipeline;
    if (! SameSceneShaderVariantDescriptorLayout(current, next)) {
        flags |= SceneMaterialDirtyResources | SceneMaterialDirtyPipeline;
    }
    if (current.stages.len() == next.stages.len()) {
        for (usize i {}; i < current.stages.len(); ++i) {
            if (current.stages[i].source_key != next.stages[i].source_key ||
                current.stages[i].source != next.stages[i].source) {
                flags |= SceneMaterialDirtyPipeline;
                break;
            }
        }
    }
    return flags;
}

struct SceneMaterial {
public:
    SceneMaterial() = default;
    SceneMaterial(const SceneMaterial& other) { copyFrom(other); }
    SceneMaterial(SceneMaterial&& other) noexcept { moveFrom(rstd::move(other)); }
    SceneMaterial& operator=(const SceneMaterial& other) {
        if (this != &other) copyFrom(other);
        return *this;
    }
    SceneMaterial& operator=(SceneMaterial&& other) noexcept {
        if (this != &other) moveFrom(rstd::move(other));
        return *this;
    }

    void SetDirty(SceneMaterialDirtyFlags flags) { m_dirty_flags.fetch_or(flags); }
    void SetResourceDirty() { SetDirty(SceneMaterialDirtyResources); }
    void SetPipelineDirty() { SetDirty(SceneMaterialDirtyPipeline); }
    void SetGraphDirty() { SetDirty(SceneMaterialDirtyGraph); }
    void SetTextureBindingsDirty() { SetDirty(SceneMaterialDirtyTextureBindings); }
    SceneMaterialDirtyFlags DirtyFlags() const { return m_dirty_flags.load(); }
    SceneMaterialDirtyFlags
    ConsumeDirtyFlags(SceneMaterialDirtyFlags mask = SceneMaterialDirtyAll) {
        SceneMaterialDirtyFlags old = m_dirty_flags.load();
        while (! m_dirty_flags.compare_exchange_weak(old, old & ~mask)) {
        }
        return old & mask;
    }

    bool SetBlendMode(BlendMode value) {
        auto state       = Pipeline();
        state.blend_mode = value;
        return SetPipeline(rstd::move(state));
    }
    bool SetDepthTest(bool value) {
        auto state       = Pipeline();
        state.depth_test = value;
        return SetPipeline(rstd::move(state));
    }
    bool SetDepthWrite(bool value) {
        auto state        = Pipeline();
        state.depth_write = value;
        return SetPipeline(rstd::move(state));
    }
    bool SetDepthCompare(CompareOp value) {
        auto state          = Pipeline();
        state.depth_compare = value;
        return SetPipeline(rstd::move(state));
    }
    bool SetCullMode(CullMode value) {
        auto state      = Pipeline();
        state.cull_mode = value;
        return SetPipeline(rstd::move(state));
    }
    const vrento::MaterialPipelineDesc& Pipeline() const { return m_pipeline.Value(); }
    u64                                 PipelineRevision() const { return m_pipeline.Revision(); }
    auto PipelineSnapshot() const -> vrento::MaterialPipelineSnapshot {
        return m_pipeline.Snapshot();
    }
    bool SetPipeline(vrento::MaterialPipelineDesc value) {
        const bool graph_changed =
            Pipeline().UsesDepthAttachment() != value.UsesDepthAttachment() ||
            Pipeline().depth_test != value.depth_test ||
            Pipeline().depth_write != value.depth_write ||
            ((Pipeline().depth_test || value.depth_test) &&
             Pipeline().blend_mode != value.blend_mode);
        if (! m_pipeline.Set(rstd::move(value))) return false;
        SetPipelineDirty();
        if (graph_changed) SetGraphDirty();
        return true;
    }
    bool SetShaderValue(ref<str> uniform_name, const ShaderValue& value) {
        if (! SetShaderValueLocal(uniform_name, value, true)) return false;
        MirrorShaderValueToShadow(uniform_name, **customShader.constValues.get(uniform_name), true);
        return true;
    }
    void SetShadowVariant(Arc<SceneMaterial> variant) {
        shadow_variant = Some(rstd::move(variant));
        if (customShader.shader) {
            for (const auto& [name, value] : (*customShader.shader)->default_uniforms.iter()) {
                MirrorShaderValueToShadow(name->as_str(), *value, true);
            }
        }
        for (const auto& [name, value] : customShader.constValues.iter()) {
            MirrorShaderValueToShadow(name->as_str(), *value, true);
        }
    }
    void TouchShaderValues() {
        ++customShader.value_version;
        if (customShader.value_version == u64()) customShader.value_version = u64(1);
    }
    bool SetShaderValueAnimation(String uniform_name, Arc<SceneAnimationTrack> track);
    auto ShaderValueAnimation(ref<str> uniform_name) const -> Option<Arc<SceneAnimationPlayback>>;
    void RegisterAnimations(SceneNode&) const;
    bool TickShaderValueAnimations();
    bool SetShaderVariant(Option<Arc<SceneShader>> shader, SceneShaderVariant variant) {
        if (! shader || ! variant.Valid()) return false;
        const auto&             desc = variant.Description();
        SceneMaterialDirtyFlags flags =
            customShader.variant.is_some()
                ? ClassifySceneShaderVariantMutation(customShader.variant->Description(), desc)
                : SceneMaterialDirtyGraph;
        if (flags == SceneMaterialDirtyNone) return false;
        if (! desc.texture_slots.is_empty() && SceneShaderVariantHasActiveTextureMetadata(desc)) {
            auto previous_textures = rstd::move(textures);
            auto previous_metadata = rstd::move(texture_metadata);
            auto previous_sources  = rstd::move(texture_sources);
            textures               = desc.texture_slots.clone();
            texture_metadata.resize(textures.len(), SceneMaterialTextureMetadata {});
            texture_sources.resize(usize(textures.len()), SceneMaterialTextureSource {});
            for (usize i {}; i < textures.len(); ++i) {
                if (i >= previous_textures.len() || previous_textures[i] != textures[i]) {
                    texture_metadata[i]       = {};
                    texture_sources[usize(i)] = {};
                } else if (i < previous_metadata.len()) {
                    texture_metadata[i] = previous_metadata[i];
                    if (i < previous_sources.len())
                        texture_sources[usize(i)] = previous_sources[usize(i)];
                }
            }
            auto active = SceneShaderVariantActiveTextureSlots(desc);
            for (usize i {}; i < textures.len(); ++i) {
                if (! active.contains(rstd::as_cast<u32>(i))) {
                    textures[i].clear();
                    texture_metadata[i]       = {};
                    texture_sources[usize(i)] = {};
                }
            }
        }
        customShader.shader  = rstd::move(shader);
        customShader.variant = Some(rstd::move(variant));
        SetDirty(flags);
        return true;
    }

    String                            name;
    Vec<String>                       textures;
    Vec<SceneMaterialTextureMetadata> texture_metadata;
    Vec<SceneMaterialTextureSource>   texture_sources;
    Vec<String>                       defines;

    bool hasSprite { false };

    SceneMaterialCustomShader  customShader;
    Option<Arc<SceneMaterial>> shadow_variant;

private:
    bool AcceptsShaderValue(ref<str> uniform_name) const {
        if (customShader.constValues.contains_key(uniform_name)) return true;
        if (customShader.shader &&
            (*customShader.shader)->default_uniforms.contains_key(uniform_name))
            return true;
        if (customShader.variant) {
            for (const auto& stage : customShader.variant->Description().stages) {
                if (stage.uniforms.contains_key(uniform_name)) return true;
            }
        }
        return false;
    }
    bool SetShaderValueLocal(ref<str> uniform_name, const ShaderValue& value,
                             bool update_animation_base) {
        if (uniform_name.is_empty()) return false;
        auto shaped = ShapeShaderValue(uniform_name, value);
        (void)customShader.constValues.insert(rstd::into(uniform_name), shaped);
        if (update_animation_base) {
            auto animation = customShader.valueAnimations.get_mut(uniform_name);
            if (animation.is_some()) (**animation).base = shaped;
        }
        TouchShaderValues();
        return true;
    }
    void MirrorShaderValueToShadow(ref<str> uniform_name, const ShaderValue& value,
                                   bool update_animation_base) {
        if (! shadow_variant || ! (*shadow_variant)->AcceptsShaderValue(uniform_name)) return;
        (void)(*shadow_variant)->SetShaderValueLocal(uniform_name, value, update_animation_base);
    }
    ShaderValue ShapeShaderValue(ref<str> uniform_name, const ShaderValue& value) const {
        if (value.size() == usize()) return value;

        usize target_size {};
        if (auto it = customShader.constValues.get(uniform_name); it.is_some()) {
            target_size = (**it).size();
        }
        if (customShader.shader) {
            if (auto it = (*customShader.shader)->default_uniforms.get(uniform_name);
                it.is_some()) {
                if ((**it).size() > target_size) target_size = (**it).size();
            }
        }
        if (target_size <= value.size() || target_size > usize(4)) return value;

        const auto fill   = value.size() == usize(1) ? value[usize()] : 0.0f;
        auto       shaped = Vec<float>::make();
        shaped.resize(target_size, fill);
        for (usize index {}; index < value.size(); ++index) {
            shaped[index] = value[index];
        }
        return ShaderValue(shaped.as_slice());
    }

    void copyFrom(const SceneMaterial& other) {
        name             = other.name.clone();
        textures         = other.textures.clone();
        texture_metadata = other.texture_metadata.clone();
        texture_sources  = other.texture_sources.clone();
        defines          = other.defines.clone();
        hasSprite        = other.hasSprite;
        customShader     = other.customShader.Clone();
        (void)SetPipeline(other.Pipeline());
        shadow_variant = other.shadow_variant.clone();
        m_dirty_flags.fetch_or(other.m_dirty_flags.load());
    }
    void moveFrom(SceneMaterial&& other) {
        name             = rstd::move(other.name);
        textures         = rstd::move(other.textures);
        texture_metadata = rstd::move(other.texture_metadata);
        texture_sources  = rstd::move(other.texture_sources);
        defines          = rstd::move(other.defines);
        hasSprite        = other.hasSprite;
        customShader     = rstd::move(other.customShader);
        (void)SetPipeline(other.Pipeline());
        shadow_variant = rstd::move(other.shadow_variant);
        m_dirty_flags.fetch_or(other.m_dirty_flags.load());
    }

    Atomic<SceneMaterialDirtyFlags> m_dirty_flags { SceneMaterialDirtyNone };
    vrento::MaterialPipelineState   m_pipeline;
};

// ============================================================================
// SceneMesh.h
// ============================================================================

using SceneMeshDirtyFlags = rstd::uint32_t;

enum class SceneMeshDirty : SceneMeshDirtyFlags
{
    Data   = 1u << 0u,
    Layout = 1u << 1u,
};

inline constexpr SceneMeshDirtyFlags SceneMeshDirtyNone { 0u };
inline constexpr SceneMeshDirtyFlags SceneMeshDirtyData {
    static_cast<SceneMeshDirtyFlags>(SceneMeshDirty::Data),
};
inline constexpr SceneMeshDirtyFlags SceneMeshDirtyLayout {
    static_cast<SceneMeshDirtyFlags>(SceneMeshDirty::Layout),
};
inline constexpr SceneMeshDirtyFlags SceneMeshDirtyAll {
    SceneMeshDirtyData | SceneMeshDirtyLayout,
};

class SceneMesh {
public:
    // Per-part draw ranges into one submesh's index array. When empty, the
    // submesh is drawn as one DrawIndexed call covering all its indices; when
    // populated (V21 puppets with parts[] block), one DrawIndexed call is
    // issued per range in vector order — matching the file's z-order. All
    // ranges in a submesh share the submesh's material slot.
    struct DrawRange {
        u32 first_index;
        u32 index_count;
    };

    // = glTF "primitive": one vertex-stream set + one index array + one
    // material slot. A SceneMesh holds >= 1 Submesh; today most paths emit
    // exactly one (single-slot compat); SceneParser will emit N for
    // .mdl meshes with mesh_count > 1.
    struct Submesh {
        Vec<SceneVertexArray>              vertex_arrays;
        Vec<SceneIndexArray>               index_arrays;
        Vec<DrawRange>                     draw_ranges;
        Option<Arc<dyn<Fn<Vec<usize>()>>>> draw_range_order;
        u32                                material_slot {};
        // Non-empty value redirects this submesh's pass output to the
        // named RT (instead of the SceneNode's default). Used by puppet
        // clipping-mask submeshes to write into a shared `_rt_puppet_mask`
        // that the main puppet pass samples via g_Texture8.
        String output_override;
        bool   preserve_output { false };

        void ShareGeometryFrom(u32 submesh_index) { geometry_source = Some(submesh_index); }

        void PublishGeometry() {
            for (auto& vertex : vertex_arrays) (void)vertex.PublishContent();
            for (auto& index : index_arrays) (void)index.PublishContent();
            if (! shared_geometry) geometry_snapshot = None();
            shared_geometry = true;
        }

    private:
        friend class SceneMesh;
        Option<u32>                      geometry_source;
        Option<vrento::GeometrySnapshot> geometry_snapshot;
        bool                             shared_geometry {};
    };

    SceneMesh(bool dynamic = false)
        : m_dynamic(dynamic), m_dirty(false), m_data(Arc<Data>::make()) {}

    MeshPrimitive Primitive() const { return m_primitive; }
    u32           PointSize() const { return m_pointSize; }

    bool        Dynamic() const { return m_dynamic; }
    const auto& Dirty() const { return m_dirty; }
    auto&       Dirty() { return m_dirty; }
    void        SetDirty(SceneMeshDirtyFlags flags = SceneMeshDirtyData) {
        m_dirty_flags.fetch_or(flags);
        m_dirty.store(true);
    }
    void                SetLayoutDirty() { SetDirty(SceneMeshDirtyLayout); }
    SceneMeshDirtyFlags DirtyFlags() const { return m_dirty_flags.load(); }
    SceneMeshDirtyFlags ConsumeDirtyFlags(SceneMeshDirtyFlags mask = SceneMeshDirtyAll) {
        SceneMeshDirtyFlags old = m_dirty_flags.load();
        while (! m_dirty_flags.compare_exchange_weak(old, old & ~mask)) {
        }
        auto consumed = old & mask;
        if ((old & ~mask) == SceneMeshDirtyNone) m_dirty.store(false);
        return consumed;
    }

    u32  ID() const { return m_id; };
    void SetID(u32 v) { m_id = v; };

    void SetPrimitive(MeshPrimitive v) { m_primitive = v; }
    void SetPointSize(u32 v) { m_pointSize = v; }

    // ---- New submesh API ----
    const Vec<Submesh>& Submeshes() const { return m_data->submeshes; }
    Vec<Submesh>&       Submeshes() { return m_data->submeshes; }

private:
    auto GeometrySubmeshIndex(u32 submesh_index) const -> Option<usize> {
        auto index = rstd::as_cast<usize>(submesh_index);
        if (index >= m_data->submeshes.len()) return None();
        const auto source = m_data->submeshes[index].geometry_source;
        if (! source) return Some(index);
        const auto owner = rstd::as_cast<usize>(*source);
        if (owner >= index || m_data->submeshes[owner].geometry_source) return None();
        return Some(usize(owner));
    }

public:
    auto GeometrySubmesh(u32 submesh_index) const -> const Submesh* {
        auto index = GeometrySubmeshIndex(submesh_index);
        return index ? &m_data->submeshes[*index] : nullptr;
    }

    auto BufferView(u32 submesh_index) const -> Option<vrento::GeometryView> {
        const auto* submesh = GeometrySubmesh(submesh_index);
        if (! submesh) return None();
        vrento::GeometryView view { .dynamic = m_dynamic };
        view.vertices.reserve(submesh->vertex_arrays.len());
        for (const auto& vertex : submesh->vertex_arrays) view.vertices.push(vertex.BufferView());
        if (! submesh->index_arrays.is_empty())
            view.index = Some(submesh->index_arrays[usize(0)].BufferView());
        return Some(rstd::move(view));
    }

    auto CaptureGeometry(u32 submesh_index) const -> Option<vrento::GeometrySnapshot> {
        auto index = GeometrySubmeshIndex(submesh_index);
        if (! index) return None();
        auto view = BufferView(rstd::as_cast<u32>(*index));
        if (! view) return None();
        auto& submesh  = m_data->submeshes[*index];
        auto& snapshot = submesh.geometry_snapshot;
        if (! snapshot || snapshot->layout() != view->layout()) {
            if (submesh.shared_geometry) {
                Vec<vrento::resource::BufferContent> vertices;
                vertices.reserve(submesh.vertex_arrays.len());
                for (auto& vertex : submesh.vertex_arrays) vertices.push(vertex.PublishContent());
                Option<vrento::resource::BufferContent> index;
                if (! submesh.index_arrays.is_empty())
                    index = Some(submesh.index_arrays[usize()].PublishContent());
                snapshot = vrento::GeometrySnapshot::from(
                    view->layout(), rstd::move(vertices), rstd::move(index));
                if (! snapshot) return None();
            } else {
                snapshot = Some(vrento::GeometrySnapshot::capture(
                    *view,
                    snapshot ? Some(ref<vrento::GeometrySnapshot>::from_raw_parts(&*snapshot))
                             : None()));
            }
        }
        return Some(snapshot->clone());
    }

    // Materials are per-mesh-instance, NOT shared via ChangeMeshDataFrom — same
    // contract as the legacy m_material field.
    const Vec<Arc<SceneMaterial>>& MaterialSlots() const { return m_materials; }
    Vec<Arc<SceneMaterial>>&       MaterialSlots() { return m_materials; }

    // ---- Legacy single-slot compat (routes through submeshes[0] / materials[0]) ----
    usize VertexCount() const { return submesh0().vertex_arrays.len(); }
    usize IndexCount() const { return submesh0().index_arrays.len(); }

    const SceneVertexArray& GetVertexArray(usize index) const {
        return submesh0().vertex_arrays[index];
    }
    const SceneIndexArray& GetIndexArray(usize index) const {
        return submesh0().index_arrays[index];
    }
    SceneVertexArray& GetVertexArray(usize index) { return ensureSubmesh0().vertex_arrays[index]; }
    SceneIndexArray&  GetIndexArray(usize index) { return ensureSubmesh0().index_arrays[index]; }

    void AddIndexArray(SceneIndexArray&& array) {
        ensureSubmesh0().index_arrays.emplace_back(rstd::move(array));
    }
    void AddVertexArray(SceneVertexArray&& array) {
        ensureSubmesh0().vertex_arrays.emplace_back(rstd::move(array));
    }
    void AddMaterial(SceneMaterial&& material) {
        m_materials.push(Arc<SceneMaterial>::make(rstd::move(material)));
    }

    SceneMaterial* Material() {
        return m_materials.is_empty() ? nullptr
                                      : m_materials.first().unwrap()->as_ptr().as_raw_ptr();
    }

    const Eigen::Matrix4d& GeometryTransform() const { return m_data->geometry_transform; }
    void                   SetGeometryTransform(Eigen::Matrix4d transform) {
        m_data->geometry_transform = rstd::move(transform);
    }

    bool ChangeMeshDataFrom(const SceneMesh& o) {
        if (Arc<Data>::ptr_eq(m_data, o.m_data)) return false;
        const auto& before  = m_data->submeshes;
        const auto& after   = o.m_data->submeshes;
        bool        changed = before.len() != after.len();
        for (usize i {}; ! changed && i < before.len(); ++i)
            changed = before[i].material_slot != after[i].material_slot;
        m_data = o.m_data.clone();
        return changed;
    }

    Arc<SceneMesh> CloneInstance() const {
        auto clone         = Arc<SceneMesh>::make(m_dynamic);
        clone->m_primitive = m_primitive;
        clone->m_pointSize = m_pointSize;
        clone->m_data      = m_data.clone();
        clone->m_materials.reserve(m_materials.len());
        for (const auto& material : m_materials) {
            clone->m_materials.push(material ? Arc<SceneMaterial>::make(*material)
                                             : material.clone());
        }
        return clone;
    }
    void RegisterAnimations(SceneNode&) const;

    const Vec<DrawRange>& DrawRanges() const {
        static const Vec<DrawRange> kEmpty;
        return m_data->submeshes.is_empty() ? kEmpty : m_data->submeshes[usize(0)].draw_ranges;
    }
    void SetDrawRanges(Vec<DrawRange> ranges) { ensureSubmesh0().draw_ranges = rstd::move(ranges); }

private:
    struct Data {
        Eigen::Matrix4d geometry_transform { Eigen::Matrix4d::Identity() };
        Vec<Submesh>    submeshes;
    };

    Submesh& ensureSubmesh0() {
        if (m_data->submeshes.is_empty()) m_data->submeshes.emplace_back();
        return m_data->submeshes[usize(0)];
    }
    const Submesh& submesh0() const {
        static const Submesh kEmpty;
        return m_data->submeshes.is_empty() ? kEmpty : m_data->submeshes[usize(0)];
    }

    u32           m_id { u32::MAX };
    MeshPrimitive m_primitive { MeshPrimitive::TRIANGLE };
    u32           m_pointSize { 1 };
    bool          m_dynamic;
    Atomic<bool>  m_dirty;

    Arc<Data>                   m_data;      // shared via ChangeMeshDataFrom
    Vec<Arc<SceneMaterial>>     m_materials; // per-instance
    Atomic<SceneMeshDirtyFlags> m_dirty_flags { SceneMeshDirtyNone };
};

class SceneNode;
struct SceneImageEffect;
class SceneNodeLayer;
struct ScenePostProcess;

struct WallpaperLayerId {
    i32 value { -1 };
};

// ============================================================================
// SceneCamera.h
// ============================================================================

struct SceneCameraTransforms {
    Eigen::Vector3d eye { Eigen::Vector3d::Zero() };
    Eigen::Vector3d center { -Eigen::Vector3d::UnitZ() };
    Eigen::Vector3d up { Eigen::Vector3d::UnitY() };
};

enum class SceneCameraFovPolicy
{
    Authored,
    OrthographicProjection,
};

enum class SceneCameraLinkMode
{
    Clone,
    ViewDelta,
    ViewPlaneDelta,
};

class SceneCamera {
public:
    static auto MakeOrthographic(double width, double height, double near, double far)
        -> SceneCamera {
        return SceneCamera(OrthographicTag {}, width, height, near, far);
    }

    static auto MakePerspective(double aspect, double near, double far, double fov) -> SceneCamera {
        return SceneCamera(PerspectiveTag {}, aspect, near, far, fov);
    }

    SceneCamera(const SceneCamera& cam) { Clone(cam); }

    void Update();

    void AttatchNode(SceneNode*);
    void AttachOwnedNode(Arc<SceneNode>);

    bool                 IsPerspective() const { return m_perspective; }
    double               Aspect() const { return m_aspect; }
    double               Width() const { return m_width; }
    double               Height() const { return m_height; }
    double               NearClip() const { return m_nearClip; }
    double               FarClip() const { return m_farClip; }
    double               Fov() const { return m_fov; }
    SceneCameraFovPolicy FovPolicy() const { return m_fov_policy; }

    void SetWidth(double value) {
        const auto aspect = value / m_height;
        if (m_width == value && m_aspect == aspect) return;
        m_width  = value;
        m_aspect = aspect;
        InvalidateMatrices();
    }
    void SetHeight(double value) {
        const auto aspect = m_width / value;
        if (m_height == value && m_aspect == aspect) return;
        m_height = value;
        m_aspect = aspect;
        InvalidateMatrices();
    }
    void SetAspect(double aspect) {
        if (m_aspect == aspect) return;
        m_aspect = aspect;
        InvalidateMatrices();
    }
    void SetFov(double value) {
        if (m_fov == value) return;
        m_fov = value;
        InvalidateMatrices();
    }
    void SetFovPolicy(SceneCameraFovPolicy policy) { m_fov_policy = policy; }

    // Explicit eye/center/up view, used by perspective scenes (general
    // isOrtho==false) whose camera is given in WE world units rather than the
    // 2D pixel-space node placement. Once set, the view comes from LookAt and
    // the attached node (if any) is ignored.
    void SetLookAt(const Eigen::Vector3d& eye, const Eigen::Vector3d& center,
                   const Eigen::Vector3d& up) {
        if (m_lookat && m_eye == eye && m_center == center && m_up == up) return;
        m_eye    = eye;
        m_center = center;
        m_up     = up;
        m_lookat = true;
        InvalidateRenderTransforms();
    }
    bool IsLookAt() const { return m_lookat; }
    // Base transforms remain independent of transient rendering offsets.
    auto Transforms() const -> SceneCameraTransforms;
    auto RenderTransforms(SceneRenderViewKind view = SceneRenderViewKind::Primary) const
        -> SceneCameraTransforms;
    void SetViewOffset(const Eigen::Vector3d& offset) {
        const Eigen::Vector3d safe = offset.allFinite() ? offset : Eigen::Vector3d::Zero();
        if (m_view_offset == safe) return;
        m_view_offset = safe;
        InvalidateRenderTransforms();
    }
    // Share camera motion without replacing the receiving camera's projection or base pose.
    void SetViewDelta(const Eigen::Matrix4d& delta);
    bool SetTransforms(const SceneCameraTransforms& transforms);
    auto AuthoredTransforms() const -> SceneCameraTransforms;
    bool SetAuthoredTransforms(const SceneCameraTransforms& transforms);

    Eigen::Vector3d GetPosition(SceneRenderViewKind view = SceneRenderViewKind::Primary) const;
    Eigen::Vector3d GetDirection() const;

    Eigen::Matrix4d GetViewMatrix(SceneRenderViewKind view = SceneRenderViewKind::Primary);
    Eigen::Matrix4d
         GetViewProjectionMatrix(SceneRenderViewKind view = SceneRenderViewKind::Primary);
    auto CameraSnapshot(SceneRenderViewKind view = SceneRenderViewKind::Primary)
        -> vrento::CameraSnapshot<Eigen::Matrix4d>;

    rstd::Option<SceneNode*> GetAttachedNode() const {
        if (m_node == nullptr) return rstd::None();
        return rstd::Some<SceneNode*>(m_node);
    }
    auto AttachedNodeHandle() const -> Option<Arc<SceneNode>> { return m_owned_node.clone(); }

    void Clone(const SceneCamera& cam) {
        if (this == &cam) return;
        const bool attachment_changed = m_node != cam.m_node;
        const bool pose_changed =
            m_lookat != cam.m_lookat || m_view_offset != cam.m_view_offset ||
            m_view_delta != cam.m_view_delta ||
            (cam.m_lookat && (m_eye != cam.m_eye || m_center != cam.m_center || m_up != cam.m_up));
        const bool projection_changed = m_perspective != cam.m_perspective ||
                                        m_width != cam.m_width || m_height != cam.m_height ||
                                        m_aspect != cam.m_aspect || m_fov != cam.m_fov ||
                                        m_nearClip != cam.m_nearClip || m_farClip != cam.m_farClip;
        m_width                       = cam.m_width;
        m_height                      = cam.m_height;
        m_aspect                      = cam.m_aspect;
        m_nearClip                    = cam.m_nearClip;
        m_farClip                     = cam.m_farClip;
        m_fov                         = cam.m_fov;
        m_fov_policy                  = cam.m_fov_policy;
        m_perspective                 = cam.m_perspective;
        m_lookat                      = cam.m_lookat;
        m_eye                         = cam.m_eye;
        m_center                      = cam.m_center;
        m_up                          = cam.m_up;
        m_view_offset                 = cam.m_view_offset;
        m_view_delta                  = cam.m_view_delta;
        m_inverse_view_delta          = cam.m_inverse_view_delta;
        m_has_view_delta              = cam.m_has_view_delta;
        m_owned_node                  = cam.m_owned_node.clone();
        m_node                        = cam.m_node;
        if (attachment_changed)
            InvalidateAttachment();
        else if (pose_changed)
            InvalidateRenderTransforms();
        else if (projection_changed)
            InvalidateMatrices();
    }

private:
    struct OrthographicTag {};
    struct PerspectiveTag {};

    explicit SceneCamera(OrthographicTag, double width, double height, double near, double far)
        : m_width(width),
          m_height(height),
          m_aspect(m_width / m_height),
          m_nearClip(near),
          m_farClip(far),
          m_perspective(false) {}

    explicit SceneCamera(PerspectiveTag, double aspect, double near, double far, double fov)
        : m_aspect(aspect), m_nearClip(near), m_farClip(far), m_fov(fov), m_perspective(true) {}
    struct CachedView {
        vrento::CameraState<Eigen::Matrix4d> matrices;
        Option<SceneCameraTransforms>        transforms;
        bool                                 matrices_dirty { true };
    };
    void InvalidateMatrices() const;
    void InvalidateRenderTransforms() const;
    void InvalidateAttachment();
    void RefreshAttachedFrame() const;
    auto BaseTransforms() const -> SceneCameraTransforms;
    auto ViewCache(SceneRenderViewKind) const -> CachedView&;
    auto CurrentRenderTransforms(SceneRenderViewKind) const -> const SceneCameraTransforms&;
    auto CachedTransforms(CachedView&, SceneRenderViewKind) const -> const SceneCameraTransforms&;
    auto RenderMatrices(SceneRenderViewKind) const -> const vrento::CameraState<Eigen::Matrix4d>&;
    Eigen::Matrix4d ProjectionMatrix() const;

    double               m_width { 1.0f };
    double               m_height { 1.0f };
    double               m_aspect { 16.0f / 9.0f };
    double               m_nearClip { 0.01f };
    double               m_farClip { 1000.0f };
    double               m_fov { 45.0f };
    SceneCameraFovPolicy m_fov_policy { SceneCameraFovPolicy::Authored };
    bool                 m_perspective { false };

    bool            m_lookat { false };
    Eigen::Vector3d m_eye { Eigen::Vector3d::Zero() };
    Eigen::Vector3d m_center { -Eigen::Vector3d::UnitZ() };
    Eigen::Vector3d m_up { Eigen::Vector3d::UnitY() };
    Eigen::Vector3d m_view_offset { Eigen::Vector3d::Zero() };
    Eigen::Matrix4d m_view_delta { Eigen::Matrix4d::Identity() };
    Eigen::Matrix4d m_inverse_view_delta { Eigen::Matrix4d::Identity() };
    bool            m_has_view_delta { false };

    mutable CachedView      m_primary_view;
    mutable CachedView      m_reflection_view;
    mutable Eigen::Matrix4d m_attached_frame { Eigen::Matrix4d::Identity() };
    mutable Option<u64>     m_attached_revision;

    SceneNode*             m_node { nullptr };
    Option<Arc<SceneNode>> m_owned_node;
};

struct SceneAnimationKey {
    i32   frame {};
    float value { 0.0f };
    bool  step { false };
    bool  front_enabled { false };
    float front_x { 0.0f };
    float front_y { 0.0f };
    bool  back_enabled { false };
    float back_x { 0.0f };
    float back_y { 0.0f };
};

// A marker on the curve's timeline. Playback crossing `frame` is what a
// wallpaper's `animationEvent(event, value)` export reacts to.
struct SceneAnimationEvent {
    i32    frame {};
    usize  order {};
    String name;
};

class SceneAnimationPlayback;

struct SceneAnimationSample {
    float current { 0.0f };
    i32   end {};
    bool  wraps { false };
};

struct SceneAnimationCurve {
    Vec<SceneAnimationKey> c0;
    Vec<SceneAnimationKey> c1;
    Vec<SceneAnimationKey> c2;
    bool                   relative { false };

    bool            Empty() const;
    i32             EndFrame() const;
    float           EvaluateScalar(float base, const SceneAnimationSample& sample) const;
    Eigen::Vector3f EvaluateVec3(const Eigen::Vector3f&      base,
                                 const SceneAnimationSample& sample) const;
};

struct SceneAnimationClipSpec {
    Vec<SceneAnimationEvent> events;
    String                   name;
    String                   mode;
    float                    fps { 30.0f };
    i32                      end {};
    bool                     wraploop { false };
};

class SceneAnimationClip {
public:
    explicit SceneAnimationClip(SceneAnimationClipSpec spec)
        : m_events(rstd::move(spec.events)),
          m_name(rstd::move(spec.name)),
          m_mode(rstd::move(spec.mode)),
          m_fps(spec.fps),
          m_end(spec.end),
          m_wraploop(spec.wraploop) {}

    auto     Events() const noexcept -> slice<SceneAnimationEvent> { return m_events.as_slice(); }
    ref<str> Name() const noexcept { return m_name.as_str(); }
    ref<str> Mode() const noexcept { return m_mode.as_str(); }
    float    Fps() const noexcept { return m_fps; }
    i32      End() const noexcept { return m_end; }
    bool     WrapLoop() const noexcept { return m_wraploop; }

private:
    Vec<SceneAnimationEvent> m_events;
    String                   m_name;
    String                   m_mode;
    float                    m_fps { 30.0f };
    i32                      m_end {};
    bool                     m_wraploop { false };
};

class SceneAnimationPlayback : NoCopy, NoMove {
public:
    SceneAnimationPlayback(Arc<SceneAnimationClip> clip, bool start_paused = false);

    void Advance(double runtime, Vec<SceneAnimationEvent>& passed);
    void Play();
    void Pause();
    void Stop();
    void SetFrame(i32 frame);
    void SetFrame(float frame);
    void SetRate(float rate);

    bool     IsPlaying() const { return m_playing; }
    i32      Frame() const;
    i32      FrameCount() const { return m_clip->End(); }
    float    Fps() const { return m_clip->Fps(); }
    float    Rate() const { return m_rate; }
    bool     StartsPaused() const { return m_start_paused; }
    double   Duration() const;
    double   PositionSeconds() const { return m_position_seconds; }
    u64      EndedCount() const { return m_ended_count; }
    ref<str> Name() const { return m_clip->Name(); }
    auto     Sample() const -> SceneAnimationSample;
    auto     Clip() const -> Arc<SceneAnimationClip> { return m_clip.clone(); }

private:
    Arc<SceneAnimationClip> m_clip;
    float                   m_rate { 1.0f };
    bool                    m_loop { false };
    bool                    m_mirror { false };
    bool                    m_playing { true };
    bool                    m_start_paused { false };
    Option<double>          m_last_runtime;
    double                  m_position_seconds { 0.0 };
    double                  m_previous_frame { -0.5 };
    u64                     m_ended_count {};
};

struct SceneAnimationTrack {
    Arc<SceneAnimationCurve>    curve;
    Arc<SceneAnimationPlayback> playback;

    bool            Empty() const { return curve->Empty(); }
    float           EvaluateScalar(float base) const;
    Eigen::Vector3f EvaluateVec3(const Eigen::Vector3f& base) const;
    auto            Share() const -> SceneAnimationTrack {
        return { .curve = curve.clone(), .playback = playback.clone() };
    }
};

enum class SceneNodeAnimationTarget
{
    Origin,
    Scale,
    Rotation,
    Alpha,
};

struct SceneNodeFieldAnimation {
    String                   field;
    SceneNodeAnimationTarget target { SceneNodeAnimationTarget::Origin };
    SceneAnimationTrack      track;
    Eigen::Vector3f          vector_base { Eigen::Vector3f::Zero() };
    float                    scalar_base { 0.0f };
};

struct SceneAnimationEventDispatch {
    SceneNode*          node { nullptr };
    SceneAnimationEvent event;
};

class SceneAnimationSet {
public:
    void Register(Arc<SceneAnimationPlayback> playback);
    void Register(String property, Arc<SceneAnimationPlayback> playback);
    auto ForProperty(ref<str> property) const -> Option<Arc<SceneAnimationPlayback>>;
    auto Named(ref<str> name) const -> Option<Arc<SceneAnimationPlayback>>;
    void Advance(SceneNode& owner, double runtime, Vec<SceneAnimationEventDispatch>& events);

private:
    HashMap<String, Arc<SceneAnimationPlayback>> m_properties;
    HashMap<String, Arc<SceneAnimationPlayback>> m_names;
    Vec<Arc<SceneAnimationPlayback>>             m_players;
};

class SceneAnimationLayer {
public:
    explicit SceneAnimationLayer(String name): m_name(rstd::move(name)) {}

    ref<str> Name() const { return m_name.as_str(); }
    void     SetPlayback(Option<Arc<SceneAnimationPlayback>> playback) {
        m_playback = rstd::move(playback);
    }
    auto Playback() const -> Option<Arc<SceneAnimationPlayback>> {
        return m_playback.is_some() ? Some((*m_playback).clone()) : None();
    }
    void RegisterFieldAnimation(String field, SceneAnimationTrack track);
    auto NamedAnimation(ref<str> name) const -> Option<Arc<SceneAnimationPlayback>>;
    auto FieldAnimation(ref<str> field) const -> Option<SceneAnimationTrack>;
    void SetBlend(float value) { m_blend = value; }
    void SetRate(float value) {
        m_rate = value;
        if (m_playback.is_some()) (*m_playback)->SetRate(value);
    }
    void  SetVisible(bool value) { m_visible = value; }
    float Blend() const { return m_blend; }
    float Rate() const { return m_rate; }
    bool  Visible() const { return m_visible; }
    void  SampleFields();

private:
    String                               m_name;
    Option<Arc<SceneAnimationPlayback>>  m_playback;
    HashMap<String, SceneAnimationTrack> m_fields;
    float                                m_blend { 1.0f };
    float                                m_rate { 1.0f };
    bool                                 m_visible { true };
};

struct SceneCameraLookAtKey {
    float           frame { 0.0f };
    Eigen::Vector3f eye { Eigen::Vector3f::Zero() };
    Eigen::Vector3f center { Eigen::Vector3f::Zero() };
    Eigen::Vector3f up { Eigen::Vector3f::UnitY() };
};

struct SceneCameraLookAtTrack {
    float                     duration { 0.0f };
    Vec<SceneCameraLookAtKey> keys;
};

enum class SceneCameraPathQueueMode
{
    Sequential,
    Random,
};

struct SceneCameraPathClip {
    i32                              id {};
    float                            fps { 30.0f };
    i32                              length {};
    bool                             loop { false };
    Option<Arc<SceneAnimationCurve>> eye;
    Option<Arc<SceneAnimationCurve>> center;
    Option<Arc<SceneAnimationCurve>> up;
    Option<Arc<SceneAnimationCurve>> fov;
    Option<Arc<SceneAnimationCurve>> zoom;

    double Duration() const {
        return fps > 0.0f && length > i32()
                   ? static_cast<double>(length.to_primitive()) / static_cast<double>(fps)
                   : 0.0;
    }
};

class SceneCameraPath : NoCopy, NoMove {
public:
    String                      camera_name;
    Option<Arc<SceneCamera>>    camera;
    SceneNode*                  node { nullptr };
    Eigen::Vector3f             default_translate { Eigen::Vector3f::Zero() };
    Eigen::Vector3f             default_rotation { Eigen::Vector3f::Zero() };
    Eigen::Vector3f             path_translate_bias { Eigen::Vector3f::Zero() };
    Eigen::Vector3f             path_rotation_bias { Eigen::Vector3f::Zero() };
    double                      default_width { 1.0 };
    double                      default_height { 1.0 };
    double                      default_fov { 50.0 };
    Eigen::Vector3f             origin_base { Eigen::Vector3f::Zero() };
    Eigen::Vector3f             rotation_base { Eigen::Vector3f::Zero() };
    float                       zoom_base { 1.0f };
    float                       fov_base { 50.0f };
    bool                        perspective { false };
    bool                        enabled { true };
    bool                        default_lookat { false };
    Eigen::Vector3f             default_eye { Eigen::Vector3f::Zero() };
    Eigen::Vector3f             default_center { -Eigen::Vector3f::UnitZ() };
    Eigen::Vector3f             default_up { Eigen::Vector3f::UnitY() };
    float                       lookat_fps { 1.0f };
    Vec<SceneCameraLookAtTrack> lookat_tracks;
    SceneCameraPathQueueMode    queue_mode { SceneCameraPathQueueMode::Sequential };
    Vec<SceneCameraPathClip>    queue;
    Option<SceneAnimationTrack> origin_track;
    Option<SceneAnimationTrack> rotation_track;
    Option<SceneAnimationTrack> zoom_track;
    Option<SceneAnimationTrack> fov_track;
    SceneUserVisibilityBinding  visible_user_binding;

    auto Origin() const -> Eigen::Vector3f;
    auto Rotation() const -> Eigen::Vector3f;
    void SetOrigin(Eigen::Vector3f);
    void SetRotation(Eigen::Vector3f);
    void CaptureViewport();
    void SetEnabled(bool value);
    bool Tick(double runtime);
    bool ApplyDefault();

private:
    void ResetQueue();
    bool TickQueue(double runtime);
    void SelectQueueClip(bool initial);
    void CaptureQueueBase();
    bool ApplyQueueClip(float frame);

    Option<double>        queue_last_runtime;
    usize                 queue_index {};
    double                queue_elapsed {};
    SceneCameraTransforms queue_base;
    float                 queue_base_fov { 50.0f };
    float                 queue_base_zoom { 1.0f };
};

class SceneSoundControl {
public:
    using Trait                  = SceneSoundControl;
    static constexpr bool direct = false;

    template<typename Self, typename = void>
    struct Api {
        using Trait = SceneSoundControl;

        void Play() { rstd::trait_call<0>(this); }
        void Stop() { rstd::trait_call<1>(this); }
        void Pause() { rstd::trait_call<2>(this); }
        bool IsPlaying() const { return rstd::trait_call<3>(this); }
        void SetVolume(float volume) { rstd::trait_call<4>(this, volume); }
    };

    template<typename T>
    using Funcs = TraitFuncs<&T::Play, &T::Stop, &T::Pause, &T::IsPlaying, &T::SetVolume>;
};

class SceneParticleOverrideControl {
public:
    using Trait                  = SceneParticleOverrideControl;
    static constexpr bool direct = false;

    template<typename Self, typename = void>
    struct Api {
        using Trait = SceneParticleOverrideControl;

        void Apply(slice<float> value) { rstd::trait_call<0>(this, value); }
    };

    template<typename T>
    using Funcs = TraitFuncs<&T::Apply>;
};

class SceneParticleControl {
public:
    using Trait                  = SceneParticleControl;
    static constexpr bool direct = false;

    template<typename Self, typename = void>
    struct Api {
        using Trait = SceneParticleControl;

        Vec<float> Get(ref<str> field) const { return rstd::trait_call<0>(this, field); }
        void Apply(ref<str> field, slice<float> value) { rstd::trait_call<1>(this, field, value); }
        void Play() { rstd::trait_call<2>(this); }
        void Stop() { rstd::trait_call<3>(this); }
        void Pause() { rstd::trait_call<4>(this); }
        bool IsPlaying() const { return rstd::trait_call<5>(this); }
        void Emit(u32 count) const { rstd::trait_call<6>(this, count); }
    };

    template<typename T>
    using Funcs =
        TraitFuncs<&T::Get, &T::Apply, &T::Play, &T::Stop, &T::Pause, &T::IsPlaying, &T::Emit>;
};

// ============================================================================
// SceneNode.h
// ============================================================================

// Script and camera references rely on this. Post-parse writes use the render thread.
struct SceneDrawIndexState {
    bool dirty { true };
};

// vrento owns tree links and detaches surviving children during teardown.
class SceneNode : NoCopy, NoMove {
public:
    struct ShadowParticipation {
        bool cast { false };
    };

    ShadowParticipation shadow;

    SceneNode()
        : m_name(),
          m_translate(Eigen::Vector3f::Zero()),
          m_scale { 1.0f, 1.0f, 1.0f },
          m_rotation(Eigen::Vector3f::Zero()) {
        MarkTransDirty();
    }
    SceneNode(const Eigen::Vector3f& translate, const Eigen::Vector3f& scale,
              const Eigen::Vector3f& rotation, ref<str> name = ""_str)
        : m_name(rstd::into(name)), m_translate(translate), m_scale(scale), m_rotation(rotation) {
        MarkTransDirty();
    }

    ref<str> Camera() const { return m_cameraName.as_str(); }
    void     SetCamera(ref<str> name) { m_cameraName = rstd::into(name); }
    bool     Perspective() const { return m_perspective; }
    void     SetPerspective(bool value) { m_perspective = value; }
    bool     Reflected() const { return m_reflected; }
    void     SetReflected(bool value) { m_reflected = value; }
    void     AddMesh(Arc<SceneMesh> mesh) {
        if (m_mesh && Arc<SceneMesh>::ptr_eq(*m_mesh, mesh)) return;
        m_mesh = Some(rstd::move(mesh));
        InvalidateDrawIndex();
    }
    bool AppendChild(Arc<SceneNode> sub) {
        auto* previous = sub->m_node.Owner();
        if (! m_node.AppendChild(rstd::move(sub))) return false;
        if (previous != this) {
            if (previous) previous->InvalidateDrawIndex();
            InvalidateDrawIndex();
        }
        return true;
    }
    bool RemoveChild(SceneNode& child) {
        if (! m_node.RemoveChild(child)) return false;
        InvalidateDrawIndex();
        return true;
    }
    void ClearChildren() {
        if (m_node.Children().is_empty()) return;
        m_node.ClearChildren();
        InvalidateDrawIndex();
    }
    auto&           NodeState() { return m_node; }
    const auto&     NodeState() const { return m_node; }
    auto            ChildIndex(const SceneNode& child) const -> Option<usize>;
    bool            MoveChild(SceneNode& child, usize index);
    Eigen::Matrix4d GetLocalTrans() const;
    void            SetLocalTrans(const Eigen::Matrix4d& transform);

    const auto& Translate() const { return m_translate; }
    const auto& Rotation() const { return m_rotation; }
    const auto& Scale() const { return m_scale; }
    const auto& LocalFrame() const { return m_local_frame; }
    void        SetLocalFrame(Eigen::Matrix4d frame) {
        m_local_frame = rstd::move(frame);
        MarkTransDirty();
    }
    void SetRotation(Eigen::Vector3f v) {
        m_rotation = v;
        MarkTransDirty();
    }
    void RotateObjectSpace(const Eigen::Vector3f& rotation);
    void SetTranslate(Eigen::Vector3f v) {
        m_translate = v;
        MarkTransDirty();
    }
    void SetScale(Eigen::Vector3f v) {
        m_scale = v;
        MarkTransDirty();
    }

    // Local content size (image / text bbox). Zero means "unknown"; scripts
    // reading `thisLayer.size` then fall back to the legacy 100×100 stub.
    const auto& Size() const { return m_size; }
    void        SetSize(Eigen::Vector2f v) { m_size = v; }
    const auto& GeometryTransform() const { return m_geometry_transform; }
    void        SetGeometryTransform(Eigen::Matrix4d transform) {
        m_geometry_transform = rstd::move(transform);
    }

    // Script-driven per-frame overrides. The renderer maps these onto the
    // shader's available runtime tint uniforms without touching baked values
    // until script writes occur.
    //
    // Visibility writes are runtime alpha updates too: hidden nodes force 0,
    // and visible nodes restore the baked alpha after a prior hide.
    bool IsAlphaOverridden() const {
        return m_alpha_overridden || m_visible_overridden ||
               (m_alpha_source != nullptr && m_alpha_source->IsAlphaOverridden());
    }
    float EffectiveAlpha() const {
        float alpha = ! m_node.Visible() && m_visibility_affects_alpha ? 0.0f : Alpha();
        if (m_alpha_source != nullptr && m_alpha_source->IsAlphaOverridden())
            alpha *= m_alpha_source->EffectiveAlpha();
        return alpha;
    }
    bool  Visible() const { return m_node.Visible(); }
    float Alpha() const { return m_alpha_overridden ? m_user_alpha : m_base_alpha; }
    float UserAlpha() const { return m_user_alpha; }
    void  SetVisible(bool v) {
        // A sound layer is audible only while its layer is visible, which is
        // how scenes implement track selectors: the selector binds each sound
        // layer's visibility to a user property.
        if (m_sound_control.is_some() && v != m_node.Visible()) {
            if (v) {
                (*m_sound_control)->Play();
            } else {
                (*m_sound_control)->Stop();
            }
        }
        m_node.SetVisible(v);
        m_visible_overridden = true;
    }
    void SetUserAlpha(float v) {
        m_user_alpha       = v;
        m_alpha_overridden = true;
    }
    void SetOriginAnimation(SceneAnimationTrack track);
    void SetScaleAnimation(SceneAnimationTrack track);
    void SetRotationAnimation(SceneAnimationTrack track);
    void SetAlphaAnimation(SceneAnimationTrack track);
    void RegisterAnimation(Arc<SceneAnimationPlayback> playback);
    void BindFieldAnimation(String field, Arc<SceneAnimationPlayback> playback);
    auto FieldAnimation(ref<str> field) const -> Option<Arc<SceneAnimationPlayback>>;
    bool HasFieldAnimationTrack(ref<str> field) const;
    auto NamedAnimation(ref<str> name) const -> Option<Arc<SceneAnimationPlayback>>;
    void RegisterAnimationLayer(Arc<SceneAnimationLayer> layer);
    auto AnimationLayer(ref<str> name) const -> Option<Arc<SceneAnimationLayer>>;
    auto AnimationLayer(usize index) const -> Option<Arc<SceneAnimationLayer>>;
    void TickFieldAnimations(double runtime, Vec<SceneAnimationEventDispatch>& events);
    void SetAlphaSource(SceneNode* node) { m_alpha_source = node; }

    ref<str> VisibleUserKey() const { return m_visible_user_binding.key.as_str(); }
    void     SetVisibleUserKey(String key) {
        m_visible_user_binding = SceneUserVisibilityBinding { .key = rstd::move(key) };
    }
    const SceneUserVisibilityBinding& VisibleUserBinding() const { return m_visible_user_binding; }
    // Set once a script has assigned `visible`.
    void MarkVisibilityScripted() { m_visibility_scripted = true; }
    bool VisibilityScripted() const { return m_visibility_scripted; }
    void SetVisibleUserBinding(SceneUserVisibilityBinding binding) {
        m_visible_user_binding = rstd::move(binding);
    }

    bool  IsBrightnessOverridden() const { return m_brightness_overridden; }
    float Brightness() const { return m_brightness; }
    void  SetBrightness(float v) {
        m_brightness            = v;
        m_brightness_overridden = true;
    }

    bool                   IsColorOverridden() const { return m_color_overridden; }
    const Eigen::Vector3f& Color() const { return m_color; }
    void                   SetColor(Eigen::Vector3f v) {
        m_color            = v;
        m_color_overridden = true;
    }
    const Eigen::Vector3f& BaseColor() const { return m_base_color; }
    float                  BaseAlpha() const { return m_base_alpha; }
    void                   SetBaseColor(Eigen::Vector3f color, float alpha) {
        m_base_color = color;
        m_base_alpha = alpha;
    }

    // Per-texture-slot script-driven sprite-animation override. Wallpaper
    // Engine's setFrame(n) / play() / stop() control map onto these:
    //   current_frame >= 0  → renderer pins to that frame, ignoring elapsed-
    //                         time advancement.
    //   playing == false    → renderer holds the current auto-advance frame.
    //   default { -1, true }→ regular auto-advance.
    struct TextureAnimatorState {
        int  current_frame { -1 };
        bool playing { true };
    };
    TextureAnimatorState&       TexAnim() { return m_tex_anim; }
    const TextureAnimatorState& TexAnim() const { return m_tex_anim; }

    void Play() {
        if (m_sound_control) {
            (*m_sound_control)->Play();
            return;
        }
        if (m_particle_control) {
            (*m_particle_control)->Play();
            return;
        }
        if (m_video_control) {
            (*m_video_control)->Play();
            return;
        }
        m_layer_playing = true;
    }
    void Stop() {
        if (m_sound_control) {
            (*m_sound_control)->Stop();
            return;
        }
        if (m_particle_control) {
            (*m_particle_control)->Stop();
            return;
        }
        if (m_video_control) {
            (*m_video_control)->Stop();
            return;
        }
        m_layer_playing = false;
    }
    void Pause() {
        if (m_sound_control) {
            (*m_sound_control)->Pause();
            return;
        }
        if (m_particle_control) {
            (*m_particle_control)->Pause();
            return;
        }
        if (m_video_control) {
            (*m_video_control)->Pause();
            return;
        }
        m_layer_playing = false;
    }
    bool IsPlaying() const {
        if (m_sound_control) return (*m_sound_control)->IsPlaying();
        if (m_particle_control) return (*m_particle_control)->IsPlaying();
        if (m_video_control) return (*m_video_control)->Snapshot().playing;
        return m_layer_playing;
    }
    void SetSoundControl(Arc<dyn<SceneSoundControl>> control) {
        m_sound_control = Some(rstd::move(control));
    }
    void                                ReleaseSoundControl() { m_sound_control = None(); }
    Option<ref<dyn<SceneSoundControl>>> SoundControl() const {
        if (m_sound_control.is_none()) return None();
        return Some(m_sound_control->deref());
    }
    float Volume() const { return m_volume; }
    void  SetVolume(float volume) {
        // A script can pass NaN (`thisLayer.volume = undefined`); clamp() keeps NaN and one NaN
        // sample poisons the whole system audio mix, so ignore non-finite values.
        if (! f32(volume).is_finite()) return;
        m_volume = f32(volume).clamp(f32(), f32(1.0f)).to_primitive();
        if (m_sound_control) (*m_sound_control)->SetVolume(m_volume);
    }
    void SetParticleControl(Arc<dyn<SceneParticleControl>> control) {
        m_particle_control = Some(rstd::move(control));
    }
    Option<ref<dyn<SceneParticleControl>>> ParticleControl() const {
        if (m_particle_control.is_none()) return None();
        return Some(m_particle_control->deref());
    }
    Option<Arc<dyn<SceneParticleControl>>> ParticleControlHandle() const {
        if (m_particle_control.is_none()) return None();
        return Some((*m_particle_control).clone());
    }
    void SetVideoControl(Arc<VideoPlaybackState> control) {
        m_video_control = Some(rstd::move(control));
    }
    Option<Arc<VideoPlaybackState>> VideoControlHandle() const {
        return m_video_control.is_some() ? Some(m_video_control->clone())
                                         : None<Arc<VideoPlaybackState>>();
    }

    void CopyTrans(const SceneNode& node) {
        m_local_frame = node.m_local_frame;
        m_translate   = node.m_translate;
        m_scale       = node.m_scale;
        m_rotation    = node.m_rotation;
        MarkTransDirty();
    }

    void            UpdateTrans();
    Eigen::Matrix4d ModelTrans() const { return m_node.WorldMatrix(); };

    SceneMesh* Mesh() const { return m_mesh.is_some() ? m_mesh->as_ptr().as_raw_ptr() : nullptr; }
    const Option<Arc<SceneMesh>>& MeshShared() const { return m_mesh; }
    bool HasMaterial() const { return m_mesh && (*m_mesh)->Material() != nullptr; };

    const auto& GetChildren() const { return m_node.Children(); }

    ref<str>   Name() const { return m_name.as_str(); }
    void       SetName(String name) { m_name = rstd::move(name); }
    SceneNode* Parent() const { return m_node.Parent(); }

    // Anchor for transform-only inheritance. The node does NOT join `p`'s
    // children, so TraverseNode never visits it through `p`. Used for the
    // SceneNodeLayer composite quad: the quad needs spImgNode's
    // world transform but must not be rendered twice in scene-tree traversal.
    bool SetParentAnchor(SceneNode* p) { return m_node.SetTransformParent(p); }

    // BFS over self + descendants; returns first node whose Name() matches.
    SceneNode* FindByName(ref<str> name);

    SceneNodeId              Identity() const { return m_identity; }
    Option<WallpaperLayerId> WallpaperIdentity() const { return m_wallpaper_identity; }
    void                     AttachLayer(Arc<SceneNodeLayer> layer) {
        m_layer = Some(rstd::move(layer));
        InvalidateDrawIndex();
    }
    bool        HasLayer() const { return static_cast<bool>(m_layer); }
    auto&       Layer() { return *m_layer; }
    const auto& Layer() const { return *m_layer; }

    i32  ID() const { return m_id; }
    i32& ID() { return m_id; }

private:
    friend class Scene;
    friend class SceneNodeLayer;

    void InvalidateDrawIndex() {
        if (m_draw_index) (*m_draw_index)->dirty = true;
    }

    void MarkTransDirty();
    void SetFieldAnimation(String field, SceneNodeAnimationTarget target, SceneAnimationTrack track,
                           Eigen::Vector3f vector_base, float scalar_base);

    SceneNodeId                      m_identity;
    Option<Arc<SceneDrawIndexState>> m_draw_index;
    Option<WallpaperLayerId>         m_wallpaper_identity;
    i32                              m_id { -1 };
    String                           m_name;

    vrento::NodeState<SceneNode, Eigen::Matrix4d> m_node { *this };

    Eigen::Vector3f m_translate { 0.0f, 0.0f, 0.0f };
    Eigen::Vector3f m_scale { 1.0f, 1.0f, 1.0f };
    Eigen::Vector3f m_rotation { 0.0f, 0.0f, 0.0f };
    Eigen::Matrix4d m_local_frame { Eigen::Matrix4d::Identity() };
    Eigen::Vector2f m_size { 0.0f, 0.0f };
    Eigen::Matrix4d m_geometry_transform { Eigen::Matrix4d::Identity() };

    bool                                   m_visibility_affects_alpha { true };
    SceneUserVisibilityBinding             m_visible_user_binding {};
    bool                                   m_visibility_scripted { false };
    bool                                   m_visible_overridden { false };
    float                                  m_user_alpha { 1.0f };
    bool                                   m_alpha_overridden { false };
    SceneNode*                             m_alpha_source { nullptr };
    Vec<SceneNodeFieldAnimation>           m_field_animation_tracks;
    SceneAnimationSet                      m_animations;
    Vec<Arc<SceneAnimationLayer>>          m_animation_layers;
    float                                  m_brightness { 1.0f };
    bool                                   m_brightness_overridden { false };
    Eigen::Vector3f                        m_color { 1.0f, 1.0f, 1.0f };
    bool                                   m_color_overridden { false };
    Eigen::Vector3f                        m_base_color { 1.0f, 1.0f, 1.0f };
    float                                  m_base_alpha { 1.0f };
    TextureAnimatorState                   m_tex_anim {};
    bool                                   m_layer_playing { true };
    float                                  m_volume { 1.0f };
    Option<Arc<dyn<SceneSoundControl>>>    m_sound_control;
    Option<Arc<dyn<SceneParticleControl>>> m_particle_control;
    Option<Arc<VideoPlaybackState>>        m_video_control;

    Option<Arc<SceneMesh>> m_mesh;

    String m_cameraName;
    bool   m_perspective { false };
    bool   m_reflected { false };

    Option<Arc<SceneNodeLayer>> m_layer;
};

// ============================================================================
// SceneNodeLayer.h
// ============================================================================

enum class SceneEffectTargetKind
{
    Named,
    LayerPrevious,
    LayerNext,
};

struct SceneEffectTarget {
    SceneEffectTarget() = default;
    SceneEffectTarget(ref<str> value): kind(SceneEffectTargetKind::Named), key(rstd::into(value)) {}

    static auto Named(ref<str> value) -> SceneEffectTarget { return SceneEffectTarget(value); }
    auto        clone() const -> SceneEffectTarget {
        SceneEffectTarget target;
        target.kind = kind;
        target.key  = key.clone();
        return target;
    }
    static auto LayerPrevious() -> SceneEffectTarget {
        SceneEffectTarget target;
        target.kind = SceneEffectTargetKind::LayerPrevious;
        return target;
    }
    static auto LayerNext() -> SceneEffectTarget {
        SceneEffectTarget target;
        target.kind = SceneEffectTargetKind::LayerNext;
        return target;
    }

    SceneEffectTargetKind kind { SceneEffectTargetKind::Named };
    String                key;
};

struct SceneImageEffectNode {
    SceneEffectTarget            output;
    Arc<SceneNode>               sceneNode;
    bool                         uses_unit_final_quad { false };
    SceneShaderValueAnimationMap final_quad_shader_values;
};

struct SceneImageEffect {
    enum class CmdType
    {
        Copy,
    };
    struct Command {
        CmdType           cmd { CmdType::Copy };
        SceneEffectTarget dst;
        SceneEffectTarget src;
        i32               afterpos { 0 };
    };
    String        name;
    SceneEffectId id;
    SceneNodeId   owner;
    Vec<Command>  commands;
    void          AddNode(SceneImageEffectNode node) {
        m_nodes.push(Box<SceneImageEffectNode>::make(rstd::move(node)));
    }
    auto Nodes() { return m_nodes.deref_mut(); }
    auto Nodes() const -> slice<Box<SceneImageEffectNode>> { return m_nodes.as_slice(); }
    SceneUserVisibilityBinding visible_user_binding;
    bool                       runtime_visible { true };

private:
    Vec<Box<SceneImageEffectNode>> m_nodes;
};

class SceneNodeLayer {
public:
    SceneNodeLayer(SceneNode* node, float w, float h, ref<str> composite_target);

    void AddEffect(const Arc<SceneImageEffect>& node) {
        m_effects.push(node.clone());
        m_resolved = false;
        if (m_worldNode) m_worldNode->InvalidateDrawIndex();
    }
    bool SetEffectRuntimeVisible(SceneImageEffect& effect, bool visible) {
        if (effect.runtime_visible == visible) return false;
        effect.runtime_visible = visible;
        m_resolved             = false;
        return true;
    }
    usize                         EffectCount() const { return m_effects.len(); }
    auto&                         GetEffect(usize index) { return m_effects[index]; }
    Option<Arc<SceneImageEffect>> FindEffect(ref<str> name) {
        for (const auto& effect : m_effects) {
            if (effect && effect->name.as_str() == name) return Some(effect.clone());
        }
        return None();
    }
    bool HasRuntimeVisibleEffect() const {
        for (const auto& effect : m_effects) {
            if (effect && effect->runtime_visible) return true;
        }
        return false;
    }
    bool RequiresIntermediateTarget() const {
        return m_final_resolve_effect || m_published_effect || m_visible_resolve_effect ||
               m_effects.is_empty() || HasRuntimeVisibleEffect();
    }
    bool HasRenderEffects() const {
        return m_final_resolve_effect || m_published_effect || m_visible_resolve_effect ||
               HasRuntimeVisibleEffect();
    }
    void             SetSourceDraw(SceneNode& node);
    void             SetSourceGeometryTransforms(const Eigen::Matrix4d& intermediate,
                                                 const Eigen::Matrix4d& direct);
    void             ConfigureSourceDraw(bool intermediate);
    ref<str>         CompositeTarget() const { return m_composite_target.as_str(); }
    SceneMesh&       FinalMesh() { return *m_final_mesh.get(); }
    const SceneMesh& FinalMesh() const { return *m_final_mesh.as_ptr(); }
    void             AddPrefillNode(SceneImageEffectNode node) {
        m_prefill_nodes.push(rstd::move(node));
        m_resolved = false;
        if (m_worldNode) m_worldNode->InvalidateDrawIndex();
    }
    auto& PrefillNodes() { return m_prefill_nodes; }
    void  SetFullscreen(bool value) {
        fullscreen = value;
        m_resolved = false;
    }
    void SetFinalBlend(BlendMode m) {
        m_final_blend = m;
        m_resolved    = false;
    }
    void SetFinalMaterialState(const SceneMaterial& material) {
        m_final_blend       = material.Pipeline().blend_mode;
        m_final_depth_test  = material.Pipeline().depth_test;
        m_final_depth_write = material.Pipeline().depth_write;
        m_final_cull_mode   = material.Pipeline().cull_mode;
        m_resolved          = false;
    }
    BlendMode FinalBlend() const { return m_final_blend; }
    bool      FinalDepthTest() const { return m_final_depth_test; }
    bool      FinalDepthWrite() const { return m_final_depth_write; }
    ref<str>  FinalCamera() const { return m_final_camera.as_str(); }
    void      SetFinalTarget(ref<str> t) {
        m_final_target = rstd::into(t);
        m_resolved     = false;
    }
    ref<str> FinalTarget() const { return m_final_target.as_str(); }
    void     SetFinalCamera(ref<str> camera) {
        if (m_final_camera.as_str() == camera) return;
        m_final_camera = rstd::into(camera);
        m_resolved     = false;
    }
    void SetFinalResolveEffect(Arc<SceneImageEffect> effect) {
        m_final_resolve_effect = Some(rstd::move(effect));
        m_resolved             = false;
        if (m_worldNode) m_worldNode->InvalidateDrawIndex();
    }
    auto FinalResolveEffect() const -> SceneImageEffect* {
        return m_final_resolve_effect.is_some() ? m_final_resolve_effect->as_ptr().as_raw_ptr()
                                                : nullptr;
    }
    void SetPublishedEffect(Arc<SceneImageEffect> effect) {
        m_published_effect = Some(rstd::move(effect));
        m_resolved         = false;
        if (m_worldNode) m_worldNode->InvalidateDrawIndex();
    }
    auto PublishedEffect() const -> SceneImageEffect* {
        return m_published_effect.is_some() ? m_published_effect->as_ptr().as_raw_ptr() : nullptr;
    }
    void SetVisibleResolveEffect(Arc<SceneImageEffect> effect) {
        m_visible_resolve_effect = Some(rstd::move(effect));
        m_resolved               = false;
        if (m_worldNode) m_worldNode->InvalidateDrawIndex();
    }
    auto VisibleResolveEffect() const -> SceneImageEffect* {
        return m_visible_resolve_effect.is_some() ? m_visible_resolve_effect->as_ptr().as_raw_ptr()
                                                  : nullptr;
    }
    bool PublishesOutput() const { return static_cast<bool>(m_published_effect); }
    void SetVisibleOutputEnabled(bool value) {
        if (m_visible_output_enabled == value) return;
        m_visible_output_enabled = value;
        m_resolved               = false;
    }
    bool        VisibleOutputEnabled() const { return m_visible_output_enabled; }
    const auto& ResolvedEffects() const { return m_resolved_effects; }
    auto        ResolvedTarget(const SceneImageEffectNode& node) const -> SceneEffectTarget {
        if (m_direct_final_output == &node)
            return SceneEffectTarget::Named(m_final_target.as_str());
        return node.output.clone();
    }
    void SetFinalLocal(bool value) {
        m_final_local = value;
        m_resolved    = false;
    }
    void SetSkipWhenNoRuntimeEffect(bool value) { m_skip_when_no_runtime_effect = value; }
    bool SkipWhenNoRuntimeEffect() const { return m_skip_when_no_runtime_effect; }
    void SetRequiresSourceDraw(bool value) {
        if (m_requires_source_draw == value) return;
        m_requires_source_draw = value;
        m_resolved             = false;
    }
    bool RequiresSourceDraw() const { return m_requires_source_draw; }
    void SetIntermediateSourceBlend(BlendMode value) {
        m_intermediate_source_blend = Some(value);
        m_resolved                  = false;
    }
    Option<BlendMode> IntermediateSourceBlend() const { return m_intermediate_source_blend; }

    // Idempotent: second and later calls are no-ops until any of the
    // mutating setters above (or AddEffect) flips m_resolved back to false.
    void ResolveEffect(const SceneMesh& defualt_mesh, ref<str> effect_cam);

private:
    SceneNode* m_worldNode;
    SceneNode* m_sourceNode;
    float      m_width { 1.0f };
    float      m_height { 1.0f };
    String     m_composite_target;
    String     m_source_camera;
    struct SourceGeometryTransforms {
        Eigen::Matrix4d intermediate;
        Eigen::Matrix4d direct;
    };
    Option<SourceGeometryTransforms> m_source_geometry;
    bool                             m_source_intermediate { true };

    bool              fullscreen { false };
    bool              m_final_local { false };
    Box<SceneMesh>    m_final_mesh;
    BlendMode         m_final_blend;
    bool              m_final_depth_test { false };
    bool              m_final_depth_write { false };
    CullMode          m_final_cull_mode { CullMode::None };
    String            m_final_target { rstd::into(SpecTex_Default) };
    String            m_final_camera;
    bool              m_skip_when_no_runtime_effect { false };
    bool              m_requires_source_draw { true };
    Option<BlendMode> m_intermediate_source_blend;
    bool              m_visible_output_enabled { true };
    bool              m_resolved { false };

    Vec<Arc<SceneImageEffect>>    m_effects;
    Option<Arc<SceneImageEffect>> m_final_resolve_effect;
    Option<Arc<SceneImageEffect>> m_published_effect;
    Option<Arc<SceneImageEffect>> m_visible_resolve_effect;
    Vec<SceneImageEffect*>        m_resolved_effects;
    Vec<SceneImageEffectNode>     m_prefill_nodes;
    SceneImageEffectNode*         m_direct_final_output { nullptr };
};

struct SceneImageEffectRef {
    SceneEffectId id;
};

// ============================================================================
// ScenePostProcess.h
// Global synthetic draws and copies executed after scene traversal.
// ============================================================================

struct ScenePostProcessPass {
    Arc<SceneNode> node;   // synthetic; mesh + material only
    String         output; // RT key; empty -> SpecTex_Default
};

struct ScenePostProcessCopy {
    String src;
    String dst;
};

class ScenePostProcessStep {
    RSTD_ENUM(ScenePostProcessStep, (Pass, (ScenePostProcessPass value;)),
              (Copy, (ScenePostProcessCopy value;)))
};

struct ScenePostProcess {
    String                    name;
    Option<String>            single_sample_depth_target;
    Vec<ScenePostProcessStep> steps;
};

// SceneLight + SceneLightType live in the `wescene.scene:lighting` partition
// (see src/Scene/Lighting/Lighting.cppm).

class Scene;

// ============================================================================
// Interface/IImageParser.h (relocated)
// ============================================================================

enum class ImageParseErrorKind
{
    MissingContent,
    InvalidData,
    DecodeFailed,
    OutOfMemory,
};

struct ImageParseError {
    ImageParseErrorKind kind { ImageParseErrorKind::InvalidData };
    String              message;
};

using ImageReadyCallback = Arc<dyn<Fn<void(Arc<vrento::Image>)>>>;

enum class ImageRetention
{
    Parser,
    Source,
};

struct IImageParser {
    using Trait                  = IImageParser;
    static constexpr bool direct = false;

    template<typename Self, typename = void>
    struct Api {
        using Trait = IImageParser;

        // Parser-managed reads share live storage and an owned result for every registered read.
        // Released pixels may be decoded again; failed or interrupted reads remain retryable.
        auto Parse(ref<str> name) const -> Result<Arc<Image>, ImageParseError> {
            return rstd::trait_call<0>(this, name);
        }
        auto ParseMany(slice<String> names) const -> Vec<Result<Arc<Image>, ImageParseError>> {
            return rstd::trait_call<1>(this, names);
        }
        auto ParseHeader(ref<str> name) const -> Result<ImageHeader, ImageParseError> {
            return rstd::trait_call<2>(this, name);
        }
        auto Describe(ref<str> name) const -> Result<ImageDescription, ImageParseError> {
            return rstd::trait_call<3>(this, name);
        }
        // Parser-owned immutable content coalesces overlapping reads and reuses live storage.
        // Source-owned content stays pinned to the captured source's revision.
        auto Retention(ref<str> name) const -> ImageRetention {
            return rstd::trait_call<4>(this, name);
        }
    };

    template<typename T>
    using Funcs =
        TraitFuncs<&T::Parse, &T::ParseMany, &T::ParseHeader, &T::Describe, &T::Retention>;
};

class SceneImageSource {
public:
    auto Describe(ref<str> name) const -> Result<ImageDescription, ImageParseError> {
        if (auto runtime = m_runtime_images.get(name)) return Ok((**runtime)->Describe());
        if (m_parser && (*m_parser)->Retention(name) == ImageRetention::Parser)
            return (*m_parser)->Describe(name);
        auto cached = [&]() -> Option<Arc<ParsedImage>> {
            auto images = m_parsed->lock().unwrap_unchecked();
            auto found  = images->get(name);
            return found ? Some((*found)->clone()) : None<Arc<ParsedImage>>();
        }();
        if (cached) {
            auto content = (*cached)->try_lock();
            if (content.is_ok()) {
                auto image = rstd::move(content).unwrap();
                if (*image) return Ok((**image)->Describe());
            }
        }
        if (m_parser) return (*m_parser)->Describe(name);
        return Err(ImageParseError {
            .kind    = ImageParseErrorKind::MissingContent,
            .message = rstd::format("image parser unavailable for {}", name),
        });
    }

    auto Parse(ref<str> name) const -> Result<Arc<Image>, ImageParseError> {
        auto runtime = m_runtime_images.get(name);
        if (runtime.is_some()) return Ok((*runtime)->clone());
        if (m_parser && (*m_parser)->Retention(name) == ImageRetention::Parser)
            return (*m_parser)->Parse(name);
        auto cell = [&] {
            auto cache = m_parsed->lock().unwrap_unchecked();
            if (auto image = cache->get(name)) return (*image)->clone();
            auto created = Arc<ParsedImage>::make(None<Arc<Image>>());
            (void)cache->insert(String::make(name), created.clone());
            return created;
        }();
        auto content = cell->lock().unwrap_unchecked();
        if (*content) return Ok((**content).clone());
        if (m_parser.is_some()) {
            auto image = (*m_parser)->Parse(name);
            if (image.is_ok()) content->insert(image->clone());
            return image;
        }
        return Err(ImageParseError {
            .kind    = ImageParseErrorKind::MissingContent,
            .message = rstd::format("image parser unavailable for {}", name),
        });
    }

private:
    friend class Scene;
    using ParsedImage  = rstd::sync::Mutex<Option<Arc<Image>>>;
    using ParsedImages = HashMap<String, Arc<ParsedImage>>;
    Arc<rstd::sync::Mutex<ParsedImages>> m_parsed { Arc<rstd::sync::Mutex<ParsedImages>>::make(
        ParsedImages {}) };
    Option<Arc<dyn<IImageParser>>>       m_parser;
    HashMap<String, Arc<Image>>          m_runtime_images;
};

struct SceneDrawItemRecord {
    SceneDrawItemId id;
    SceneNodeId     node;
    SceneMeshId     mesh;
    SceneMaterialId material;
    u32             submesh_index { 0 };
};

struct DrawItemView {
    SceneNode*                node { nullptr };
    SceneMesh*                mesh { nullptr };
    const SceneMesh::Submesh* submesh { nullptr };
    SceneMaterial*            material { nullptr };
    u32                       submesh_index { 0 };
};

class SceneResourceIndex : NoCopy, NoMove {
public:
    SceneResourceIndex() = default;

    void Rebuild(Scene& scene, u32 generation);

    u32  Generation() const { return m_generation; }
    bool Empty() const { return m_scene == nullptr; }

    slice<SceneDrawItemRecord> DrawItems() const { return m_draw_items.as_slice(); }
    slice<SceneNode*>          Nodes() const { return m_nodes.as_slice(); }

    Option<SceneNodeId>         nodeId(const SceneNode& node) const;
    Option<SceneMeshId>         meshId(const SceneMesh& mesh) const;
    Option<SceneMaterialId>     materialId(const SceneMaterial& material) const;
    Option<SceneDrawItemId>     drawItemFor(SceneNodeId node, u32 submesh_index) const;
    Option<SceneTextureId>      textureId(ref<str> url) const;
    Option<SceneRenderTargetId> renderTargetId(ref<str> key) const;
    Option<SceneCameraId>       cameraId(ref<str> name) const;

    Option<DrawItemView>     resolve(SceneDrawItemId id) const;
    SceneNode*               node(SceneNodeId id) const;
    SceneMesh*               mesh(SceneMeshId id) const;
    SceneMaterial*           material(SceneMaterialId id) const;
    const SceneTexture*      texture(SceneTextureId id) const;
    const SceneRenderTarget* renderTarget(SceneRenderTargetId id) const;
    SceneRenderTarget*       mutableRenderTarget(SceneRenderTargetId id) const;
    SceneCamera*             camera(SceneCameraId id) const;
    slice<SceneMesh*>        Meshes() const { return m_meshes.as_slice(); }
    slice<SceneMaterial*>    Materials() const { return m_materials.as_slice(); }

private:
    struct DrawItemLookup {
        struct Range {
            usize first {}, count {};
        };
        Vec<Range>           ranges;
        Vec<SceneDrawItemId> items;

        auto find(u32 node, u32 submesh) const -> Option<SceneDrawItemId>;
    };

    friend class Scene;
    bool            Append(Scene& scene, SceneNode& node, u32 generation);
    SceneNodeId     RegisterNode(Scene&, SceneNode&);
    SceneMeshId     RegisterMesh(SceneMesh&);
    SceneMaterialId RegisterMaterial(Scene&, SceneMaterial&);
    void            RegisterDrawItems(Scene&, SceneNode&, SceneNodeId, const DrawItemLookup*);
    void            CollectNodes(Scene&, SceneNode*, HashSet<SceneNode*>&, Vec<SceneNode*>*);
    void            RebuildNamedResources();

    Scene* m_scene { nullptr };
    u32    m_generation { 0 };

    Vec<SceneNode*>          m_nodes;
    Vec<SceneMesh*>          m_meshes;
    Vec<SceneMaterial*>      m_materials;
    Vec<SceneDrawItemRecord> m_draw_items;
    DrawItemLookup           m_draw_lookup;

    HashMap<const SceneNode*, SceneNodeId>          m_node_ids;
    HashMap<const SceneMesh*, SceneMeshId>          m_mesh_ids;
    HashMap<const SceneMaterial*, SceneMaterialId>  m_material_ids;
    vrento::NamedIdentityIndex<SceneTextureId>      m_texture_ids;
    vrento::NamedIdentityIndex<SceneRenderTargetId> m_render_target_ids;
    vrento::NamedIdentityIndex<SceneCameraId>       m_camera_ids;
};

struct SceneTextureFrameView {
    rstd::array<float, 4> rotation { 1.0f, 0.0f, 0.0f, 1.0f };
    rstd::array<float, 2> translation { 0.0f, 0.0f };
    usize                 image_slot { 0 };
    u64                   revision { 1 };
};

struct SceneTextureAnimationView {
    using Trait                  = SceneTextureAnimationView;
    static constexpr bool direct = false;

    template<typename Self, typename = void>
    struct Api {
        using Trait = SceneTextureAnimationView;

        auto TextureFrame(SceneDrawItemId draw, usize texture_index) const
            -> Option<SceneTextureFrameView> {
            return rstd::trait_call<0>(this, draw, texture_index);
        }
    };

    template<typename T>
    using Funcs = TraitFuncs<&T::TextureFrame>;
};

class SceneTextureAnimationRegistry : NoCopy, NoMove {
public:
    void Rebuild(const Scene&);
    void Append(const Scene&, usize first_draw);
    void Advance(f64 delta);
    auto Frame(SceneDrawItemId, usize texture_index) const -> Option<SceneTextureFrameView>;

private:
    struct Animation {
        SpriteAnimation sprite;
        u64             revision { 1 };
    };

    struct Binding {
        String texture;
        usize  held_frame { 0 };
        bool   was_playing { true };
    };

    struct Entry {
        SceneNode*              node { nullptr };
        HashMap<usize, Binding> bindings;
    };

    void RegisterDraw(const Scene&, const SceneDrawItemRecord&, HashMap<String, Animation>*,
                      const Entry*);

    static u64 Key(SceneDrawItemId draw) {
        return (rstd::as_cast<u64>(draw.generation) << u64(32)) | rstd::as_cast<u64>(draw.index);
    }

    HashMap<String, Animation> m_animations;
    HashMap<u64, Entry>        m_entries;
};

class SceneTextureAnimationRuntime {
public:
    explicit SceneTextureAnimationRuntime(SceneTextureAnimationRegistry& animations)
        : m_animations(rstd::addressof(animations)) {}

    void Update(ref<SceneFrame> frame) { m_animations->Advance(frame->delta); }

private:
    SceneTextureAnimationRegistry* m_animations;
};

struct RenderSceneVersion {
    u64 value { 0 };
};

using RenderItemId = vrento::RenderItemId;

struct RenderTextureDescId {
    u32 index { u32::MAX };
    u64 generation { 0 };
};

struct RenderTargetDescId {
    u32 index { u32::MAX };
    u64 generation { 0 };
};

struct RenderItemRecord {
    RenderItemId               id;
    SceneDrawItemId            scene_draw_item;
    SceneNodeId                scene_node;
    SceneMeshId                scene_mesh;
    SceneMaterialId            scene_material;
    WallpaperLayerId           source_layer;
    u32                        submesh_index { 0 };
    Option<RenderTargetDescId> output_override;
};

struct RenderTextureDescRecord {
    RenderTextureDescId             id;
    SceneTextureId                  scene_texture;
    String                          key;
    SceneTexture                    desc;
    u64                             content_revision { 0 };
    Option<Arc<VideoPlaybackState>> video_control;
};

struct RenderTargetDescRecord {
    RenderTargetDescId  id;
    SceneRenderTargetId scene_render_target;
    String              key;
    SceneRenderTarget   desc;
};

struct RenderLinkSourceRecord {
    WallpaperLayerId   source_layer;
    SceneNodeId        scene_node;
    String             render_target_key;
    RenderTargetDescId render_target;
};

struct SceneShadowViewport {
    f32 x {};
    f32 y {};
    f32 width {};
    f32 height {};
    i32 scissor_x {};
    i32 scissor_y {};
    u32 scissor_width {};
    u32 scissor_height {};
};

} // namespace owe

export namespace rstd
{

template<>
struct Impl<Copy, owe::SceneShadowViewport> {};

} // namespace rstd

export namespace owe
{

struct SceneShadowDefinition {
    String                   target;
    Vec<SceneShadowViewport> viewports;

    auto Clone() const -> SceneShadowDefinition {
        return {
            .target    = target.clone(),
            .viewports = viewports.clone(),
        };
    }
};

struct RenderShadowCasterRecord {
    RenderItemId       render_item;
    Arc<SceneMaterial> material;
    u32                instance_count { 1 };
};

struct SceneMeshDirtyEvent {
    SceneMeshId         mesh;
    SceneMeshDirtyFlags flags { SceneMeshDirtyNone };
};

struct SceneMaterialDirtyEvent {
    SceneMaterialId         material;
    SceneMaterialDirtyFlags flags { SceneMaterialDirtyNone };
};

struct SceneRenderTargetDirtyEvent {
    String name;
    i32    old_width { 0 };
    i32    old_height { 0 };
    i32    width { 0 };
    i32    height { 0 };
};

struct SceneMaterialTextureSlotMutation {
    bool                    changed { false };
    Option<SceneMaterialId> material;
};

struct SceneShaderVariantMutation {
    Option<Arc<SceneShader>> shader;
    SceneShaderVariant       variant;
};

struct SceneMaterialShaderVariantMutation {
    bool                    changed { false };
    Option<SceneMaterialId> material;
};

enum class SceneUserPropertyDiagnosticCode
{
    SceneVfsUnavailable,
    UnsupportedShaderComboValue,
    MissingShaderVariantDescriptor,
    ShaderComboCompileFailed,
};

struct SceneUserPropertyDiagnostic {
    String                          key;
    SceneUserPropertyDiagnosticCode code {
        SceneUserPropertyDiagnosticCode::UnsupportedShaderComboValue
    };
    String material;
    String combo;
    String message;

    auto Clone() const -> SceneUserPropertyDiagnostic {
        return {
            .key      = key.clone(),
            .code     = code,
            .material = material.clone(),
            .combo    = combo.clone(),
            .message  = message.clone(),
        };
    }
};

class AudioResponseDemand : NoCopy, NoMove {
    struct State;

public:
    using Callback = Arc<dyn<rstd::Fn<void(bool)>>>;

    class ReconciliationScope : NoCopy {
    public:
        ReconciliationScope(ReconciliationScope&&) noexcept;
        ReconciliationScope& operator=(ReconciliationScope&&) noexcept;
        ~ReconciliationScope();

    private:
        friend class AudioResponseDemand;
        explicit ReconciliationScope(Arc<State> state);
        void Finish();

        Option<Arc<State>> m_state;
    };

    AudioResponseDemand();
    ~AudioResponseDemand();

    auto Acquire() -> Box<dyn<UniformBindingLease>>;
    auto BeginReconciliation() -> ReconciliationScope;
    void SetCallback(Option<Callback> callback);
    template<typename F>
    void SetCallback(F callback) {
        SetCallback(Some(Callback::make(rstd::move(callback))));
    }
    void SetEnabled(bool enabled);
    bool Active() const;

private:
    struct Lease;
    static void BeginReconciliation(State& state);
    static void EndReconciliation(State& state);
    static void Update(State& state, i32 delta);
    Arc<State>  m_state;
};

class SceneAudioAverage : NoCopy, NoMove {
public:
    auto Len() const -> usize { return m_values.len(); }
    auto Load(usize index) const -> f32 { return m_values[index].load(Ordering::Relaxed); }
    void Store(usize index, f32 value) { m_values[index].store(value, Ordering::Relaxed); }

private:
    array<Atomic<f32>, 16> m_values {};
};

class RenderSceneSnapshot {
public:
    RenderSceneSnapshot() = default;

    void Rebuild(Scene& scene, RenderSceneVersion version);

    RenderSceneVersion Version() const { return m_version; }

    slice<RenderItemRecord>        RenderItems() const { return m_render_items.as_slice(); }
    slice<RenderTextureDescRecord> TextureDescs() const { return m_texture_descs.as_slice(); }
    slice<RenderTargetDescRecord>  RenderTargetDescs() const {
        return m_render_target_descs.as_slice();
    }
    slice<SceneShadowDefinition> ShadowDefinitions() const {
        return m_shadow_definitions.as_slice();
    }
    slice<RenderShadowCasterRecord> ShadowCasters() const { return m_shadow_casters.as_slice(); }

    const RenderItemRecord*        renderItem(RenderItemId id) const;
    const RenderTextureDescRecord* textureDesc(RenderTextureDescId id) const;
    const RenderTargetDescRecord*  renderTargetDesc(RenderTargetDescId id) const;

    Option<RenderItemId>          renderItemFor(SceneDrawItemId id) const;
    Option<RenderTextureDescId>   textureDescId(ref<str> key) const;
    Option<RenderTargetDescId>    renderTargetDescId(ref<str> key) const;
    slice<RenderItemId>           renderItemsFor(WallpaperLayerId id) const;
    slice<RenderItemId>           renderItemsFor(SceneMaterialId id) const;
    slice<RenderItemId>           renderItemsFor(SceneMeshId id) const;
    const RenderLinkSourceRecord* linkSource(WallpaperLayerId id) const;
    const BTreeSet<i32>&          LinkedLayerIds() const { return m_linked_layer_ids; }
    bool                          HasLinkConsumer(WallpaperLayerId id) const;

private:
    RenderSceneVersion m_version;

    Vec<RenderItemRecord>         m_render_items;
    Vec<RenderTextureDescRecord>  m_texture_descs;
    Vec<RenderTargetDescRecord>   m_render_target_descs;
    Vec<SceneShadowDefinition>    m_shadow_definitions;
    Vec<RenderShadowCasterRecord> m_shadow_casters;

    HashMap<rstd::uint64_t, RenderItemId>      m_render_item_ids;
    HashMap<String, RenderTextureDescId>       m_texture_desc_ids;
    HashMap<String, RenderTargetDescId>        m_render_target_desc_ids;
    HashMap<i32, Vec<RenderItemId>>            m_source_layer_items;
    HashMap<rstd::uint64_t, Vec<RenderItemId>> m_material_render_items;
    HashMap<rstd::uint64_t, Vec<RenderItemId>> m_mesh_render_items;
    Vec<RenderLinkSourceRecord>                m_link_sources;
    HashMap<i32, u32>                          m_link_source_ids;
    BTreeSet<i32>                              m_linked_layer_ids;
};

RenderSceneSnapshot ExtractRenderSceneSnapshot(Scene& scene);

class SceneCameraRegistry : NoCopy, NoMove {
    friend class Scene;

    void Register(String name, Arc<SceneCamera> camera) {
        if (! m_cameras.contains_key(name.as_str())) m_names.push(name.clone());
        (void)m_cameras.insert(rstd::move(name), rstd::move(camera));
    }
    void Remove(slice<String> names) {
        HashSet<String> removed;
        for (const auto& name : names) {
            if (m_cameras.remove(name.as_str()).is_some()) (void)removed.insert(name.clone());
        }
        if (! removed.is_empty())
            m_names.retain([&](const String& name) {
                return ! removed.contains(name.as_str());
            });
        if (m_active_name.is_some() && removed.contains((*m_active_name).as_str()))
            m_active_name = None();
    }
    void SetActive(ref<str> name) { m_active_name = Some(String::make(name)); }

public:
    auto Camera(ref<str> name) const -> Option<ref<SceneCamera>> {
        auto camera = m_cameras.get(name);
        return camera.is_some() ? Some((**camera).deref()) : None();
    }
    auto CameraMut(ref<str> name) -> Option<mut_ref<SceneCamera>> {
        auto camera = m_cameras.get_mut(name);
        return camera.is_some() ? Some((**camera).deref_mut()) : None();
    }
    auto Handle(ref<str> name) const -> Option<Arc<SceneCamera>> {
        auto camera = m_cameras.get(name);
        return camera.is_some() ? Some((**camera).clone()) : None();
    }
    auto Names() const -> slice<String> { return m_names.as_slice(); }
    auto ActiveName() const -> Option<ref<str>> {
        return m_active_name.is_some() ? Some((*m_active_name).as_str()) : None();
    }

private:
    HashMap<String, Arc<SceneCamera>> m_cameras;
    Vec<String>                       m_names;
    Option<String>                    m_active_name;
};

// ============================================================================
// Scene.h
// ============================================================================

class Scene : NoCopy, NoMove {
    template<typename T>
    class UserBindingIndex {
        struct Entry {
            explicit Entry(Box<dyn<FnMut<void(T)>>> callback)
                : callback(Some(rstd::move(callback))) {}
            Option<Box<dyn<FnMut<void(T)>>>> callback;
            bool                             active { true };
        };
        struct OwnerBinding {
            String key;
            u64    id;
        };

    public:
        void Register(String key, Box<dyn<FnMut<void(T)>>> callback, SceneNodeId owner) {
            auto bindings = m_by_key.get_mut(key.as_str());
            if (bindings.is_none()) {
                (void)m_by_key.insert(key.clone(), BTreeMap<u64, Arc<Entry>> {});
                bindings = m_by_key.get_mut(key.as_str());
            }
            auto id   = m_next_id;
            m_next_id = m_next_id.checked_add(u64(1)).unwrap();
            (void)(*bindings)->insert(u64(id), Arc<Entry>::make(rstd::move(callback)));
            if (! owner.Valid()) return;
            auto owned = m_by_owner.get_mut(OwnerKey(owner));
            if (owned.is_none()) {
                (void)m_by_owner.insert(OwnerKey(owner), Vec<OwnerBinding> {});
                owned = m_by_owner.get_mut(OwnerKey(owner));
            }
            (*owned)->push(OwnerBinding { rstd::move(key), id });
        }

        bool Apply(ref<str> key, T value) {
            auto snapshot = [&] {
                Vec<Arc<Entry>> result;
                auto            bindings = m_by_key.get(key);
                if (bindings.is_none()) return result;
                for (auto [id, entry] : (*bindings)->iter()) {
                    (void)id;
                    result.push(entry->clone());
                }
                return result;
            }();
            if (snapshot.is_empty()) return false;
            for (auto& entry : snapshot) {
                if (! entry->active) continue;
                auto callback = entry->callback.take();
                if (callback.is_none()) continue;
                (*callback)->operator()(value);
                if (entry->active) entry->callback = callback.take();
            }
            return true;
        }

        usize Remove(SceneNodeId owner) {
            auto owned = m_by_owner.remove(OwnerKey(owner));
            if (owned.is_none()) return usize();
            usize removed {};
            for (const auto& item : *owned) {
                auto bindings = m_by_key.get_mut(item.key.as_str());
                if (bindings.is_none()) continue;
                auto entry = (*bindings)->remove(item.id);
                if (entry.is_some()) {
                    (*entry)->active   = false;
                    (*entry)->callback = None();
                    ++removed;
                }
                if ((*bindings)->is_empty()) (void)m_by_key.remove(item.key.as_str());
            }
            return removed;
        }

    private:
        static u64 OwnerKey(SceneNodeId owner) {
            return (rstd::as_cast<u64>(owner.generation) << u64(32)) |
                   rstd::as_cast<u64>(owner.index);
        }
        HashMap<String, BTreeMap<u64, Arc<Entry>>> m_by_key;
        HashMap<u64, Vec<OwnerBinding>>            m_by_owner;
        u64                                        m_next_id { 1 };
    };

    template<typename T>
    class MaterialBindingIndex {
        struct OwnerBinding {
            String key;
            u64    id;
        };

    public:
        void Register(String key, T binding, SceneNodeId owner) {
            auto bindings = m_by_key.get_mut(key.as_str());
            if (bindings.is_none()) {
                (void)m_by_key.insert(key.clone(), BTreeMap<u64, T> {});
                bindings = m_by_key.get_mut(key.as_str());
            }
            auto id   = m_next_id;
            m_next_id = m_next_id.checked_add(u64(1)).unwrap();
            (void)(*bindings)->insert(u64(id), rstd::move(binding));
            if (! owner.Valid()) return;
            auto owned = m_by_owner.get_mut(OwnerKey(owner));
            if (owned.is_none()) {
                (void)m_by_owner.insert(OwnerKey(owner), Vec<OwnerBinding> {});
                owned = m_by_owner.get_mut(OwnerKey(owner));
            }
            (*owned)->push(OwnerBinding { rstd::move(key), id });
        }

        auto Snapshot(ref<str> key) const -> Vec<T> {
            Vec<T> result;
            auto   bindings = m_by_key.get(key);
            if (bindings.is_none()) return result;
            for (auto [id, binding] : (*bindings)->iter()) {
                (void)id;
                result.push(binding->clone());
            }
            return result;
        }

        auto Snapshot(ref<str> key, SceneNodeId owner) const -> Vec<T> {
            Vec<T> result;
            auto   owned    = m_by_owner.get(OwnerKey(owner));
            auto   bindings = m_by_key.get(key);
            if (owned.is_none() || bindings.is_none()) return result;
            for (const auto& item : **owned) {
                if (item.key != key) continue;
                auto binding = (*bindings)->get(item.id);
                if (binding.is_some()) result.push((**binding).clone());
            }
            return result;
        }

        usize Remove(SceneNodeId owner) {
            auto owned = m_by_owner.remove(OwnerKey(owner));
            if (owned.is_none()) return usize();
            usize removed {};
            for (const auto& item : *owned) {
                auto bindings = m_by_key.get_mut(item.key.as_str());
                if (bindings.is_none()) continue;
                if ((*bindings)->remove(item.id).is_some()) ++removed;
                if ((*bindings)->is_empty()) (void)m_by_key.remove(item.key.as_str());
            }
            return removed;
        }

    private:
        static u64 OwnerKey(SceneNodeId owner) {
            return (rstd::as_cast<u64>(owner.generation) << u64(32)) |
                   rstd::as_cast<u64>(owner.index);
        }
        HashMap<String, BTreeMap<u64, T>> m_by_key;
        HashMap<u64, Vec<OwnerBinding>>   m_by_owner;
        u64                               m_next_id { 1 };
    };

public:
    Scene();
    ~Scene();

    auto RegisterLight(Box<SceneLight> light) -> mut_ref<SceneLight>;
    auto Lights() const -> slice<Box<SceneLight>>;
    auto RegisterPostProcess(Box<ScenePostProcess> post_process) -> mut_ref<ScenePostProcess>;
    auto PostProcesses() const -> slice<Box<ScenePostProcess>>;
    void RegisterShadowDefinition(SceneShadowDefinition definition);
    auto ShadowDefinitions() const -> slice<SceneShadowDefinition>;

    struct ShaderUserBinding {
        Arc<SceneMaterial> material;
        String             uniform;
        auto clone() const -> ShaderUserBinding { return { material.clone(), uniform.clone() }; }
    };

    void RegisterShaderUserBinding(String key, Arc<SceneMaterial> material, String uniform,
                                   SceneNodeId owner = {});
    auto ShaderUserBindings(ref<str> key) const -> Vec<ShaderUserBinding>;

    struct ShaderComboUserBinding {
        Arc<SceneMaterial>      material;
        String                  combo;
        String                  fallback;
        HashMap<String, String> options;
        auto                    clone() const -> ShaderComboUserBinding {
            return { material.clone(), combo.clone(), fallback.clone(), options.clone() };
        }
    };
    void RegisterShaderComboUserBinding(String key, ShaderComboUserBinding binding,
                                        SceneNodeId owner = {});
    auto ShaderComboUserBindings(ref<str> key) const -> Vec<ShaderComboUserBinding>;

    // Like the material bindings above, this index is scene-wide and outlives
    // the parse, but not every parsed node reaches the finalized scene: the
    // prototype objects ResolveRegisteredAsset parses purely as spawn
    // templates are dropped from the node map and die with the parse context.
    // Retain both the node and its materials so a binding left pointing at
    // such an object stays valid instead of dangling.
    struct ImagePropertyBinding {
        Arc<SceneNode>          node;
        Vec<Arc<SceneMaterial>> materials;
        auto                    clone() const -> ImagePropertyBinding {
            ImagePropertyBinding result { .node = node.clone() };
            result.materials.reserve(materials.len());
            for (const auto& material : materials) result.materials.push(material.clone());
            return result;
        }
    };
    void RegisterImageColorUserBinding(String key, const Arc<SceneNode>& node,
                                       slice<Arc<SceneMaterial>> materials);
    void RegisterImageAlphaUserBinding(String key, const Arc<SceneNode>& node,
                                       slice<Arc<SceneMaterial>> materials);
    auto ImageColorUserBindings(ref<str> key) const -> Vec<ImagePropertyBinding>;
    auto ImageAlphaUserBindings(ref<str> key) const -> Vec<ImagePropertyBinding>;
    auto ImageColorUserBindings(ref<str> key, SceneNodeId owner) const -> Vec<ImagePropertyBinding>;
    auto ImageAlphaUserBindings(ref<str> key, SceneNodeId owner) const -> Vec<ImagePropertyBinding>;

    void RegisterUserTextBinding(String key, Box<dyn<FnMut<void(ref<str>)>>> setter,
                                 SceneNodeId owner = {});
    bool ApplyUserTextBindings(ref<str> key, const Json& property);

    void  RegisterUserPropertyBinding(String key, Box<dyn<FnMut<void(ref<Json>)>>> setter,
                                      SceneNodeId owner = {});
    bool  ApplyUserPropertyBindings(ref<str> key, const Json& property);
    usize RemoveNodeUserBindings(SceneNodeId owner);

    struct MaterialTextureUserBinding {
        Arc<SceneMaterial>     material;
        u32                    slot { 0 };
        String                 fallback;
        Option<Arc<SceneNode>> solid_color_node;
        array<float, 3>        solid_base_color { 1.0f, 1.0f, 1.0f };
        auto                   clone() const -> MaterialTextureUserBinding {
            return {
                .material         = material.clone(),
                .slot             = slot,
                .fallback         = fallback.clone(),
                .solid_color_node = solid_color_node.is_some() ? Some((*solid_color_node).clone())
                                                               : None<Arc<SceneNode>>(),
                .solid_base_color = solid_base_color,
            };
        }
    };
    void  RegisterMaterialTextureUserBinding(String key, MaterialTextureUserBinding binding,
                                             SceneNodeId owner = {});
    auto  MaterialTextureUserBindings(ref<str> key) const -> Vec<MaterialTextureUserBinding>;
    usize RemoveNodeMaterialBindings(SceneNodeId owner);

    void RegisterCameraPath(Arc<SceneCameraPath>);
    void RegisterCameraPathUserBinding(String key, Arc<SceneCameraPath>);
    void RegisterTexture(String name, SceneTexture texture);
    bool RemoveTexture(ref<str> name);
    bool RemoveRenderTarget(ref<str> name);
    auto Texture(ref<str> name) const -> Option<ref<SceneTexture>>;
    auto TextureContentRevision(ref<str> name) const -> u64;
    auto TextureResource(SceneTextureId id) const -> Option<vrento::resource::TextureResourceRef>;
    auto TargetResource(SceneRenderTargetId id) const
        -> Option<vrento::resource::TextureResourceRef>;
    auto  TargetResource(ref<str>                             name,
                         vrento::resource::TextureRequestKind kind =
                             vrento::resource::TextureRequestKind::RenderTarget,
                         u32 samples = u32(1)) -> Option<vrento::resource::TextureResourceRef>;
    void  PublishResourceDefinitions();
    auto  VideoControl(ref<str> name) const -> Option<Arc<VideoPlaybackState>>;
    auto  TextureNames() const -> slice<String> { return m_texture_names.as_slice(); }
    void  RegisterRenderTarget(String name, SceneRenderTarget target);
    bool  RegisterNodeRenderTarget(SceneNodeId owner, String name, SceneRenderTarget target);
    usize RemoveNodeRenderTargets(slice<SceneNodeId> owners);
    auto  RenderTarget(ref<str> name) const -> Option<ref<SceneRenderTarget>>;
    auto  RenderTargetMut(ref<str> name) -> Option<mut_ref<SceneRenderTarget>>;
    auto  RenderTargetNames() const -> slice<String> { return m_render_target_names.as_slice(); }
    void  RegisterCamera(String name, Arc<SceneCamera> camera);
    bool  RegisterNodeCamera(SceneNodeId owner, String name, Arc<SceneCamera> camera);
    Vec<String> RemoveNodeCameras(slice<SceneNodeId> owners);
    auto        Camera(ref<str> name) const -> Option<ref<SceneCamera>>;
    auto        CameraMut(ref<str> name) -> Option<mut_ref<SceneCamera>>;
    auto        CameraHandle(ref<str> name) const -> Option<Arc<SceneCamera>>;
    auto        CameraNames() const -> slice<String> { return m_camera_registry->Names(); }
    auto CameraRegistry() const -> Arc<SceneCameraRegistry> { return m_camera_registry.clone(); }
    bool SetActiveCamera(ref<str> name);
    auto ActiveCamera() const -> Option<ref<SceneCamera>>;
    void UpdateCameraFillMode(u32 width, u32 height, FillMode mode);
    auto ActiveCameraHandle() const -> Option<Arc<SceneCamera>>;
    auto ActiveCameraTransforms() const -> Option<SceneCameraTransforms>;
    bool SetActiveCameraTransforms(const SceneCameraTransforms& transforms);

    Option<SceneImageEffectRef> FindNodeImageEffect(const SceneNode& node, ref<str> name);
    Option<SceneImageEffectRef> FindNodeImageEffect(const SceneNode& node, usize index);
    usize                       NodeImageEffectCount(const SceneNode& node);
    String                      ImageEffectName(const SceneImageEffectRef& ref) const;
    bool                        ImageEffectRuntimeVisible(const SceneImageEffectRef& ref) const;
    SceneMaterial*              ImageEffectMaterial(const SceneImageEffectRef& ref, usize index);
    usize                       ImageEffectMaterialCount(const SceneImageEffectRef& ref) const;
    bool SetImageEffectMaterialShaderValueByKey(const SceneImageEffectRef& effect_ref,
                                                ref<str> material_key, const ShaderValue& value);
    bool SetImageEffectRuntimeVisible(const SceneImageEffectRef& ref, bool visible);
    void EnablePlanarReflection();
    bool PlanarReflectionEnabled() const { return m_planar_reflection_enabled; }
    void SetTransparentSorting(bool enabled) {
        if (m_transparent_sorting == enabled) return;
        m_transparent_sorting = enabled;
        m_render_graph_dirty  = true;
    }
    bool TransparentSorting() const { return m_transparent_sorting; }
    bool ConsumeRenderGraphDirty();
    bool ApplyUserNodeVisibilityBindings(ref<str> key, const Json& property,
                                         bool keep_scripted = false);
    bool ApplyUserImageEffectVisibilityBindings(ref<str> key, const Json& property);
    bool ApplyUserLightVisibilityBindings(ref<str> key, const Json& property);
    bool ApplyUserCameraPathVisibilityBindings(ref<str> key, const Json& property);

    void RegisterSoundVolumeBinding(ref<str> key, Arc<dyn<SceneSoundControl>> control,
                                    SceneNodeId owner = {}) {
        m_sound_volume_user_index.Register(String::make(key), rstd::move(control), owner);
    }
    auto SoundVolumeBindings(ref<str> key) const -> Vec<Arc<dyn<SceneSoundControl>>> {
        return m_sound_volume_user_index.Snapshot(key);
    }
    void RegisterParticleOverrideBinding(String key, Arc<dyn<SceneParticleOverrideControl>> control,
                                         SceneNodeId owner = {}) {
        m_particle_override_user_index.Register(rstd::move(key), rstd::move(control), owner);
    }
    auto ParticleOverrideBindings(ref<str> key) const
        -> Vec<Arc<dyn<SceneParticleOverrideControl>>> {
        return m_particle_override_user_index.Snapshot(key);
    }

    auto Root() const -> ref<SceneNode> { return m_scene_graph.deref(); }
    auto RootMut() -> mut_ref<SceneNode> { return m_scene_graph.deref_mut(); }
    void SetRoot(Box<SceneNode> root) {
        RegisterNode(*root);
        m_scene_graph = rstd::move(root);
    }
    SceneNodeId RegisterNode(SceneNode& node, Option<WallpaperLayerId> wallpaper = None());
    bool        RemoveDetachedNodeRegistrations(slice<Arc<SceneNode>> nodes);
    bool        RequestLayerDeletion(SceneNode& node);
    void        ProcessLayerDeletions();
    void        RegisterLayerCompanions(SceneNode& node, slice<Arc<SceneNode>> companions);
    void        SetLayerRemovalObserver(Box<dyn<FnMut<void(SceneNode&)>>> observer) {
        m_layer_removal_observer = Some(rstd::move(observer));
    }
    void          ReleaseRetiredLayers() { m_retired_layer_nodes.clear(); }
    SceneEffectId RegisterEffect(SceneNodeId owner, SceneNodeLayer& layer,
                                 Arc<SceneImageEffect> effect);
    // Call after detaching the node and invalidating its script handles.
    usize RemoveNodeImageEffects(SceneNodeId owner);
    void  AttachRuntimeNode(SceneNode& parent, Arc<SceneNode> node);
    bool  ReparentNode(SceneNode& node, SceneNode* parent, bool adjust_transform = false);
    auto  LayerIndex(const SceneNode& node) const -> Option<usize>;
    bool  SortLayer(SceneNode& node, usize index);
    auto AudioDemand() const -> ref<AudioResponseDemand> { return m_audio_response_demand.deref(); }
    auto AudioDemandMut() -> mut_ref<AudioResponseDemand> {
        return m_audio_response_demand.deref_mut();
    }
    auto AudioDemandHandle() const -> Arc<AudioResponseDemand> {
        return m_audio_response_demand.clone();
    }

    void SetImageParser(Arc<dyn<IImageParser>> parser) {
        m_image_parser  = Some(rstd::move(parser));
        m_parsed_images = Arc<rstd::sync::Mutex<SceneImageSource::ParsedImages>>::make(
            SceneImageSource::ParsedImages {});
    }
    auto CaptureImageSource() const -> Arc<SceneImageSource>;
    auto ParseImage(ref<str> name) const -> Result<Arc<Image>, ImageParseError>;
    auto ParseImages(slice<String> names) const -> Vec<Result<Arc<Image>, ImageParseError>>;
    auto ParseImageHeader(ref<str> name) const -> Result<ImageHeader, ImageParseError>;
    void RegisterRuntimeImage(String name, Arc<Image> image);

    template<typename T>
    void InstallExtension(Box<T> extension) {
        for (usize index {}; index < m_extensions.len(); ++index) {
            if (! rstd::any::is<Box<T>>(m_extensions[index].as_ref())) continue;
            m_extensions[index] = Box<dyn<Any>>::make(rstd::move(extension));
            return;
        }
        m_extensions.push(Box<dyn<Any>>::make(rstd::move(extension)));
    }

    template<typename T>
    auto Extension() const -> Option<ref<T>> {
        for (usize index {}; index < m_extensions.len(); ++index) {
            auto holder = rstd::any::downcast_ref<Box<T>>(m_extensions[index].as_ref());
            if (holder.is_some()) return Some((**holder).as_ref());
        }
        return None();
    }

    template<typename T>
    auto ExtensionMut() -> Option<mut_ref<T>> {
        for (usize index {}; index < m_extensions.len(); ++index) {
            auto holder = rstd::any::downcast_mut<Box<T>>(m_extensions[index].deref_mut());
            if (holder.is_some()) return Some((**holder).deref_mut());
        }
        return None();
    }

    auto Register(Box<dyn<UniformSource>> source) -> UniformSourceId {
        return m_uniforms.Register(rstd::move(source));
    }
    bool AttachGlobal(UniformSourceId source, i32 priority = i32()) {
        return m_uniforms.AttachGlobal(source, priority);
    }
    bool AttachNode(SceneNodeId node, UniformSourceId source, i32 priority = i32()) {
        return m_uniforms.AttachNode(node, source, priority);
    }
    auto Resolve(UniformSourceId source) const -> Option<ref<dyn<UniformSource>>> {
        return m_uniforms.Resolve(source);
    }
    auto RetainUniformSource(UniformSourceId source) const -> Option<vrento::UniformSourceOwner> {
        return m_uniforms.Retain(source);
    }
    auto GlobalSources() const -> slice<UniformSourceAttachment> {
        return m_uniforms.GlobalSources();
    }
    auto NodeSources(SceneNodeId node) const -> slice<UniformSourceAttachment> {
        return m_uniforms.NodeSources(node);
    }
    // Sources still referenced by another attachment or block remain registered.
    usize RemoveNodeUniformSources(SceneNodeId node) {
        auto sources = m_uniforms.DetachNode(node);
        for (const auto& attachment : sources) (void)m_uniforms.Unregister(attachment.source);
        return sources.len();
    }
    bool RegisterUniformBlock(UniformBlockDefinition definition) {
        return m_uniforms.RegisterBlock(rstd::move(definition));
    }
    auto ResolveUniformBlock(u64 identity) const -> Option<ref<UniformBlockDefinition>> {
        return m_uniforms.ResolveBlock(identity);
    }
    SceneRuntime&       Runtime() noexcept { return m_runtime; }
    const SceneRuntime& Runtime() const noexcept { return m_runtime; }
    auto                TextureFrame(SceneDrawItemId draw, usize texture_index) const
        -> Option<SceneTextureFrameView> {
        return m_texture_animations.Frame(draw, texture_index);
    }

    void SetSceneId(String scene_id) { m_scene_id = rstd::move(scene_id); }
    auto SceneId() const -> ref<str> { return m_scene_id.as_str(); }

    auto DefaultEffectMesh() const -> ref<SceneMesh> {
        return ref<SceneMesh>::from_raw_parts(&m_default_effect_mesh);
    }
    auto DefaultEffectMeshMut() -> mut_ref<SceneMesh> {
        return mut_ref<SceneMesh>::from_raw_parts(&m_default_effect_mesh);
    }

    auto AudioAverage(usize index) const -> f32 { return m_audio_average->Load(index); }
    auto AudioAverageHandle() const -> Arc<SceneAudioAverage> { return m_audio_average.clone(); }

    void SetOrtho(array<i32, 2> extent) { m_ortho = rstd::move(extent); }
    auto Ortho() const -> array<i32, 2> { return m_ortho; }
    void SetViewportScale(f32 scale) {
        m_viewport_scale = scale.is_finite() && scale > f32() ? scale : f32(1.0f);
    }
    auto ViewportScale() const -> f32 { return m_viewport_scale; }
    auto OrthographicProjectionExtent() const -> array<double, 2> {
        const double scale = static_cast<double>(m_viewport_scale.to_primitive());
        return { static_cast<double>(m_ortho[usize()].to_primitive()) / scale,
                 static_cast<double>(m_ortho[usize(1)].to_primitive()) / scale };
    }
    void SetPointerPosition(array<float, 2> position) { m_pointer_position = rstd::move(position); }
    auto PointerPosition() const -> array<float, 2> { return m_pointer_position; }
    // Without depth, intersect z=0; otherwise unproject the supplied NDC depth.
    auto ScreenToWorld(array<float, 2> position, Option<double> depth = None()) -> Eigen::Vector3d;
    bool HitTestNode(SceneNode& node, array<float, 2> position);
    void SetPointerInWindow(bool inside) { m_pointer_in_window = inside; }
    bool PointerInWindow() const { return m_pointer_in_window; }
    void SetClearColor(array<float, 3> color) { m_clear_color = rstd::move(color); }
    auto ClearColor() const -> array<float, 3> { return m_clear_color.clone(); }
    // Lets consecutive refracting particle systems sample one background copy.
    void SetSharesRefractionCopies(bool value) { m_shares_refraction_copies = value; }
    bool SharesRefractionCopies() const { return m_shares_refraction_copies; }
    void SetClearColorUserKey(String key) { m_clear_color_user_key = rstd::move(key); }
    auto ClearColorUserKey() const -> ref<str> { return m_clear_color_user_key.as_str(); }

    void PassFrameTime(double delta) { m_runtime.Advance(f64(delta)); }
    void TickNodeFieldAnimations();
    auto ConsumeAnimationEvents() -> Vec<SceneAnimationEventDispatch>;
    void RegisterTransformUpdater(Box<dyn<FnMut<void(f64)>>> updater, SceneNodeId owner = {});
    void TickTransformUpdaters();

    void RegisterLinkedCamera(String source, String linked,
                              SceneCameraLinkMode mode = SceneCameraLinkMode::Clone);
    void UpdateLinkedCamera(ref<str> name);
    void SetActiveCameraViewOffset(const Eigen::Vector3d& offset);

    void   TickCameraPaths();
    void   TickMaterialShaderAnimations();
    void   CaptureCameraPathViewports();
    String EnsureLinkRenderTarget(WallpaperLayerId source_layer, const SceneNode& source_node);
    bool   EnsureTextureDescriptor(ref<str> key);
    bool   SetMaterialShaderValue(SceneMaterial& material, ref<str> uniform_name,
                                  const ShaderValue& value);
    bool   SetMaterialShaderValueByKey(SceneMaterial& material, ref<str> material_key,
                                       const ShaderValue& value);
    SceneMaterialTextureSlotMutation SetMaterialTextureSlot(SceneMaterial& material, u32 slot,
                                                            ref<str> texture);
    bool SetMaterialLayerPreviousSource(SceneMaterial& material, u32 slot, SceneNodeId layer,
                                        ref<str> composite_target);
    bool SetMaterialDepthAttachmentSource(SceneMaterial& material, u32 slot, ref<str> target);
    void ResolveMaterialTextureSources(SceneMaterial& material);
    SceneMaterialShaderVariantMutation
         SetMaterialShaderVariant(SceneMaterial& material, SceneShaderVariantMutation mutation);
    void MarkLayerStaticElidable(WallpaperLayerId id);
    void MarkLayerVisibilityElidable(WallpaperLayerId id);
    bool IsLayerElidable(WallpaperLayerId id) const {
        return m_elidable_layer_ids.contains(id.value);
    }
    bool IsLayerStaticElidable(WallpaperLayerId id) const {
        return m_static_elidable_layer_ids.contains(id.value);
    }
    bool IsLayerVisibilityElidable(WallpaperLayerId id) const {
        return m_visibility_elidable_layer_ids.contains(id.value);
    }
    void       RegisterLayerLinkSource(WallpaperLayerId id, SceneNode& node);
    void       RegisterLayerLinkSource(WallpaperLayerId id, SceneNode& node, array<i32, 2> extent);
    bool       ResizeLayerLinkSource(WallpaperLayerId id, array<i32, 2> extent);
    SceneNode* RegisteredLayerLinkSource(WallpaperLayerId id) const;
    Option<SceneNodeId>      RegisteredLayerLinkSourceId(WallpaperLayerId id) const;
    Option<WallpaperLayerId> ResolveLayerLinkSource(const SceneNode& node) const;
    void                     RegisterRenderGroup(WallpaperLayerId id, String camera) {
        (void)m_render_group_cameras.insert(id.value, rstd::move(camera));
    }
    Option<ref<str>> RenderGroupCamera(WallpaperLayerId id) const {
        auto camera = m_render_group_cameras.get(id.value);
        if (camera.is_none()) return None();
        return Some((**camera).as_str());
    }
    bool                             SetNodeVisible(SceneNode& node, bool visible);
    bool                             ResizeRenderTarget(ref<str> name, i32 width, i32 height);
    Vec<SceneMeshDirtyEvent>         ConsumePreparedMeshDirtyEvents();
    Vec<SceneMaterialDirtyEvent>     ConsumePreparedMaterialDirtyEvents();
    Vec<SceneRenderTargetDirtyEvent> ConsumePreparedRenderTargetDirtyEvents();
    void                             ClearUserPropertyDiagnostics(ref<str> key);
    void AddUserPropertyDiagnostic(SceneUserPropertyDiagnostic diagnostic);
    slice<SceneUserPropertyDiagnostic> UserPropertyDiagnostics() const {
        return m_user_property_diagnostics.as_slice();
    }

    void                      RebuildResourceIndex();
    bool                      RefreshResourceIndex();
    SceneResourceIndex&       ResourceIndex() { return m_resource_index; }
    const SceneResourceIndex& ResourceIndex() const { return m_resource_index; }
    u32                       ResourceGeneration() const { return m_resource_generation; }

    String NodeResourceKey(SceneNodeId node, ref<str> role) const;
    String EffectResourceKey(SceneEffectId effect, ref<str> local_name) const;

private:
    struct ImageEffectRecord {
        SceneNodeId           owner;
        SceneNodeLayer*       layer { nullptr };
        Arc<SceneImageEffect> effect;
    };

    SceneUniformRegistry          m_uniforms;
    SceneTextureAnimationRegistry m_texture_animations;
    SceneRuntime                  m_runtime;
    String                        m_scene_id { "unknown_id"_Str };
    SceneMesh                     m_default_effect_mesh;
    array<i32, 2>                 m_ortho { i32(1920), i32(1080) };
    f32                           m_viewport_scale { 1.0f };
    array<float, 2>               m_pointer_position { 0.5f, 0.5f };
    bool                          m_pointer_in_window { false };
    array<float, 3>               m_clear_color { 1.0f, 1.0f, 1.0f };
    String                        m_clear_color_user_key;
    Box<SceneNode>                m_scene_graph;
    Arc<AudioResponseDemand>      m_audio_response_demand { Arc<AudioResponseDemand>::make() };
    Arc<SceneAudioAverage>        m_audio_average { Arc<SceneAudioAverage>::make() };
    Vec<Box<SceneLight>>          m_lights;
    Vec<Box<ScenePostProcess>>    m_post_processes;
    Vec<SceneShadowDefinition>    m_shadow_definitions;
    UserBindingIndex<ref<str>>    m_text_user_index;
    UserBindingIndex<ref<Json>>   m_user_property_index;
    struct TransformUpdater {
        SceneNodeId                owner;
        Box<dyn<FnMut<void(f64)>>> callback;
    };
    Vec<TransformUpdater>                                        m_transform_updaters;
    MaterialBindingIndex<ShaderUserBinding>                      m_shader_user_index;
    MaterialBindingIndex<ShaderComboUserBinding>                 m_shader_combo_user_index;
    MaterialBindingIndex<MaterialTextureUserBinding>             m_material_texture_user_index;
    MaterialBindingIndex<ImagePropertyBinding>                   m_image_color_user_index;
    MaterialBindingIndex<ImagePropertyBinding>                   m_image_alpha_user_index;
    MaterialBindingIndex<Arc<dyn<SceneParticleOverrideControl>>> m_particle_override_user_index;
    MaterialBindingIndex<Arc<dyn<SceneSoundControl>>>            m_sound_volume_user_index;
    Option<Arc<dyn<IImageParser>>>                               m_image_parser;
    Vec<Box<dyn<Any>>>                                           m_extensions;
    HashMap<String, Arc<Image>>                                  m_runtime_images;
    HashMap<String, SceneTexture>                                m_textures;
    Arc<rstd::sync::Mutex<SceneImageSource::ParsedImages>>       m_parsed_images {
        Arc<rstd::sync::Mutex<SceneImageSource::ParsedImages>>::make(
            SceneImageSource::ParsedImages {})
    };
    HashMap<String, u64>                     m_texture_content_revisions;
    HashMap<String, Arc<VideoPlaybackState>> m_video_controls;
    Vec<String>                              m_texture_names;
    HashMap<String, SceneRenderTarget>       m_render_targets;
    Vec<String>                              m_render_target_names;
    HashMap<String, SceneNodeId>             m_render_target_owners;
    HashMap<rstd::uint64_t, Vec<String>>     m_node_render_targets;
    Arc<SceneCameraRegistry>                 m_camera_registry { Arc<SceneCameraRegistry>::make() };
    HashMap<String, SceneNodeId>             m_camera_owners;
    HashMap<rstd::uint64_t, Vec<String>>     m_node_cameras;
    Vec<Arc<SceneCameraPath>>                m_camera_paths;
    HashSet<String>                          m_active_camera_paths;
    MaterialBindingIndex<Arc<SceneCameraPath>> m_camera_path_user_index;

    void        RebuildElidableLayerIds();
    void        WriteRenderTarget(String name, SceneRenderTarget target);
    usize       RemoveNodeRenderTargetsImpl(slice<SceneNodeId> owners, bool rebuild);
    Vec<String> RemoveNodeCamerasImpl(slice<SceneNodeId> owners, bool rebuild);

    struct LinkedCamera {
        String                  name;
        SceneCameraLinkMode     mode;
        Option<Eigen::Matrix4d> reference_frame;
    };

    u32                                          m_resource_generation { 0 };
    u32                                          m_next_node_index { 0 };
    u32                                          m_next_effect_index { 0 };
    HashMap<rstd::uint64_t, ImageEffectRecord>   m_image_effects;
    HashMap<rstd::uint64_t, Vec<SceneEffectId>>  m_node_image_effects;
    HashMap<i32, SceneNodeId>                    m_wallpaper_node_ids;
    SceneResourceIndex                           m_resource_index;
    Arc<SceneDrawIndexState>                     m_draw_index { Arc<SceneDrawIndexState>::make() };
    bool                                         m_named_resources_dirty { true };
    bool                                         m_texture_animations_dirty { true };
    bool                                         m_render_graph_dirty { false };
    bool                                         m_planar_reflection_enabled { false };
    bool                                         m_transparent_sorting { false };
    bool                                         m_shares_refraction_copies { false };
    HashMap<i32, String>                         m_render_group_cameras;
    HashMap<String, Vec<LinkedCamera>>           m_linked_cameras;
    HashMap<i32, SceneNodeId>                    m_layer_link_source_ids;
    HashMap<i32, SceneNode*>                     m_layer_link_source_nodes;
    HashMap<i32, array<i32, 2>>                  m_layer_link_source_extents;
    HashMap<rstd::uint64_t, WallpaperLayerId>    m_node_link_sources;
    Vec<SceneUserPropertyDiagnostic>             m_user_property_diagnostics;
    HashMap<String, SceneRenderTargetDirtyEvent> m_render_target_dirty_events;
    Vec<SceneAnimationEventDispatch>             m_animation_events;
    Vec<Arc<SceneNode>>                          m_pending_layer_deletions;
    Vec<Arc<SceneNode>>                          m_retired_layer_nodes;
    HashMap<rstd::uint64_t, Vec<Arc<SceneNode>>> m_layer_companions;
    Option<Box<dyn<FnMut<void(SceneNode&)>>>>    m_layer_removal_observer;

    // User-hidden layers and static identity layers share the same graph-elision
    // result while retaining their independent reasons.
    HashSet<i32>            m_elidable_layer_ids;
    HashSet<i32>            m_render_graph_elidable_layer_ids;
    HashSet<i32>            m_static_elidable_layer_ids;
    HashSet<i32>            m_visibility_elidable_layer_ids;
    HashSet<rstd::uint64_t> m_hidden_scene_node_ids;
    HashSet<rstd::uint64_t> m_render_graph_hidden_scene_node_ids;
};

} // namespace owe

export namespace rstd
{

template<>
struct Impl<fmt::Display, owe::ImageParseError> : ImplBase<owe::ImageParseError> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        return formatter.write_fmt(fmt::Arguments::make("{}", this->self().message));
    }
};

template<>
struct Impl<fmt::Debug, owe::ImageParseError> : ImplBase<owe::ImageParseError> {
    auto fmt(fmt::Formatter& formatter) const -> bool {
        return formatter.write_fmt(fmt::Arguments::make("ImageParseError(kind={}, message={})",
                                                        static_cast<int>(this->self().kind),
                                                        this->self().message));
    }
};

template<>
struct Impl<error::Error, owe::ImageParseError>
    : DefaultInImpl<error::Error, owe::ImageParseError> {};

} // namespace rstd

static_assert(rstd::Impled<owe::ImageParseError, rstd::error::Error>);
