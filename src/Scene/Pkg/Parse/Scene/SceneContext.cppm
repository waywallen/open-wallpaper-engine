export module wescene.pkg.parse:scene_context;
import wescene.texture_memory;
import eigen;

import rstd;
import wavsen.audio;
import wescene.fs;
import wescene.json;
import wescene.load_bench;
import wescene.scene;
import wescene.model_data;
import wescene.script;
import wescene.text;
import wescene.pkg.scene_obj;
import :scene_stages;

import wescene.pkg.puppet;
import :particle_runtime;
import :shader_parser;
import :uniform_source;
import :sound_parser;

using namespace rstd::prelude;
using rstd::collections::HashMap;
using rstd::collections::HashSet;
using rstd::sync::Arc;

export namespace owe
{

using SceneObjectVar = wpscene::SceneObject;

auto ResolveLightType(ref<str> name) -> SceneLightType;
using EffectRenderTargets = HashMap<String, String>;

struct SceneLayerBuildContext;
struct SceneParseContext;

struct SceneSyntheticObjectIds {
    HashSet<i32> reserved;
    i32          next { -1 };

    auto Allocate() -> i32;
};

struct PuppetLayerRegistry {
    HashMap<SceneNode*, SceneRef<PuppetLayer>> by_node;
    HashMap<SceneNode*, SceneRef<PuppetLayer>> fallback_by_node;
    bool                                       has_translation_physics { false };
};

struct SceneShaderEnvironment {
    bool                        fog_distance { false };
    bool                        fog_height { false };
    Option<SceneShadowSettings> shadow_mapping;
    bool                        point_shadows { false };
    SceneLightingUniformConfig  lighting;
    String                      spot_cookie_texture;
};

struct GeometryShaderLimits {
    u32 max_output_vertices { 256 };
    u32 max_total_output_components { 1024 };
};

enum class GeometryStageRequirement
{
    None,
    Required,
    IfAvailable,
    Disabled,
};

struct MaterialBuildError {
    String message;
};

struct MaterialBuild {
    SceneMaterial material;
    ShaderInfo    shader_info;
    bool          has_geometry_stage { false };
};

auto BuildMaterial(fs::VFS&, ShaderCache&, const SceneShaderEnvironment&, const wpscene::Material&,
                   Scene&, ShaderInfo = {},
                   GeometryStageRequirement   = GeometryStageRequirement::None,
                   SceneLoadBenchRecorderView = {}) -> Result<MaterialBuild, MaterialBuildError>;
auto ApplyLayerColorBlend(wpscene::Material&, i32 color_blend_mode) -> Option<BlendMode>;
auto NeutralColorUniforms(ShaderValueMap) -> ShaderValueMap;
void ParseSpecTexName(String&, const wpscene::Material&, const ShaderInfo&, Scene&);
auto IsLegacyAtmosphereShadowValue(const wpscene::Material&, ref<str>) -> bool;
void RegisterMaterialBindings(Scene&, const SceneRef<SceneMaterial>&, const wpscene::Material&,
                              const ShaderInfo&,
                              Option<ref<wpscene::Material>>        user_texture_fallback = None(),
                              SceneNodeId                           owner                 = {},
                              Option<SceneRef<SceneNode>>           solid_color_node      = None(),
                              Option<Scene::MaterialTextureCoverUv> cover_uv              = None());
void RegisterLayerPreviousBindings(Scene&, SceneMaterial&, const wpscene::Material&, SceneNodeId,
                                   ref<str> composite_target);
void ApplyTextureBinds(wpscene::Material&, slice<wpscene::MaterialPassBindItem>,
                       const EffectRenderTargets&);
auto RegisterEffectRenderTarget(SceneLayerBuildContext&, SceneNodeId, SceneEffectId,
                                const wpscene::EffectFbo&, SceneRenderTarget) -> String;
void LoadConstvalue(SceneLayerBuildContext&, SceneMaterial&, const wpscene::Material&,
                    const ShaderInfo&, SceneShaderValueAnimationMap* = nullptr);
void LoadEffectConstvalue(SceneLayerBuildContext&, SceneMaterial&, const wpscene::Material&,
                          const ShaderInfo&, SceneShaderValueAnimationMap* = nullptr);

using DirectDrawQuad = array<array<float, 2>, 4>;
auto CardTexCoords(array<float, 2> extent = { 1.0f, 1.0f }, array<float, 2> origin = {})
    -> array<float, 8>;
void GenCardMesh(SceneMesh&, array<float, 2>, const array<float, 8>& = CardTexCoords(),
                 const Eigen::Vector3f& = Eigen::Vector3f::Zero());
auto ReadDirectDrawQuad(const wpscene::Material&) -> Option<DirectDrawQuad>;
void GenDirectDrawQuadMesh(SceneMesh&, float, const DirectDrawQuad&);
void SetParticleMesh(SceneMesh&, u32, bool, bool geometry_shader);
void SetRopeParticleMesh(SceneMesh&, const wpscene::Particle&, u32, bool, bool,
                         bool geometry_shader);

struct SceneUniformConfigDraft {
    SceneRef<SceneNode>    node;
    UniformNodeConfigDraft config;
};

struct ParticleTrailUniformConfigDraft {
    SceneRef<SceneNode>                 node;
    SceneRef<ParticleTrailUniformState> uniform_state;
};

struct VolumetricUniformConfigDraft {
    SceneRef<SceneNode> node;
    SceneRef<SceneNode> light_node;
    VolumetricDrawKind  kind;
};

struct SceneLayerNodeDraft {
    u32                                            parent_id { 0 };
    Option<SceneRef<SceneNode>>                    node;
    Option<Arc<Puppet>>                            puppet;
    String                                         attachment;
    Option<SceneRef<PuppetLayer>>                  puppet_layer;
    Option<Box<dyn<FnMut<void(Eigen::Vector3f)>>>> apply_attachment_offset;
    Vec<SceneRef<SceneNode>>                       ordered_before_nodes;
};

struct TextUniformConfigDraft {
    SceneRef<SceneNode>                               node;
    Option<SceneRef<text::TextEffectProjectionState>> effect_projection;
};

struct SceneLayerBuildResult {
    HashMap<i32, SceneLayerNodeDraft>    node_id_map;
    Vec<i32>                             node_id_order;
    Vec<SceneUniformConfigDraft>         uniform_configs;
    Vec<TextUniformConfigDraft>          text_uniform_configs;
    Vec<ParticleTrailUniformConfigDraft> particle_trail_uniform_configs;
    Vec<VolumetricUniformConfigDraft>    volumetric_uniform_configs;
};

struct SceneLayerResources {
    explicit SceneLayerResources(Arc<AudioResponseDemand> demand)
        : audio_response_demand(rstd::move(demand)),
          uniform_state(SceneRef<UniformSceneState>::make(audio_response_demand.clone())) {}

    i32                               ortho_w { 0 };
    i32                               ortho_h { 0 };
    bool                              orthographic_scene { false };
    wpscene::SceneVersion             pkg_version { wpscene::kSceneVersionUnknown };
    Option<SceneRef<ParticleRuntime>> particle_runtime;
    Option<SceneSoundMountCallback>   sound_mount;
    Option<SceneSoundUnmountCallback> sound_unmount;
    SceneRef<ShaderCache>             shader_cache { SceneRef<ShaderCache>::make() };
    ShaderValueMap                    global_base_uniforms;
    SceneShaderEnvironment            shader_environment;
    SceneRef<ShadowAtlasLayout>       shadow_layout { SceneRef<ShadowAtlasLayout>::make() };
    GeometryShaderLimits              geometry_shader_limits;
    bool                              geometry_shader_supported { true };
    Arc<AudioResponseDemand>          audio_response_demand;
    SceneRef<UniformSceneState>       uniform_state;
    SceneRef<PuppetLayerRegistry>     puppet_layers { SceneRef<PuppetLayerRegistry>::make() };
    HashMap<i32, u32>                 object_parent_ids;
    HashSet<i32>                      solid_layer_ids;
    HashMap<i32, String>              system_media_image_fallbacks;
    HashSet<i32>                      linked_source_ids;
    HashSet<i32>                      hidden_link_source_ids;
    bool                              scene_has_scripts { false };
    bool                              scene_layer_text_writes { false };
    HashSet<String>                   shared_effect_targets;
};

struct SceneLayerBuildContext {
    SceneLayerBuildContext(Scene& owner, fs::VFS& filesystem,
                           SceneRef<SceneLayerResources> resources)
        : scene(rstd::addressof(owner)),
          layer_resources(rstd::move(resources)),
          vfs(rstd::addressof(filesystem)) {}

    SceneLoadBenchRecorderView           load_bench;
    Scene*                               scene;
    SceneRef<SceneLayerResources>        layer_resources;
    fs::VFS*                             vfs { nullptr };
    Option<ref<rstd::json::Map>>         user_properties;
    Option<rstd::path::PathBuf>          script_storage_path;
    HashMap<String, vectext::FontSource> font_sources;

    Option<SceneRef<SceneNode>> effect_camera_node;
    Option<SceneRef<SceneNode>> global_camera_node;
    Option<SceneRef<SceneNode>> global_perspective_camera_node;

    Option<Box<owe::script::ScriptScene>> script_scene;
    using ImageAlignmentSetter = Arc<dyn<Fn<void(SceneNode*, ref<str>)>>>;
    struct ImageAlignmentBinding {
        SceneNode*           node { nullptr };
        String               alignment;
        ImageAlignmentSetter setter;
    };
    Vec<ImageAlignmentBinding> image_alignment_bindings;
    SceneLayerBuildResult      layer_build;
    SceneAnimationBindingScope animation_bindings;

    HashMap<i32, rstd::uint64_t> script_initialization_orders;
    HashSet<i32>                 parallax_depth_user_binding_ids;
    HashSet<i32>                 ride_parent_parallax_ids;

    Vec<owe::script::FieldScript*>    registered_asset_scripts;
    script::FieldScriptInitialization script_initialization {
        script::FieldScriptInitialization::Automatic
    };
    Vec<owe::script::FieldScript*> deferred_scripts;
    Vec<ScenePreparedSound>        pending_sounds;
    bool                           runtime_created { false };
    bool                           track_created_nodes { false };
    Vec<SceneRef<SceneNode>>       created_nodes;

    void TrackCreatedNode(const SceneRef<SceneNode>& node) {
        if (! track_created_nodes) return;
        for (const auto& tracked : created_nodes)
            if (tracked.as_ptr() == node.as_ptr()) return;
        created_nodes.push(node.clone());
    }

    bool IsLinkedSource(i32 id) const {
        return layer_resources->linked_source_ids.contains(i32(id));
    }
};

struct SceneParseContext : SceneLayerBuildContext {
    SceneParseContext(Scene& owner, fs::VFS& filesystem)
        : SceneLayerBuildContext(owner, filesystem,
                                 SceneRef<SceneLayerResources>::make(owner.AudioDemandHandle())) {}

    HashMap<i32, Json>                       initial_layer_configs;
    Option<ref<rstd::json::Map>>             general_settings;
    SceneSyntheticObjectIds                  synthetic_object_ids;
    HashMap<String, wpscene::ParticleObject> dynamic_particle_prototypes;
    wavsen::audio::SoundManager*             sound_manager { nullptr };

    auto NextSyntheticObjectId() -> i32;
};

void SetUniformConfig(SceneLayerBuildContext&, const SceneRef<SceneNode>&, UniformNodeConfigDraft);
void ApplyParallaxUniformConfig(SceneLayerBuildContext&, const SceneRef<SceneNode>&,
                                const wpscene::ParallaxDepthBinding& parallax, i32 object_id,
                                bool propagate_to_children = true);
void RegisterNodeRef(SceneLayerBuildContext&, i32, SceneLayerNodeDraft);

bool SceneWritesLayerText(slice<SceneObjectVar>);
bool SceneHasScripts(slice<SceneObjectVar>);
auto LoadJsonFile(fs::VFS&, ref<str>) -> Option<Json>;
bool ResolveVisibleUserBinding(bool&, const wpscene::VisibleUserBinding&,
                               Option<ref<rstd::json::Map>>);
bool AppendLayerCompositePassthroughEffect(fs::VFS&, wpscene::ImageObject&);
auto MakePuppetLayer(Arc<Puppet>, slice<wpscene::PuppetAnimationLayer>) -> SceneRef<PuppetLayer>;
void WirePuppetAnimationScripts(SceneLayerBuildContext&, SceneNode*, SceneRef<PuppetLayer>,
                                slice<wpscene::PuppetAnimationLayer>);
void RegisterPuppetLayer(SceneLayerBuildContext&, SceneNode*, SceneRef<PuppetLayer>);
void MarkHiddenLinkSource(SceneLayerBuildContext&, i32);
auto ToSceneUserVisibilityBinding(const wpscene::VisibleUserBinding&) -> SceneUserVisibilityBinding;
auto Texture0UvScale(const Scene& scene, const SceneMaterial& material, bool nopadding = false)
    -> array<float, 2>;
auto ParticleTextureRatio(const SceneMaterial&) -> float;
void RegisterImageAlignmentBinding(SceneLayerBuildContext&, SceneNode*, ref<str>,
                                   SceneLayerBuildContext::ImageAlignmentSetter);
auto EnsureScriptScene(SceneLayerBuildContext&) -> script::ScriptScene&;
void SetScriptInitializationOrder(SceneLayerBuildContext&, script::FieldScript&, const SceneNode*);
void TrackFieldScript(SceneLayerBuildContext&, script::FieldScript*);
auto ScriptValueAsFloat(const script::ScriptValue&) -> Option<float>;
void WireLightParameterBindings(SceneLayerBuildContext&, const SceneRef<SceneNode>&, SceneLight&,
                                const wpscene::FieldBindings&);
auto ScriptValueAsVec2(const script::ScriptValue&) -> Option<array<float, 2>>;
auto ScriptValueAsVec3(const script::ScriptValue&, const Eigen::Vector3f&)
    -> Option<Eigen::Vector3f>;
void WireFieldScripts(SceneLayerBuildContext&, const SceneRef<SceneNode>&,
                      const wpscene::FieldBindings&,
                      Option<Arc<dyn<Fn<void(const script::ScriptValue&)>>>> = {},
                      Option<Arc<dyn<Fn<void(const script::ScriptValue&)>>>> = {});
void WireImageEffectVisibilityScript(SceneLayerBuildContext&, SceneNode*,
                                     const wpscene::ImageEffect&, SceneEffectId);
void WireGeneralFieldScripts(SceneLayerBuildContext&, const wpscene::FieldBindings&);
void WireCameraFieldScripts(SceneLayerBuildContext&, const SceneRef<SceneNode>&,
                            const SceneRef<SceneCameraPath>&, const wpscene::FieldBindings&);
void WireMaterialShaderValueScripts(SceneLayerBuildContext&, const SceneRef<SceneNode>&,
                                    const SceneRef<SceneMaterial>&, const wpscene::Material&,
                                    const ShaderInfo&);
auto ScriptValueAsShaderValue(const script::ScriptValue&) -> Option<ShaderValue>;
auto UsesUnitFinalQuad(const wpscene::Material&) -> bool;
auto HasSolidCompositeContext(const SceneLayerBuildContext&, const wpscene::ImageObject&) -> bool;
auto CanCompositeFinalEffectMaterial(ref<str>, const ShaderInfo&, bool) -> bool;
auto AlignmentOffset(ref<str>, Eigen::Vector2f) -> Eigen::Vector3f;
void ApplyUserTextureBindings(SceneLayerBuildContext&, wpscene::Material&);
void IndexSystemMediaImageFallbacks(SceneLayerBuildContext&, slice<SceneObjectVar>);

struct ParticleObjectParseServices {
    Scene*                        scene { nullptr };
    fs::VFS*                      vfs { nullptr };
    SceneRef<ShaderCache>         shader_cache;
    const SceneShaderEnvironment& shader_environment;
    GeometryShaderLimits          geometry_shader_limits;
    bool                          geometry_shader_supported { true };
    ShaderValueMap                global_base_uniforms;
    SceneRef<ParticleRuntime>     particle_runtime;
    i32                           ortho_w { 0 };
    i32                           ortho_h { 0 };
    SceneLayerBuildContext&       construction_context;
    bool                          wire_scripts { true };
};

struct ParticleObjectParseOutput {
    Option<SceneRef<SceneNode>>          root;
    Vec<SceneUniformConfigDraft>         uniform_configs;
    Vec<ParticleTrailUniformConfigDraft> trail_uniform_configs;
};

auto BuildParticleObject(ParticleObjectParseServices&, wpscene::ParticleObject&)
    -> ParticleObjectParseOutput;
bool RegisterUniformNodeSources(Scene&, const SceneRef<UniformSceneState>&,
                                const SceneRef<UniformCameraResolver>&, const SceneRef<SceneNode>&,
                                const UniformNodeConfigDraft&);
bool RegisterParticleTrailUniformSource(Scene&, const SceneRef<SceneNode>&,
                                        const SceneRef<ParticleTrailUniformState>&);
void RegisterLayerUniformSources(Scene&, const SceneRef<UniformSceneState>&,
                                 const SceneRef<UniformCameraResolver>&,
                                 const SceneLayerBuildResult&, SceneRef<ShadowAtlasLayout>);
void InstallRuntimeLayerFactory(SceneParseContext&, const SceneRef<UniformCameraResolver>&);
auto WorkshopAssetPath(const script::LayerAssetReference&) -> Option<String>;
auto ResolveTextureSize(Scene&, ref<str>) -> Option<array<float, 2>>;
auto InstantiateRegisteredAsset(SceneParseContext&, SceneNode*, const script::LayerAssetReference&)
    -> Option<SceneRef<SceneNode>>;
auto InstantiateLayerConfiguration(SceneParseContext&, SceneNode*, const Json&)
    -> Option<SceneRef<SceneNode>>;
auto InstantiateModelConfiguration(SceneParseContext&, SceneNode*, const Json&,
                                   const SceneRef<SceneModelData>&) -> Option<SceneRef<SceneNode>>;
void ResolveRegisteredAssets(SceneParseContext&);
void ParseImageObj(SceneLayerBuildContext&, wpscene::ImageObject&);
void ParseShapeObj(SceneLayerBuildContext&, wpscene::ShapeObject&);
void ParseParticleObj(SceneParseContext&, wpscene::ParticleObject&);
void ParseSoundObj(SceneParseContext&, wpscene::SoundObject&, wavsen::audio::SoundManager&);
bool ParseSoundObj(SceneLayerBuildContext&, wpscene::SoundObject&);
void ParseModelObj(SceneParseContext&, wpscene::ModelObject&);
void ParseModelObj(SceneLayerBuildContext&, wpscene::ModelObject&);
bool RegisterRuntimePuppetUniformSources(Scene&, SceneLayerResources&, slice<SceneRef<SceneNode>>);
void ParseTextObj(SceneLayerBuildContext&, wpscene::TextObject&);

struct ExpandedSceneObjects {
    Vec<SceneObjectVar> objects;
    HashSet<i32>        linked_source_ids;
    HashSet<i32>        hidden_link_source_ids;
};

auto ExpandSceneObjects(ref<wpscene::SceneDocument>, mut_ref<fs::VFS>, Option<ref<rstd::json::Map>>)
    -> ExpandedSceneObjects;

void PrepareAnimationBindings(SceneLayerBuildContext&, const wpscene::FieldBindings&);
void PrepareAnimationBindings(SceneLayerBuildContext&, const wpscene::ContainerObject&);
void PrepareAnimationBindings(SceneLayerBuildContext&, const wpscene::ImageObject&);
void PrepareAnimationBindings(SceneLayerBuildContext&, const wpscene::ShapeObject&);
void PrepareAnimationBindings(SceneLayerBuildContext&, const wpscene::ParticleObject&);
void PrepareAnimationBindings(SceneLayerBuildContext&, const wpscene::SoundObject&);
void PrepareAnimationBindings(SceneLayerBuildContext&, const wpscene::LightObject&);
void PrepareAnimationBindings(SceneLayerBuildContext&, const wpscene::TextObject&);
void PrepareAnimationBindings(SceneLayerBuildContext&, const wpscene::ModelObject&);
void PrepareAnimationBindings(SceneLayerBuildContext&, const wpscene::CameraObject&);
auto ResolveAnimationTrack(const SceneLayerBuildContext&, const wpscene::FieldBindingSpec&)
    -> SceneAnimationTrack;
void AssignNodeFieldAnimations(SceneLayerBuildContext&, SceneNode&, const wpscene::FieldBindings&);
void AssignCameraFieldAnimations(SceneLayerBuildContext&, SceneNode&, SceneCameraPath&,
                                 const wpscene::FieldBindings&);
void LoadCameraObjectPath(SceneLayerBuildContext&, const wpscene::CameraObject&, SceneCameraPath&);
auto ToSceneAnimationCurve(const wpscene::AnimCurve&) -> SceneAnimationCurve;
auto ToSceneAnimationTrack(const wpscene::AnimCurve&) -> SceneAnimationTrack;
void LoadRootCameraPaths(SceneLayerBuildContext&, const wpscene::SceneMetadata&);

struct ProcessOpts {
    enum Kind : unsigned
    {
        Image    = 1u << 0,
        Particle = 1u << 1,
        Sound    = 1u << 2,
        Light    = 1u << 3,
        Text     = 1u << 4,
        Model    = 1u << 5,
        All      = 0x3Fu,
    };
    unsigned kinds { All };
};

SceneParseContext
BuildContext(Scene&, fs::VFS&, ref<str> scene_id, const wpscene::SceneMetadata&,
             array<i32, 2> ortho_extent, Option<ref<rstd::json::Map>> user_properties = None(),
             Option<rstd::path::PathBuf> shader_cache_dir    = None(),
             Option<rstd::path::PathBuf> script_storage_path = None(),
             GeometryShaderLimits        geometry_limits     = {},
             SceneRef<ShadowAtlasLayout> shadow_layout       = SceneRef<ShadowAtlasLayout>::make(),
             bool geometry_shader_supported = true, Option<ImageReadyCallback> image_ready = None(),
             TextureMemoryOptions texture_memory = {});

void IndexSceneDocument(SceneParseContext&, ref<wpscene::SceneDocument>, slice<SceneObjectVar>);
void ProcessContainers(SceneParseContext&, mut_ref<SceneObjectVar[]>);

void ProcessObjects(SceneParseContext&, mut_ref<SceneObjectVar[]>, wavsen::audio::SoundManager* sm,
                    ProcessOpts opts = {}, SceneLoadBenchRecorderView load_bench = {});

void FinalizeScene(SceneParseContext&);
void BuildBloomPostProcess(SceneParseContext&, fs::VFS&, const wpscene::SceneGeneral&);
void BuildVolumetricPostProcess(SceneParseContext&, fs::VFS&);

} // namespace owe
