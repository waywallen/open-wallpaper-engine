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

    void Apply(slice<float> values) const {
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
    auto       material = owe::SceneRef<owe::SceneMaterial>::make();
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
    auto       first     = owe::SceneRef<owe::SceneNode>::make();
    auto       second    = owe::SceneRef<owe::SceneNode>::make();
    auto       material  = owe::SceneRef<owe::SceneMaterial>::make();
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
    rstd::array<owe::SceneRef<owe::SceneMaterial>, 1> materials { material.clone() };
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
    auto cache = owe::SceneRef<owe::ShaderCache>::make();
    scene.InstallExtension(Box<owe::SceneRef<owe::ShaderCache>>::make(cache.clone()));
    auto                        material = owe::SceneRef<owe::SceneMaterial>::make();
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
    auto                               material = owe::SceneRef<owe::SceneMaterial>::make();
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
        auto                               material = owe::SceneRef<owe::SceneMaterial>::make();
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
    auto       material = owe::SceneRef<owe::SceneMaterial>::make();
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
    owe::Scene scene;
    auto       node     = owe::SceneRef<owe::SceneNode>::make();
    auto       material = owe::SceneRef<owe::SceneMaterial>::make();
    rstd::array<owe::SceneRef<owe::SceneMaterial>, 1> materials { material.clone() };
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
        auto node     = owe::SceneRef<owe::SceneNode>::make();
        auto material = owe::SceneRef<owe::SceneMaterial>::make();
        rstd::array<owe::SceneRef<owe::SceneMaterial>, 1> materials { material.clone() };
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
        auto node     = owe::SceneRef<owe::SceneNode>::make();
        auto material = owe::SceneRef<owe::SceneMaterial>::make();
        rstd::array<owe::SceneRef<owe::SceneMaterial>, 1> materials { material.clone() };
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
    auto       node   = owe::SceneRef<owe::SceneNode>::make();
    auto       layer  = owe::SceneRef<owe::SceneMaterial>::make();
    auto       effect = owe::SceneRef<owe::SceneMaterial>::make();
    layer->SetShaderValue("g_UserAlpha"_str, owe::ShaderValue(1.0f));
    effect->SetShaderValue("g_UserAlpha"_str, owe::ShaderValue(0.01f));
    effect->customShader.owned_parameters.push("g_UserAlpha"_Str);
    rstd::array<owe::SceneRef<owe::SceneMaterial>, 2> materials { layer.clone(), effect.clone() };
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
    auto       first        = owe::SceneRef<owe::SceneNode>::make();
    auto       second       = owe::SceneRef<owe::SceneNode>::make();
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
    array<owe::SceneRef<owe::SceneNode>, 1> removed { first.clone() };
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

TEST(SceneUserProperty, PaddedSpriteCoverUsesFrameSizeAndShaderAtlasMapping) {
    owe::Scene       scene;
    owe::ImageHeader header;
    header.width         = 4096;
    header.height        = 1024;
    header.mapWidth      = 3072;
    header.mapHeight     = 512;
    header.mipmap_larger = true;
    header.isSprite      = true;
    header.spriteAnim.AppendFrame({ .width = 512.0f, .height = 256.0f });
    scene.RegisterTexture("atlas"_Str, owe::SceneTexture::FromImageHeader("atlas"_str, header));
    owe::SceneMaterial material;
    material.textures.push("atlas"_Str);
    material.hasSprite = true;
    auto coords        = [&](bool nopadding, bool cover) {
        return owe::ImageCardTexCoords(scene, material, { 256.0f, 256.0f }, nopadding, cover);
    };
    const array<float, 8> fallback { 0.0f, 0.0f, 0.0f, 0.5f, 0.75f, 0.0f, 0.75f, 0.5f };
    const array<float, 8> cropped { 0.25f, 0.0f, 0.25f, 1.0f, 0.75f, 0.0f, 0.75f, 1.0f };
    EXPECT_EQ(coords(false, false), fallback);
    EXPECT_EQ(coords(true, true), cropped);
    owe::SceneShaderVariantDesc variant;
    (void)variant.resolved_combos.insert("SpriteSheet"_Str, "1"_Str);
    material.customShader.variant = Some(owe::SceneShaderVariant::from(rstd::move(variant)));
    EXPECT_EQ(coords(false, true), cropped);
}

TEST(SceneUserProperty, SolidLayerWhiteFallbackResetsTintOnTextureReplaceAndRestoresOnClear) {
    auto directory = rstd::fs::TempDir::make("owe-solid-layer-user-texture"_str).unwrap();
    auto project   = rstd::path::PathBuf::from(directory.path());
    ASSERT_TRUE(rstd::fs::create_dir(project.join("models"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(project.join("materials"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(project.join("shaders"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::write(project.join("shaders/solid_test.vert"_str).as_path(),
                                "attribute vec3 a_Position;\n"
                                "attribute vec2 a_TexCoord;\n"
                                "varying vec2 v_TexCoord;\n"
                                "void main() {\n"
                                "  v_TexCoord = a_TexCoord;\n"
                                "  gl_Position = vec4(a_Position, 1.0);\n"
                                "}\n"_bytes)
                    .is_ok());
    ASSERT_TRUE(rstd::fs::write(project.join("shaders/solid_test.frag"_str).as_path(),
                                "uniform sampler2D g_Texture0;\n"
                                "uniform vec4 g_Color4;\n"
                                "varying vec2 v_TexCoord;\n"
                                "void main() {\n"
                                "  gl_FragColor = texSample2D(g_Texture0, v_TexCoord) * g_Color4;\n"
                                "}\n"_bytes)
                    .is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            project.join("materials/solid_test.json"_str).as_path(),
            R"JSON({"passes":[{"blending":"translucent","cullmode":"nocull","depthtest":"disabled","depthwrite":"disabled","shader":"solid_test","textures":["util/white"]}]})JSON"_bytes)
            .is_ok());
    ASSERT_TRUE(rstd::fs::write(
                    project.join("models/solid.json"_str).as_path(),
                    R"JSON({"material":"materials/solid_test.json","solidlayer":true})JSON"_bytes)
                    .is_ok());
    ASSERT_TRUE(rstd::fs::write(
                    project.join("models/nonsolid.json"_str).as_path(),
                    R"JSON({"material":"materials/solid_test.json","solidlayer":false})JSON"_bytes)
                    .is_ok());
    ASSERT_TRUE(rstd::fs::write(project.join("scene.json"_str).as_path(),
                                R"JSON({
                "camera":{},
                "general":{},
                "objects":[
                    {
                        "id":1,
                        "name":"SolidCover",
                        "image":"models/solid.json",
                        "size":"64 64",
                        "color":"0.11765 0.11765 0.11765",
                        "alpha":0.75,
                        "instance":{
                            "textures":["util/white"],
                            "usertextures":[{"type":"system","name":"$mediaThumbnail"}]
                        }
                    },
                    {
                        "id":2,
                        "name":"NonSolidCover",
                        "image":"models/nonsolid.json",
                        "size":"64 64",
                        "color":"0.11765 0.11765 0.11765",
                        "alpha":0.75,
                        "instance":{
                            "textures":["util/white"],
                            "usertextures":[{"type":"system","name":"$mediaThumbnail"}]
                        }
                    }
                ]
            })JSON"_bytes)
                    .is_ok());

    wavsen::audio::SoundManager sound;
    auto                        result = owe::LoadScene(
        {
            .source_pkg_path = project.join("scene.pkg"_str),
            .assets_dir      = project.clone(),
        },
        mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(result.is_ok()) << rstd::cppstd::to_string(result.unwrap_err().message);
    auto  loaded = rstd::move(result).unwrap();
    auto& scene  = *loaded.parsed.scene;
    scene.RegisterTexture("tex/bright"_Str, owe::SceneTexture { .url = "tex/bright"_Str });

    auto* solid_node     = scene.RootMut()->FindByName("SolidCover"_str);
    auto* non_solid_node = scene.RootMut()->FindByName("NonSolidCover"_str);
    ASSERT_NE(solid_node, nullptr);
    ASSERT_NE(non_solid_node, nullptr);
    ASSERT_NE(solid_node->Mesh(), nullptr);
    ASSERT_NE(non_solid_node->Mesh(), nullptr);
    auto* solid_mat     = solid_node->Mesh()->Material();
    auto* non_solid_mat = non_solid_node->Mesh()->Material();
    ASSERT_NE(solid_mat, nullptr);
    ASSERT_NE(non_solid_mat, nullptr);

    auto expect_color =
        [](const owe::SceneMaterial& mat, const owe::SceneNode& node, float rgb, float alpha) {
            auto color4 = mat.customShader.constValues.get("g_Color4"_str);
            auto color3 = mat.customShader.constValues.get("g_Color"_str);
            ASSERT_TRUE(color4.is_some());
            ASSERT_TRUE(color3.is_some());
            EXPECT_FLOAT_EQ((**color4)[usize(0)], rgb);
            EXPECT_FLOAT_EQ((**color4)[usize(1)], rgb);
            EXPECT_FLOAT_EQ((**color4)[usize(2)], rgb);
            EXPECT_FLOAT_EQ((**color4)[usize(3)], alpha);
            EXPECT_FLOAT_EQ((**color3)[usize(0)], rgb);
            EXPECT_FLOAT_EQ((**color3)[usize(1)], rgb);
            EXPECT_FLOAT_EQ((**color3)[usize(2)], rgb);
            EXPECT_FLOAT_EQ(node.BaseColor().x(), rgb);
            EXPECT_FLOAT_EQ(node.BaseColor().y(), rgb);
            EXPECT_FLOAT_EQ(node.BaseColor().z(), rgb);
        };

    // 1. Initial fallback state keeps authored placeholder color.
    EXPECT_EQ(solid_mat->textures[usize()].as_str(), "util/white"_str);
    EXPECT_EQ(non_solid_mat->textures[usize()].as_str(), "util/white"_str);
    expect_color(*solid_mat, *solid_node, 0.11765f, 0.75f);
    expect_color(*non_solid_mat, *non_solid_node, 0.11765f, 0.75f);

    // 2. Replacing util/white with a real texture resets solid RGB to (1,1,1), preserving alpha
    //    and leaving the non-solid control untouched.
    auto bright =
        rstd::json::from_str(R"({"type":"scenetexture","value":"tex/bright"})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::ApplyTexture(scene, "$mediaThumbnail"_str, bright);
    EXPECT_EQ(solid_mat->textures[usize()].as_str(), "tex/bright"_str);
    EXPECT_EQ(non_solid_mat->textures[usize()].as_str(), "tex/bright"_str);
    expect_color(*solid_mat, *solid_node, 1.0f, 0.75f);
    expect_color(*non_solid_mat, *non_solid_node, 0.11765f, 0.75f);

    // 3. Overriding alpha must not reapply the dark solid placeholder color in ColorUniformSource.
    struct Color4Sink {
        owe::UniformValue value;
        bool              written { false };
        bool              Wants(owe::UniformOutputId out) const {
            return out == owe::ToUniformOutput(owe::ColorUniformOutput::Color4);
        }
        auto Write(owe::UniformOutputId, owe::UniformValueView v)
            -> rstd::Result<rstd::empty, owe::UniformError> {
            value   = owe::UniformValue(v);
            written = true;
            return rstd::Ok(rstd::empty {});
        }
    };
    struct DummyResources {
        auto Texture(rstd::usize) const -> rstd::Option<owe::UniformTextureView> {
            return rstd::None();
        }
        auto Viewport() const -> rstd::array<float, 2> { return { 64.0f, 64.0f }; }
        auto TexelSize() const -> rstd::array<float, 2> { return { 1.0f / 64.0f, 1.0f / 64.0f }; }
    };
    struct DummyContext {
        rstd::ref<owe::SceneFrame>                     frame;
        rstd::ref<rstd::dyn<owe::UniformResourceView>> resources;
        auto Frame() const -> rstd::ref<owe::SceneFrame> { return frame; }
        auto Resources() const -> rstd::ref<rstd::dyn<owe::UniformResourceView>> {
            return resources;
        }
        auto RenderView() const -> owe::SceneRenderViewKind {
            return owe::SceneRenderViewKind::Primary;
        }
    };
    auto eval_color4 = [&](const owe::SceneRef<owe::SceneNode>& node) -> owe::UniformValue {
        DummyResources resources;
        DummyContext   ctx_impl {
            .frame     = rstd::ref<owe::SceneFrame>::from_raw_parts(&scene.Runtime().Frame()),
            .resources = rstd::dyn<owe::UniformResourceView>::from_ref(resources),
        };
        Color4Sink              sink_impl;
        auto                    ctx  = rstd::dyn<owe::UniformUpdateContext>::from_ref(ctx_impl);
        auto                    sink = rstd::dyn<owe::UniformValueSink>::from_ref(sink_impl);
        owe::ColorUniformSource source(node.clone());
        EXPECT_TRUE(source.Evaluate(ctx.as_ref(), sink.as_mut_ref()).is_ok());
        EXPECT_TRUE(sink_impl.written);
        return sink_impl.value;
    };

    auto bindings = scene.MaterialTextureUserBindings("$mediaThumbnail"_str);
    ASSERT_EQ(bindings.len(), usize(2));
    ASSERT_TRUE(bindings[usize()].solid_color_node.is_some());
    EXPECT_TRUE(bindings[usize(1)].solid_color_node.is_none());
    auto solid_ref = (*bindings[usize()].solid_color_node).clone();
    solid_ref->SetUserAlpha(0.4f);
    auto replaced_eval = eval_color4(solid_ref);
    ASSERT_EQ(replaced_eval.size().to_primitive(), 4u);
    EXPECT_FLOAT_EQ(replaced_eval[usize(0)], 1.0f);
    EXPECT_FLOAT_EQ(replaced_eval[usize(1)], 1.0f);
    EXPECT_FLOAT_EQ(replaced_eval[usize(2)], 1.0f);
    EXPECT_FLOAT_EQ(replaced_eval[usize(3)], 0.4f);

    // 4. Clearing the user texture restores util/white and the authored solid color while retaining
    //    both the material's authored alpha and the overridden runtime alpha.
    auto cleared = rstd::json::from_str(R"({"type":"scenetexture","value":""})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::ApplyTexture(scene, "$mediaThumbnail"_str, cleared);
    EXPECT_EQ(solid_mat->textures[usize()].as_str(), "util/white"_str);
    EXPECT_EQ(non_solid_mat->textures[usize()].as_str(), "util/white"_str);
    expect_color(*solid_mat, *solid_node, 0.11765f, 0.75f);
    expect_color(*non_solid_mat, *non_solid_node, 0.11765f, 0.75f);
    auto restored_eval = eval_color4(solid_ref);
    ASSERT_EQ(restored_eval.size().to_primitive(), 4u);
    EXPECT_FLOAT_EQ(restored_eval[usize(0)], 0.11765f);
    EXPECT_FLOAT_EQ(restored_eval[usize(1)], 0.11765f);
    EXPECT_FLOAT_EQ(restored_eval[usize(2)], 0.11765f);
    EXPECT_FLOAT_EQ(restored_eval[usize(3)], 0.4f);
}

TEST(SceneUserProperty, AppliesInitialAndRuntimeLayerScaleUserBindings) {
    auto directory = rstd::fs::TempDir::make("owe-layer-scale-user-binding"_str).unwrap();
    auto project   = rstd::path::PathBuf::from(directory.path());
    ASSERT_TRUE(rstd::fs::create_dir(project.join("models"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(project.join("materials"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(project.join("shaders"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::write(project.join("shaders/scale_test.vert"_str).as_path(),
                                "attribute vec3 a_Position;\n"
                                "attribute vec2 a_TexCoord;\n"
                                "varying vec2 v_TexCoord;\n"
                                "void main() {\n"
                                "  v_TexCoord = a_TexCoord;\n"
                                "  gl_Position = vec4(a_Position, 1.0);\n"
                                "}\n"_bytes)
                    .is_ok());
    ASSERT_TRUE(rstd::fs::write(project.join("shaders/scale_test.frag"_str).as_path(),
                                "uniform sampler2D g_Texture0;\n"
                                "varying vec2 v_TexCoord;\n"
                                "void main() {\n"
                                "  gl_FragColor = texSample2D(g_Texture0, v_TexCoord);\n"
                                "}\n"_bytes)
                    .is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            project.join("materials/scale_test.json"_str).as_path(),
            R"JSON({"passes":[{"blending":"translucent","cullmode":"nocull","depthtest":"disabled","depthwrite":"disabled","shader":"scale_test","textures":["util/white"]}]})JSON"_bytes)
            .is_ok());
    ASSERT_TRUE(rstd::fs::write(
                    project.join("models/bg.json"_str).as_path(),
                    R"JSON({"material":"materials/scale_test.json","solidlayer":true})JSON"_bytes)
                    .is_ok());
    ASSERT_TRUE(rstd::fs::write(project.join("scene.json"_str).as_path(),
                                R"JSON({
                "camera":{},
                "general":{},
                "objects":[
                    {
                        "id":1,
                        "name":"ScaledImage",
                        "image":"models/bg.json",
                        "size":"3840 2160",
                        "scale":{"user":"imagescale","value":"1.01 1.01 1.01"}
                    },
                    {
                        "id":2,
                        "name":"ScaledGroup",
                        "solid":true,
                        "scale":{"user":"groupscale","value":"1 1 1"}
                    },
                    {
                        "id":3,
                        "name":"ScriptedScaleImage",
                        "image":"models/bg.json",
                        "size":"64 64",
                        "scale":{
                            "user":"scriptscale",
                            "script":"export function init() { thisLayer.scale = new Vec3(0.25, 0.5, 1.0); }",
                            "value":"1 1 1"
                        }
                    }
                ]
            })JSON"_bytes)
                    .is_ok());

    auto initial_properties = rstd::json::Map::make();
    initial_properties.insert("imagescale"_Str, rstd::json::from_str(R"("1.34")"_str).unwrap());
    initial_properties.insert(
        "groupscale"_Str, rstd::json::from_str(R"({"type":"slider","value":2.0})"_str).unwrap());
    initial_properties.insert("scriptscale"_Str, rstd::json::from_str(R"("5.0")"_str).unwrap());

    wavsen::audio::SoundManager sound;
    auto                        result = owe::LoadScene(
        {
            .source_pkg_path = project.join("scene.pkg"_str),
            .assets_dir      = project.clone(),
            .user_properties = rstd::move(initial_properties),
        },
        mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(result.is_ok()) << rstd::cppstd::to_string(result.unwrap_err().message);
    auto  loaded = rstd::move(result).unwrap();
    auto& scene  = *loaded.parsed.scene;

    auto* image_node    = scene.RootMut()->FindByName("ScaledImage"_str);
    auto* group_node    = scene.RootMut()->FindByName("ScaledGroup"_str);
    auto* scripted_node = scene.RootMut()->FindByName("ScriptedScaleImage"_str);
    ASSERT_NE(image_node, nullptr);
    ASSERT_NE(group_node, nullptr);
    ASSERT_NE(scripted_node, nullptr);

    auto expect_scale = [](const owe::SceneNode& node, float x, float y, float z) {
        EXPECT_FLOAT_EQ(node.Scale().x(), x);
        EXPECT_FLOAT_EQ(node.Scale().y(), y);
        EXPECT_FLOAT_EQ(node.Scale().z(), z);
    };

    // 1. Initial user properties apply to both image and container nodes, without clobbering
    //    scripted scale fields.
    expect_scale(*image_node, 1.34f, 1.34f, 1.34f);
    expect_scale(*group_node, 2.0f, 2.0f, 2.0f);
    expect_scale(*scripted_node, 0.25f, 0.5f, 1.0f);

    // 2. Runtime scalar slider and string updates splat across all three axes.
    (void)owe::SceneUserPropertyApplier::Apply(
        scene,
        "imagescale"_str,
        rstd::json::from_str(R"({"type":"slider","value":1.5})"_str).unwrap());
    expect_scale(*image_node, 1.5f, 1.5f, 1.5f);

    (void)owe::SceneUserPropertyApplier::Apply(
        scene, "groupscale"_str, rstd::json::from_str(R"("2.25")"_str).unwrap());
    expect_scale(*group_node, 2.25f, 2.25f, 2.25f);

    // 3. 2-component and 3-component values update axes appropriately; invalid values are ignored.
    (void)owe::SceneUserPropertyApplier::Apply(
        scene, "imagescale"_str, rstd::json::from_str(R"("1.25 1.75")"_str).unwrap());
    expect_scale(*image_node, 1.25f, 1.75f, 1.5f);

    (void)owe::SceneUserPropertyApplier::Apply(
        scene, "imagescale"_str, rstd::json::from_str(R"("0.5 0.75 1.25")"_str).unwrap());
    expect_scale(*image_node, 0.5f, 0.75f, 1.25f);

    (void)owe::SceneUserPropertyApplier::Apply(
        scene, "imagescale"_str, rstd::json::from_str(R"("not-a-number")"_str).unwrap());
    expect_scale(*image_node, 0.5f, 0.75f, 1.25f);

    // 4. Scripted scale node stays untouched by runtime user property updates.
    (void)owe::SceneUserPropertyApplier::Apply(
        scene, "scriptscale"_str, rstd::json::from_str(R"("4.0")"_str).unwrap());
    expect_scale(*scripted_node, 0.25f, 0.5f, 1.0f);
}

TEST(SceneUserProperty, LiveSceneTextureUpdatesCoverUvAndRestoresOnClear) {
    auto directory = rstd::fs::TempDir::make("owe-live-cover-uv"_str).unwrap();
    auto project   = rstd::path::PathBuf::from(directory.path());
    ASSERT_TRUE(rstd::fs::create_dir(project.join("models"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(project.join("materials"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(project.join("shaders"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::write(project.join("shaders/cover_test.vert"_str).as_path(),
                                "attribute vec3 a_Position;\n"
                                "attribute vec2 a_TexCoord;\n"
                                "varying vec2 v_TexCoord;\n"
                                "void main() {\n"
                                "  v_TexCoord = a_TexCoord;\n"
                                "  gl_Position = vec4(a_Position, 1.0);\n"
                                "}\n"_bytes)
                    .is_ok());
    ASSERT_TRUE(rstd::fs::write(project.join("shaders/cover_test.frag"_str).as_path(),
                                "uniform sampler2D g_Texture0;\n"
                                "varying vec2 v_TexCoord;\n"
                                "void main() {\n"
                                "  gl_FragColor = texSample2D(g_Texture0, v_TexCoord);\n"
                                "}\n"_bytes)
                    .is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            project.join("materials/cover_test.json"_str).as_path(),
            R"JSON({"passes":[{"blending":"translucent","cullmode":"nocull","depthtest":"disabled","depthwrite":"disabled","shader":"cover_test","textures":["util/white"]}]})JSON"_bytes)
            .is_ok());
    ASSERT_TRUE(rstd::fs::write(
                    project.join("models/bg.json"_str).as_path(),
                    R"JSON({"material":"materials/cover_test.json","solidlayer":true})JSON"_bytes)
                    .is_ok());
    ASSERT_TRUE(rstd::fs::write(project.join("scene.json"_str).as_path(),
                                R"JSON({
                "camera":{},
                "general":{},
                "objects":[
                    {
                        "id":1,
                        "name":"CustomBg",
                        "image":"models/bg.json",
                        "size":"3840 2160",
                        "instance":{
                            "textures":["util/white"],
                            "usertextures":["backgroundimage"]
                        }
                    },
                    {
                        "id":2,
                        "name":"SystemCover",
                        "image":"models/bg.json",
                        "size":"3840 2160",
                        "instance":{
                            "textures":["util/white"],
                            "usertextures":[{"type":"system","name":"$mediaThumbnail"}]
                        }
                    }
                ]
            })JSON"_bytes)
                    .is_ok());

    wavsen::audio::SoundManager sound;
    auto                        result = owe::LoadScene(
        {
            .source_pkg_path = project.join("scene.pkg"_str),
            .assets_dir      = project.clone(),
        },
        mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(result.is_ok()) << rstd::cppstd::to_string(result.unwrap_err().message);
    auto  loaded = rstd::move(result).unwrap();
    auto& scene  = *loaded.parsed.scene;

    auto register_image = [&](ref<str> name, int w, int h) {
        auto image            = rstd::sync::Arc<owe::Image>::make();
        auto raw              = image.get_mut().unwrap();
        raw->header.width     = w;
        raw->header.height    = h;
        raw->header.mapWidth  = w;
        raw->header.mapHeight = h;
        scene.RegisterRuntimeImage(String::make(name), image.clone());
    };
    register_image("tex/ultrawide"_str, 5120, 1440);
    register_image("tex/portrait"_str, 1080, 1920);

    auto* bg_node  = scene.RootMut()->FindByName("CustomBg"_str);
    auto* sys_node = scene.RootMut()->FindByName("SystemCover"_str);
    ASSERT_NE(bg_node, nullptr);
    ASSERT_NE(sys_node, nullptr);
    auto* bg_mesh  = bg_node->Mesh();
    auto* sys_mesh = sys_node->Mesh();
    ASSERT_NE(bg_mesh, nullptr);
    ASSERT_NE(sys_mesh, nullptr);

    auto expect_uv = [](const owe::SceneMesh& mesh, float u0, float v0, float u1, float v1) {
        ASSERT_EQ(mesh.VertexCount(), usize(1));
        const auto& vertex = mesh.GetVertexArray(usize());
        ASSERT_EQ(vertex.VertexCount(), usize(4));
        auto byte_offset = vertex.AttributeOffset("a_TexCoord"_str);
        ASSERT_TRUE(byte_offset.is_some());
        const usize  offset = *byte_offset / usize(sizeof(float));
        const usize  stride = vertex.OneSize();
        const float* data   = vertex.Data();
        ASSERT_NE(data, nullptr);
        const rstd::array<float, 8> expected { u0, v0, u0, v1, u1, v0, u1, v1 };
        for (usize i {}; i < usize(4); ++i) {
            const usize base = i * stride + offset;
            EXPECT_FLOAT_EQ(data[base.to_primitive()], expected[i * usize(2)]);
            EXPECT_FLOAT_EQ(data[(base + usize(1)).to_primitive()],
                            expected[i * usize(2) + usize(1)]);
        }
    };

    // Prime the cached geometry snapshot before live updates.
    auto before_snapshot = bg_mesh->CaptureGeometry(u32());
    ASSERT_TRUE(before_snapshot.is_some());
    expect_uv(*bg_mesh, 0.0f, 0.0f, 1.0f, 1.0f);
    expect_uv(*sys_mesh, 0.0f, 0.0f, 1.0f, 1.0f);

    auto wide =
        rstd::json::from_str(R"({"type":"scenetexture","value":"tex/ultrawide"})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::Apply(scene, "backgroundimage"_str, wide);
    expect_uv(*bg_mesh, 0.25f, 0.0f, 0.75f, 1.0f);
    EXPECT_NE(bg_mesh->DirtyFlags() & owe::SceneMeshDirtyLayout, owe::SceneMeshDirtyNone);
    auto after_snapshot = bg_mesh->CaptureGeometry(u32());
    ASSERT_TRUE(after_snapshot.is_some());
    EXPECT_NE(before_snapshot->vertexContent(usize()).as_slice(),
              after_snapshot->vertexContent(usize()).as_slice());

    // A source revision alone must not reframe the card on an unchanged or rejected slot.
    register_image("tex/ultrawide"_str, 1920, 1080);
    (void)bg_mesh->ConsumeDirtyFlags();
    auto unchanged = owe::SceneUserPropertyApplier::Apply(scene, "backgroundimage"_str, wide);
    EXPECT_TRUE(unchanged.texture_materials.is_empty());
    auto missing =
        rstd::json::from_str(R"({"type":"scenetexture","value":"tex/missing"})"_str).unwrap();
    auto failed = owe::SceneUserPropertyApplier::Apply(scene, "backgroundimage"_str, missing);
    EXPECT_TRUE(failed.texture_materials.is_empty());
    EXPECT_EQ(bg_mesh->Material()->textures[usize()].as_str(), "tex/ultrawide"_str);
    EXPECT_EQ(bg_mesh->DirtyFlags(), owe::SceneMeshDirtyNone);
    expect_uv(*bg_mesh, 0.25f, 0.0f, 0.75f, 1.0f);

    auto tall =
        rstd::json::from_str(R"({"type":"scenetexture","value":"tex/portrait"})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::Apply(scene, "backgroundimage"_str, tall);
    expect_uv(*bg_mesh, 0.0f, 175.0f / 512.0f, 1.0f, 337.0f / 512.0f);

    (void)owe::SceneUserPropertyApplier::Apply(scene, "backgroundimage"_str, wide);
    expect_uv(*bg_mesh, 0.0f, 0.0f, 1.0f, 1.0f);

    // The descriptor is sufficient even when the source is no longer readable.
    owe::ImageHeader padded;
    padded.width         = 4096;
    padded.height        = 1152;
    padded.mapWidth      = 3072;
    padded.mapHeight     = 864;
    padded.mipmap_larger = true;
    scene.RegisterTexture("tex/padded"_Str,
                          owe::SceneTexture::FromImageHeader("tex/padded"_str, padded));
    auto cropped =
        rstd::json::from_str(R"({"type":"scenetexture","value":"tex/padded"})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::Apply(scene, "backgroundimage"_str, cropped);
    expect_uv(*bg_mesh, 0.1875f, 0.0f, 0.5625f, 0.75f);

    auto cleared = rstd::json::from_str(R"({"type":"scenetexture","value":""})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::Apply(scene, "backgroundimage"_str, cleared);
    expect_uv(*bg_mesh, 0.0f, 0.0f, 1.0f, 1.0f);

    auto sys_bindings = scene.MaterialTextureUserBindings("$mediaThumbnail"_str);
    ASSERT_EQ(sys_bindings.len(), usize(1));
    EXPECT_TRUE(sys_bindings[usize()].cover_uv.is_none());
    (void)owe::SceneUserPropertyApplier::ApplyTexture(scene, "$mediaThumbnail"_str, tall);
    expect_uv(*sys_mesh, 0.0f, 0.0f, 1.0f, 1.0f);
}
