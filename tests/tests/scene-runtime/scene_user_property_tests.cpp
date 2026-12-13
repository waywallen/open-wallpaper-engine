#include <rstd/test/gtest.hpp>

import rstd;
import rstd.cppstd;
import rstd.json;
import wavsen.audio;
import wescene.json;
import owe.user_property;
import wescene.scene;
import wescene.fs;
import wescene.pkg.parse;
import wescene.types;
import wescene.scene_loader;
import wescene.scene_user_property;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;

namespace
{

struct FakeParticleOverrideControl {
    float* observed;

    void Apply(slice<float> values) {
        if (! values.is_empty()) *observed = values[usize()];
    }
};

} // namespace

TEST(SceneUserProperty, CanonicalizesHostSchemeColor) {
    EXPECT_EQ(owe::CanonicalSceneUserPropertyKey("waywallen.scheme_color"_str), "schemecolor"_str);
    EXPECT_EQ(owe::CanonicalSceneUserPropertyKey("custom"_str), "custom"_str);
}

TEST(SceneUserProperty, StoresCurrentDescriptorBeforeNotifyingBindings) {
    owe::Scene scene;
    bool       observed = false;
    scene.RegisterUserPropertyBinding(
        String::make("brightness"_str),
        Box<dyn<FnMut<void(ref<owe::Json>)>>>::make([&](ref<owe::Json>) {
            auto state = scene.Extension<owe::SceneUserPropertyState>();
            if (state.is_none()) return;
            auto stored = (**state).Values()->get("brightness"_str);
            if (stored.is_none()) return;
            auto value = (**stored).get("value"_str);
            observed   = value.is_some() && (*value)->as_f64().unwrap_or(f64()) == f64(0.75);
        }));

    auto property = rstd::json::from_str(R"({"type":"slider","value":0.75})"_str).unwrap();
    owe::SceneUserPropertyApplier::Apply(scene, "brightness"_str, property);
    EXPECT_TRUE(observed);

    auto state = scene.Extension<owe::SceneUserPropertyState>();
    ASSERT_TRUE(state.is_some());
    auto stored = (**state).Values()->get("brightness"_str);
    ASSERT_TRUE(stored.is_some());
    observed = false;
    owe::SceneUserPropertyApplier::Apply(scene, "brightness"_str, **stored);
    EXPECT_TRUE(observed);
}

TEST(SceneUserProperty, ResolvesClampedColorDescriptor) {
    auto property = rstd::json::from_str(R"({"type":"color","value":"-0.2 0.4 1.4"})"_str).unwrap();
    auto color    = owe::ResolveSceneUserPropertyColor(property);

    ASSERT_TRUE(color.is_some());
    EXPECT_FLOAT_EQ((*color)[usize()], 0.0f);
    EXPECT_FLOAT_EQ((*color)[usize(1)], 0.4f);
    EXPECT_FLOAT_EQ((*color)[usize(2)], 1.0f);
}

TEST(SceneUserProperty, ColorClampPreservesNegativeZero) {
    auto property =
        rstd::json::from_str(R"({"type":"color","value":"-0.0 -1.0 2.0"})"_str).unwrap();
    auto color = owe::ResolveSceneUserPropertyColor(property);
    ASSERT_TRUE(color.is_some());
    EXPECT_EQ(f32((*color)[usize()]).to_bits(), f32(-0.0f).to_bits());
    EXPECT_EQ((*color)[usize(1)], 0.0f);
    EXPECT_EQ((*color)[usize(2)], 1.0f);
}

TEST(SceneUserProperty, ResolvesResetWireValueFromExistingDescriptor) {
    auto schema = rstd::json::from_str(R"({"type":"color","value":"0.2 0.4 0.6"})"_str).unwrap();
    auto overridden =
        owe::MergeUserPropertyDescriptor(schema, owe::MakeUserPropertyWirePatch("0.8 0.7 0.6"_str));
    auto reset = owe::MergeUserPropertyDescriptor(
        overridden, owe::MakeUserPropertyWirePatch("0.2 0.4 0.6"_str));
    auto color = owe::ResolveSceneUserPropertyColor(reset);

    ASSERT_TRUE(color.is_some());
    EXPECT_FLOAT_EQ((*color)[usize()], 0.2f);
    EXPECT_FLOAT_EQ((*color)[usize(1)], 0.4f);
    EXPECT_FLOAT_EQ((*color)[usize(2)], 0.6f);
}

TEST(SceneUserProperty, InitialBindingsMatchRuntimeBindings) {
    owe::Scene single;
    owe::Scene batch;
    single.SetClearColorUserKey(String::make("schemecolor"_str));
    batch.SetClearColorUserKey(String::make("schemecolor"_str));

    auto property = rstd::json::from_str(R"({"type":"color","value":"0.2 0.4 0.6"})"_str).unwrap();
    auto properties =
        rstd::json::from_str(
            R"({"waywallen.scheme_color":{"type":"color","value":"0.2 0.4 0.6"}})"_str)
            .unwrap();
    auto values = properties.as_object();
    ASSERT_TRUE(values.is_some());

    auto single_mutation =
        owe::SceneUserPropertyApplier::Apply(single, "waywallen.scheme_color"_str, property);
    auto batch_mutation = owe::SceneUserPropertyApplier::ApplyInitialBindings(batch, **values);

    EXPECT_FALSE(single_mutation.graph_changed);
    EXPECT_FALSE(batch_mutation.graph_changed);
    ASSERT_TRUE(single_mutation.clear_color.is_some());
    ASSERT_TRUE(batch_mutation.clear_color.is_some());
    EXPECT_TRUE(single_mutation.texture_materials.is_empty());
    EXPECT_TRUE(batch_mutation.texture_materials.is_empty());
    auto single_color = single.ClearColor();
    auto batch_color  = batch.ClearColor();
    for (usize index {}; index < usize(3); ++index) {
        EXPECT_FLOAT_EQ(single_color[index], batch_color[index]);
    }
    EXPECT_FLOAT_EQ(batch_color[usize()], 0.2f);
    EXPECT_FLOAT_EQ(batch_color[usize(1)], 0.4f);
    EXPECT_FLOAT_EQ(batch_color[usize(2)], 0.6f);
}

TEST(SceneUserProperty, AppliesInitialAndRuntimeLightVisibility) {
    owe::Scene scene;
    auto       light = scene.RegisterLight(Box<owe::SceneLight>::make(owe::SceneLight::Desc {}));
    light->setVisibleUserKey("lighting"_Str);
    auto properties = owe::ParseJson(R"({"lighting":{"value":false}})"_str).unwrap();
    ASSERT_TRUE(light->runtimeVisible());
    owe::SceneUserPropertyApplier::ApplyInitialBindings(scene, **properties.as_object());
    EXPECT_FALSE(light->runtimeVisible());

    owe::SceneUserPropertyApplier::Apply(
        scene, "lighting"_str, owe::ParseJson(R"({"value":true})"_str).unwrap());
    EXPECT_TRUE(light->runtimeVisible());
}

TEST(SceneUserProperty, LoadsSavedValuesWithOneScriptSnapshotAndAppliesLiveChanges) {
    auto directory = rstd::fs::TempDir::make("owe-initial-user-properties"_str).unwrap();
    auto project   = rstd::path::PathBuf::from(directory.path());
    ASSERT_TRUE(rstd::fs::write(project.join("project.json"_str).as_path(), R"JSON({
        "general":{"properties":{
            "brightness":{"type":"slider","value":0.5},
            "background":{"type":"color","value":"0.2 0.4 0.6"}
        }}
    })JSON"_bytes)
                    .is_ok());
    ASSERT_TRUE(rstd::fs::write(project.join("scene.json"_str).as_path(), R"JSON({
        "camera":{},
        "general":{"clearcolor":{"value":"0 0 0","user":"background"}},
        "objects":[{"id":1,"name":"Property probe","visible":{
            "value":true,"script":"let initial, calls = 0, complete = false; export function init() { initial = engine.userProperties.brightness; } export function applyUserProperties(values) { if (calls === 0) complete = 'background' in values; thisLayer.origin = new Vec3(initial, ++calls, complete ? values.brightness : -1); }"
        }}]
    })JSON"_bytes)
                    .is_ok());
    auto                        saved = rstd::json::Map::make();
    wavsen::audio::SoundManager sound;
    saved.insert("brightness"_Str, owe::Json::String("0.75"_Str));
    auto result = owe::LoadScene(
        {
            .source_pkg_path = project.join("scene.pkg"_str),
            .assets_dir      = project.clone(),
            .user_properties = rstd::move(saved),
        },
        mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(result.is_ok());
    auto  loaded = rstd::move(result).unwrap();
    auto& scene  = *loaded.parsed.scene;
    auto* probe  = scene.RootMut()->FindByName("Property probe"_str);
    ASSERT_NE(probe, nullptr);
    EXPECT_FLOAT_EQ(probe->Translate().x(), 0.75f);
    EXPECT_FLOAT_EQ(probe->Translate().y(), 1.0f);
    EXPECT_FLOAT_EQ(probe->Translate().z(), 0.75f);
    ASSERT_TRUE(loaded.initial_mutation.clear_color.is_some());
    EXPECT_FLOAT_EQ(scene.ClearColor()[usize(1)], 0.4f);

    auto stored = loaded.user_properties.get("brightness"_str);
    ASSERT_TRUE(stored.is_some());
    auto changed =
        owe::MergeUserPropertyDescriptor(**stored, owe::MakeUserPropertyWirePatch("0.25"_str));
    owe::SceneUserPropertyApplier::Apply(scene, "brightness"_str, changed);
    EXPECT_FLOAT_EQ(probe->Translate().y(), 2.0f);
    EXPECT_FLOAT_EQ(probe->Translate().z(), 0.25f);

    auto reset =
        owe::MergeUserPropertyDescriptor(changed, owe::MakeUserPropertyWirePatch("0.5"_str));
    owe::SceneUserPropertyApplier::Apply(scene, "brightness"_str, reset);
    EXPECT_FLOAT_EQ(probe->Translate().y(), 3.0f);
    EXPECT_FLOAT_EQ(probe->Translate().z(), 0.5f);
}

TEST(SceneUserProperty, ScriptStorageIsReadyBeforeModuleEvaluationAndInitialization) {
    auto directory = rstd::fs::TempDir::make("owe-script-storage-load"_str).unwrap();
    auto project   = rstd::path::PathBuf::from(directory.path());
    ASSERT_TRUE(rstd::fs::write(project.join("scene.json"_str).as_path(), R"JSON({
        "camera":{},"general":{},"objects":[{"id":1,"name":"Storage probe","visible":{
            "value":true,"script":"const count = localStorage.get('count') ?? 0; export function init() { localStorage.set('count', count + 1); thisLayer.origin = new Vec3(count, localStorage.get('count'), 0); }"
        }}]
    })JSON"_bytes)
                    .is_ok());
    wavsen::audio::SoundManager sound;
    for (int load = 0; load < 2; ++load) {
        auto loaded = owe::LoadScene({ .source_pkg_path = project.join("scene.pkg"_str),
                                       .assets_dir      = project.clone(),
                                       .cache_dir       = project.join("cache"_str),
                                       .scene_id        = "storage-probe"_Str },
                                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
        ASSERT_TRUE(loaded.is_ok()) << rstd::cppstd::to_string(loaded.unwrap_err().message);
        auto* probe = loaded->parsed.scene->RootMut()->FindByName("Storage probe"_str);
        ASSERT_NE(probe, nullptr);
        EXPECT_FLOAT_EQ(probe->Translate().x(), float(load));
        EXPECT_FLOAT_EQ(probe->Translate().y(), float(load + 1));
        EXPECT_TRUE(
            rstd::fs::exists(project.join("cache/script_localstorage/storage-probe.json"_str))
                .unwrap());
    }
}

TEST(SceneUserProperty, AppliesRegisteredShaderUniformBinding) {
    owe::Scene scene;
    auto       material = Arc<owe::SceneMaterial>::make();
    scene.RegisterShaderUserBinding(
        String::make("brightness"_str), material.clone(), String::make("u_Brightness"_str));

    auto property = rstd::json::from_str(R"({"type":"slider","value":0.5})"_str).unwrap();
    owe::SceneUserPropertyApplier::Apply(scene, "brightness"_str, property);

    auto bindings = scene.ShaderUserBindings("brightness"_str);
    ASSERT_EQ(bindings.len(), usize(1));
    EXPECT_EQ(bindings[usize()].material.as_ptr().as_raw_ptr(), material.as_ptr().as_raw_ptr());
    EXPECT_EQ(bindings[usize()].uniform, "u_Brightness"_str);
    EXPECT_TRUE(material->customShader.constValues.contains_key("u_Brightness"_str));
}

TEST(SceneUserProperty, RemovesMaterialBindingsByOwnerAndKeepsSnapshotsAlive) {
    owe::Scene scene;
    auto       first     = Arc<owe::SceneNode>::make();
    auto       second    = Arc<owe::SceneNode>::make();
    auto       material  = Arc<owe::SceneMaterial>::make();
    auto       first_id  = scene.RegisterNode(*first);
    auto       second_id = scene.RegisterNode(*second);
    scene.RegisterShaderUserBinding("brightness"_Str, material.clone(), "u_First"_Str, first_id);
    scene.RegisterShaderUserBinding("brightness"_Str, material.clone(), "u_Second"_Str, second_id);
    scene.RegisterShaderUserBinding("brightness"_Str, material.clone(), "u_Global"_Str);
    scene.RegisterShaderComboUserBinding(
        "quality"_Str,
        owe::Scene::ShaderComboUserBinding {
            .material = material.clone(), .combo = "QUALITY"_Str, .fallback = "0"_Str },
        first_id);
    scene.RegisterMaterialTextureUserBinding(
        "texture"_Str,
        owe::Scene::MaterialTextureUserBinding {
            .material = material.clone(), .slot = u32(), .fallback = "fallback"_Str },
        first_id);
    rstd::array<Arc<owe::SceneMaterial>, 1> materials { material.clone() };
    scene.RegisterImageColorUserBinding("color"_Str, first, materials.as_slice());
    scene.RegisterImageAlphaUserBinding("alpha"_Str, first, materials.as_slice());
    auto snapshot = scene.ShaderUserBindings("brightness"_str);
    ASSERT_EQ(snapshot.len(), usize(3));
    EXPECT_EQ(scene.RemoveNodeMaterialBindings(first_id), usize(5));
    EXPECT_EQ(scene.RemoveNodeMaterialBindings(first_id), usize());
    auto remaining = scene.ShaderUserBindings("brightness"_str);
    ASSERT_EQ(remaining.len(), usize(2));
    EXPECT_EQ(remaining[usize()].uniform, "u_Second"_str);
    EXPECT_EQ(remaining[usize(1)].uniform, "u_Global"_str);
    EXPECT_TRUE(scene.ShaderComboUserBindings("quality"_str).is_empty());
    EXPECT_TRUE(scene.MaterialTextureUserBindings("texture"_str).is_empty());
    EXPECT_TRUE(scene.ImageColorUserBindings("color"_str).is_empty());
    EXPECT_TRUE(scene.ImageAlphaUserBindings("alpha"_str).is_empty());
    EXPECT_EQ(snapshot[usize()].uniform, "u_First"_str);
    EXPECT_EQ(snapshot[usize()].material.as_ptr().as_raw_ptr(), material.as_ptr().as_raw_ptr());
}

TEST(SceneUserProperty, RecompilesComboAndSkipsUnchangedValue) {
    owe::Scene scene;
    scene.InstallExtension(Box<owe::fs::VFS>::make());
    auto cache = Arc<owe::ShaderCache>::make();
    scene.InstallExtension(Box<Arc<owe::ShaderCache>>::make(cache.clone()));
    auto                        material = Arc<owe::SceneMaterial>::make();
    owe::SceneShaderVariantDesc variant;
    variant.scene_id    = "combo-property"_Str;
    variant.shader_name = "combo-property"_Str;
    (void)variant.input_combos.insert("QUALITY"_Str, "0"_Str);
    (void)variant.resolved_combos.insert("QUALITY"_Str, "0"_Str);
    variant.stages.push({
        .stage  = owe::ShaderType::VERTEX,
        .source = "attribute vec3 a_Position;\nvoid main(){gl_Position=vec4(a_Position,1.0);}"_Str,
    });
    variant.stages.push({
        .stage  = owe::ShaderType::FRAGMENT,
        .source = "#if QUALITY == 3\n#error invalid combo\n#endif\n"
                  "void main(){gl_FragColor=vec4(float(QUALITY));}"_Str,
    });
    material->customShader.variant = Some(owe::SceneShaderVariant::from(rstd::move(variant)));
    owe::Scene::ShaderComboUserBinding binding {
        .material = material.clone(),
        .combo    = "QUALITY"_Str,
        .fallback = "0"_Str,
    };
    (void)binding.options.insert("high"_Str, "2"_Str);
    (void)binding.options.insert("low"_Str, "1"_Str);
    (void)binding.options.insert("invalid"_Str, "3"_Str);
    scene.RegisterShaderComboUserBinding("quality"_Str, rstd::move(binding));
    auto property = rstd::json::from_str(R"({"type":"combo","value":"high"})"_str).unwrap();
    owe::SceneUserPropertyApplier::Apply(scene, "quality"_str, property);
    ASSERT_TRUE(material->customShader.shader);
    ASSERT_TRUE(material->customShader.variant.is_some());
    auto        previous_variant = material->customShader.variant->clone();
    const auto& current          = previous_variant.Description();
    ASSERT_TRUE(current.resolved_combos.contains_key("QUALITY"_str));
    EXPECT_EQ((**current.resolved_combos.get("QUALITY"_str)).as_str(), "2"_str);
    EXPECT_EQ((**current.input_combos.get("QUALITY"_str)).as_str(), "2"_str);
    auto shader = material->customShader.shader.clone();
    owe::SceneUserPropertyApplier::Apply(scene, "quality"_str, property);
    ASSERT_TRUE(material->customShader.shader);
    EXPECT_EQ((*material->customShader.shader).as_ptr().as_raw_ptr(),
              (*shader).as_ptr().as_raw_ptr());
    auto low = rstd::json::from_str(R"({"type":"combo","value":"low"})"_str).unwrap();
    owe::SceneUserPropertyApplier::Apply(scene, "quality"_str, low);
    EXPECT_NE(&**material->customShader.shader, &**shader);
    EXPECT_NE(&material->customShader.variant->Description(), &current);
    EXPECT_EQ((**current.resolved_combos.get("QUALITY"_str)).as_str(), "2"_str);
    EXPECT_EQ((**material->customShader.variant->Description().resolved_combos.get("QUALITY"_str))
                  .as_str(),
              "1"_str);
    EXPECT_TRUE((*(*shader)->reflection)->Matches((*shader)->codes.as_slice()));
    owe::SceneUserPropertyApplier::Apply(scene, "quality"_str, property);
    EXPECT_EQ(&**(*material->customShader.shader)->reflection, &**(*shader)->reflection);
    auto        valid             = material->customShader.shader.clone();
    const auto* valid_description = &material->customShader.variant->Description();
    auto invalid = rstd::json::from_str(R"({"type":"combo","value":"invalid"})"_str).unwrap();
    auto failed  = owe::SceneUserPropertyApplier::Apply(scene, "quality"_str, invalid);
    EXPECT_TRUE(failed.diagnostics_changed);
    EXPECT_EQ(&**material->customShader.shader, &**valid);
    EXPECT_EQ(&material->customShader.variant->Description(), valid_description);
    EXPECT_EQ((**material->customShader.variant->Description().resolved_combos.get("QUALITY"_str))
                  .as_str(),
              "2"_str);
}

TEST(SceneUserProperty, ReportsRegisteredShaderComboWithoutVfs) {
    owe::Scene                         scene;
    auto                               material = Arc<owe::SceneMaterial>::make();
    owe::Scene::ShaderComboUserBinding binding {
        .material = material.clone(),
        .combo    = String::make("QUALITY"_str),
        .fallback = String::make("0"_str),
    };
    (void)binding.options.insert(String::make("high"_str), String::make("2"_str));
    scene.RegisterShaderComboUserBinding(String::make("quality"_str), rstd::move(binding));

    auto property = rstd::json::from_str(R"({"type":"combo","value":"high"})"_str).unwrap();
    auto mutation = owe::SceneUserPropertyApplier::Apply(scene, "quality"_str, property);

    EXPECT_TRUE(mutation.diagnostics_changed);
    auto bindings = scene.ShaderComboUserBindings("quality"_str);
    ASSERT_EQ(bindings.len(), usize(1));
    EXPECT_EQ(bindings[usize()].combo, "QUALITY"_str);
    EXPECT_EQ(**bindings[usize()].options.get("high"_str), "2"_str);
    auto diagnostics = owe::CollectSceneUserPropertyDiagnostics(scene, "quality"_str);
    ASSERT_EQ(diagnostics.len(), usize(1));
    EXPECT_EQ(diagnostics[usize()].code, owe::SceneUserPropertyDiagnosticCode::SceneVfsUnavailable);
}

TEST(SceneUserProperty, ValidatesCompleteShaderComboIntegerTokens) {
    struct Case {
        ref<str> value;
        bool     valid;
    };
    for (const auto& item : array<Case, 12> {
             Case { "2147483647"_str, true },
             Case { "-2147483648"_str, true },
             Case { "+2"_str, true },
             Case { "true"_str, true },
             Case { "high"_str, true },
             Case { ""_str, true },
             Case { "2147483648"_str, false },
             Case { "-2147483649"_str, false },
             Case { "2tail"_str, false },
             Case { "2\0tail"_str, false },
             Case { " 2"_str, false },
             Case { "2 "_str, false },
         }) {
        SCOPED_TRACE(item.value);
        owe::Scene scene;
        scene.InstallExtension(Box<owe::fs::VFS>::make());
        auto                               material = Arc<owe::SceneMaterial>::make();
        owe::Scene::ShaderComboUserBinding binding {
            .material = material.clone(),
            .combo    = "QUALITY"_Str,
            .fallback = "0"_Str,
        };
        binding.options.insert("high"_Str, "2"_Str);
        scene.RegisterShaderComboUserBinding("quality"_Str, rstd::move(binding));
        owe::SceneUserPropertyApplier::Apply(
            scene, "quality"_str, owe::Json::String(String::make(item.value)));
        auto diagnostics = owe::CollectSceneUserPropertyDiagnostics(scene, "quality"_str);
        ASSERT_EQ(diagnostics.len(), usize(1));
        EXPECT_EQ(diagnostics[usize()].code,
                  item.valid ? owe::SceneUserPropertyDiagnosticCode::MissingShaderVariantDescriptor
                             : owe::SceneUserPropertyDiagnosticCode::UnsupportedShaderComboValue);
    }
}

TEST(SceneUserProperty, AppliesRegisteredMaterialTextureBinding) {
    owe::Scene scene;
    auto       material = Arc<owe::SceneMaterial>::make();
    scene.RegisterTexture(String::make("tex/new"_str), owe::SceneTexture { .url = "tex/new"_Str });
    material->textures.push("tex/old"_Str);
    scene.RegisterMaterialTextureUserBinding(String::make("cover"_str),
                                             owe::Scene::MaterialTextureUserBinding {
                                                 .material = material.clone(),
                                                 .slot     = rstd::u32(),
                                                 .fallback = String::make("tex/fallback"_str),
                                             });

    auto property = rstd::json::from_str(R"({"type":"texture","value":"tex/new"})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::ApplyTexture(scene, "cover"_str, property);

    auto bindings = scene.MaterialTextureUserBindings("cover"_str);
    ASSERT_EQ(bindings.len(), usize(1));
    EXPECT_EQ(bindings[usize()].fallback, "tex/fallback"_str);
    EXPECT_EQ(material->textures[rstd::usize(0)].as_str(), "tex/new"_str);
}

TEST(SceneUserProperty, AppliesRegisteredImageColorBinding) {
    owe::Scene                              scene;
    auto                                    node     = Arc<owe::SceneNode>::make();
    auto                                    material = Arc<owe::SceneMaterial>::make();
    rstd::array<Arc<owe::SceneMaterial>, 1> materials { material.clone() };
    scene.RegisterImageColorUserBinding(String::make("tint"_str), node, materials.as_slice());

    auto property = rstd::json::from_str(R"({"type":"color","value":"0.2 0.4 0.6"})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::Apply(scene, "tint"_str, property);

    auto bindings = scene.ImageColorUserBindings("tint"_str);
    ASSERT_EQ(bindings.len(), usize(1));
    ASSERT_EQ(bindings[usize()].materials.len(), usize(1));
    EXPECT_EQ(bindings[usize()].materials[usize()].as_ptr().as_raw_ptr(),
              material.as_ptr().as_raw_ptr());
    EXPECT_FLOAT_EQ(node->Color().x(), 0.2f);
    EXPECT_FLOAT_EQ(node->Color().y(), 0.4f);
    EXPECT_FLOAT_EQ(node->Color().z(), 0.6f);
}

// A parsed object that never reaches the finalized scene (a spawn-template
// prototype, say) is released with the parse context, but its image bindings
// stay in the scene-wide index and are applied right after the parse. The
// index has to keep those targets alive on its own.
TEST(SceneUserProperty, KeepsImageColorBindingTargetsAliveAfterParse) {
    owe::Scene scene;
    {
        auto                                    node     = Arc<owe::SceneNode>::make();
        auto                                    material = Arc<owe::SceneMaterial>::make();
        rstd::array<Arc<owe::SceneMaterial>, 1> materials { material.clone() };
        scene.RegisterImageColorUserBinding(String::make("tint"_str), node, materials.as_slice());
    }

    auto property = rstd::json::from_str(R"({"type":"color","value":"0.2 0.4 0.6"})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::Apply(scene, "tint"_str, property);

    auto bindings = scene.ImageColorUserBindings("tint"_str);
    ASSERT_EQ(bindings.len(), usize(1));
    ASSERT_EQ(bindings[usize()].materials.len(), usize(1));
    EXPECT_FLOAT_EQ(bindings[usize()].node->Color().x(), 0.2f);
    EXPECT_FLOAT_EQ(bindings[usize()].node->Color().y(), 0.4f);
    EXPECT_FLOAT_EQ(bindings[usize()].node->Color().z(), 0.6f);
}

TEST(SceneUserProperty, KeepsImageAlphaBindingTargetsAliveAfterParse) {
    owe::Scene scene;
    {
        auto                                    node     = Arc<owe::SceneNode>::make();
        auto                                    material = Arc<owe::SceneMaterial>::make();
        rstd::array<Arc<owe::SceneMaterial>, 1> materials { material.clone() };
        scene.RegisterImageAlphaUserBinding(String::make("fade"_str), node, materials.as_slice());
    }

    auto property = rstd::json::from_str(R"({"type":"slider","value":0.25})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::Apply(scene, "fade"_str, property);

    auto bindings = scene.ImageAlphaUserBindings("fade"_str);
    ASSERT_EQ(bindings.len(), usize(1));
    EXPECT_FLOAT_EQ(bindings[usize()].node->UserAlpha(), 0.25f);
}

TEST(SceneUserProperty, ImageAlphaDoesNotOverwriteEffectParameter) {
    owe::Scene scene;
    auto       node   = Arc<owe::SceneNode>::make();
    auto       layer  = Arc<owe::SceneMaterial>::make();
    auto       effect = Arc<owe::SceneMaterial>::make();
    layer->SetShaderValue("g_UserAlpha"_str, owe::ShaderValue(1.0f));
    effect->SetShaderValue("g_UserAlpha"_str, owe::ShaderValue(0.01f));
    effect->customShader.owned_parameters.push("g_UserAlpha"_Str);
    rstd::array<Arc<owe::SceneMaterial>, 2> materials { layer.clone(), effect.clone() };
    scene.RegisterImageAlphaUserBinding("fade"_Str, node, materials.as_slice());

    auto property = rstd::json::from_str(R"({"type":"slider","value":0.25})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::Apply(scene, "fade"_str, property);

    auto alpha = [](const owe::SceneMaterial& material) {
        return (**material.customShader.constValues.get("g_UserAlpha"_str))[usize()];
    };
    EXPECT_FLOAT_EQ(node->UserAlpha(), 0.25f);
    EXPECT_FLOAT_EQ(alpha(*layer), 0.25f);
    EXPECT_FLOAT_EQ(alpha(*effect), 0.01f);
}

TEST(SceneUserProperty, AppliesRegisteredParticleOverrideBinding) {
    owe::Scene scene;
    float      observed = 0.0f;
    scene.RegisterParticleOverrideBinding(
        String::make("rate"_str),
        Arc<dyn<owe::SceneParticleOverrideControl>>::make(
            FakeParticleOverrideControl { .observed = &observed }));

    auto property = rstd::json::from_str(R"({"type":"slider","value":2.5})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::Apply(scene, "rate"_str, property);

    EXPECT_FLOAT_EQ(observed, 2.5f);
    EXPECT_EQ(scene.ParticleOverrideBindings("rate"_str).len(), usize(1));
}

TEST(SceneUserProperty, RemovesParticleOverrideBindingsByNodeOwner) {
    owe::Scene scene;
    auto       first        = Arc<owe::SceneNode>::make();
    auto       second       = Arc<owe::SceneNode>::make();
    auto       first_id     = scene.RegisterNode(*first);
    auto       second_id    = scene.RegisterNode(*second);
    float      first_value  = 0.0f;
    float      second_value = 0.0f;
    scene.RegisterParticleOverrideBinding(
        "rate"_Str,
        Arc<dyn<owe::SceneParticleOverrideControl>>::make(
            FakeParticleOverrideControl { .observed = &first_value }),
        first_id);
    scene.RegisterParticleOverrideBinding(
        "rate"_Str,
        Arc<dyn<owe::SceneParticleOverrideControl>>::make(
            FakeParticleOverrideControl { .observed = &second_value }),
        second_id);
    array<Arc<owe::SceneNode>, 1> removed { first.clone() };
    ASSERT_TRUE(scene.RemoveDetachedNodeRegistrations(removed.as_slice()));
    auto property = rstd::json::from_str(R"({"type":"slider","value":2.5})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::Apply(scene, "rate"_str, property);
    EXPECT_FLOAT_EQ(first_value, 0.0f);
    EXPECT_FLOAT_EQ(second_value, 2.5f);
    EXPECT_EQ(scene.ParticleOverrideBindings("rate"_str).len(), usize(1));
}

TEST(SceneUserProperty, UsesStrictFloatTokensAndPreservesListWhitespace) {
    auto prefixed =
        rstd::json::from_str(R"({"type":"color","value":"0.2tail 0.4\u0000tail 0.6"})"_str)
            .unwrap();
    EXPECT_TRUE(owe::ResolveSceneUserPropertyColor(prefixed).is_none());
    auto valid =
        rstd::json::from_str(R"({"type":"color","value":" 0.2\t 0.4  0.6 "})"_str).unwrap();
    auto color = owe::ResolveSceneUserPropertyColor(valid);
    ASSERT_TRUE(color.is_some());
    EXPECT_FLOAT_EQ((*color)[usize()], 0.2f);
    EXPECT_FLOAT_EQ((*color)[usize(1)], 0.4f);
    EXPECT_FLOAT_EQ((*color)[usize(2)], 0.6f);
    auto overflow =
        rstd::json::from_str(R"({"type":"color","value":"1e999 0.4 0.6"})"_str).unwrap();
    EXPECT_TRUE(owe::ResolveSceneUserPropertyColor(overflow).is_none());
}

TEST(SceneUserProperty, ScriptHandlerOverridesTheBoundVisibility) {
    auto directory = rstd::fs::TempDir::make("owe-inverted-visibility"_str).unwrap();
    auto project   = rstd::path::PathBuf::from(directory.path());
    ASSERT_TRUE(
        rstd::fs::write(project.join("project.json"_str).as_path(),
                        R"({"general":{"properties":{"hide":{"type":"bool","value":true}}}})"_bytes)
            .is_ok());
    ASSERT_TRUE(rstd::fs::write(project.join("scene.json"_str).as_path(), R"JSON({
        "camera":{},"general":{},
        "objects":[{"id":1,"name":"window","visible":{"user":"hide","value":false,
            "script":"export function applyUserProperties(p) { if (p.hide === true) thisLayer.visible = false; if (p.hide === false) thisLayer.visible = true; }"
        }}]
    })JSON"_bytes)
                    .is_ok());
    wavsen::audio::SoundManager sound;
    auto                        result = owe::LoadScene(
        {
            .source_pkg_path = project.join("scene.pkg"_str),
            .assets_dir      = project.clone(),
        },
        mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(result.is_ok());
    auto  loaded = rstd::move(result).unwrap();
    auto& scene  = *loaded.parsed.scene;
    auto* window = scene.RootMut()->FindByName("window"_str);
    ASSERT_NE(window, nullptr);
    EXPECT_FALSE(window->Visible());

    owe::SceneUserPropertyApplier::Apply(
        scene, "hide"_str, owe::ParseJson(R"({"value":false})"_str).unwrap());
    EXPECT_TRUE(window->Visible());
}

TEST(SceneUserProperty, CaptionPropertiesDoNotWriteTextLayers) {
    owe::Scene scene;
    String     shown;
    scene.RegisterUserTextBinding("label"_Str,
                                  Box<dyn<FnMut<void(ref<str>)>>>::make([&](ref<str> value) {
                                      shown = String::make(value);
                                  }));

    scene.ApplyUserTextBindings("label"_str,
                                owe::ParseJson(R"({"type":"text","value":false})"_str).unwrap());
    EXPECT_TRUE(shown.is_empty());
    scene.ApplyUserTextBindings(
        "label"_str, owe::ParseJson(R"({"type":"textinput","value":"TYO"})"_str).unwrap());
    EXPECT_EQ(shown.as_str(), "TYO"_str);
}

TEST(SceneUserProperty, UserPictureCoversTheLayerWithoutStretching) {
    const auto tall = owe::CoverUvExtent({ 336.0f, 336.0f }, { 500.0f, 2000.0f });
    EXPECT_FLOAT_EQ(tall[rstd::usize()], 1.0f);
    EXPECT_FLOAT_EQ(tall[rstd::usize(1)], 0.25f);

    const auto wide = owe::CoverUvExtent({ 400.0f, 400.0f }, { 1600.0f, 800.0f });
    EXPECT_FLOAT_EQ(wide[rstd::usize()], 0.5f);
    EXPECT_FLOAT_EQ(wide[rstd::usize(1)], 1.0f);
}
