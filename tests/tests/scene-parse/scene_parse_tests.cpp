// scene.json parse regression net.
//
// For each observed PKGV version, every matching workshop is re-opened,
// scene.json is read via VFS, and parsed via the
// canonical version-bearing SceneMetadata::FromJson(json, pkg_version) path.
// Establishes the baseline for the upcoming SceneMetadata refactor that splits
// FromJson by version: a regression here means the refactor changed
// what was previously parseable.
//
// Deliberately does not depend on Corpus / DumpWorkshop — those exercise
// MdlParser / TexImageParser too, which can hit unrelated assertions
// on rare .mdl inputs and would mask scene.json regressions.

#include <rstd/test/gtest.hpp>

#include <cmath>

import rstd.cppstd;
import rstd;
import eigen;
import wavsen.audio;
import wescene.fs;
import wescene.json;
import wescene.pkg.parse;
import wescene.pkg_fs;
import wescene.pkg.scene_obj;
import wescene.scene;
import wescene.scene_user_property;
import wescene.scene_loader;
import wescene.script;
import wescene.spec_names;
import wescene.testing.scene_parse_probe;
import wescene.shader_compile;
import wescene.types;

using namespace rstd::literals;

TEST(FieldBindingJson, CompatibilityReaderPopulatesAnimationMetadata) {
    auto parsed = owe::ParseJson(R"({"enabled":true,"x":{"value":1.5},"y":-2.0,"magic":7})"_str);
    ASSERT_TRUE(parsed.is_ok());

    owe::wpscene::AnimKeyframeTangent tangent;
    ASSERT_TRUE(owe::wpscene::ParseAnimKeyframeTangent(parsed.unwrap(), tangent));
    EXPECT_TRUE(tangent.enabled);
    EXPECT_FLOAT_EQ(tangent.x, 1.5f);
    EXPECT_FLOAT_EQ(tangent.y, -2.0f);
    EXPECT_EQ(tangent.magic, rstd::i32(7));
}

TEST(FieldBindingJson, TangentObjectDefaultsToEnabledAndParsesStep) {
    auto parsed = owe::ParseJson(R"({
        "frame": 10,
        "value": 2.0,
        "step": true,
        "front": {"x": 0.5, "y": 1.0}
    })"_str);
    ASSERT_TRUE(parsed.is_ok());

    owe::wpscene::AnimKeyframe key;
    ASSERT_TRUE(owe::wpscene::ParseAnimKeyframe(parsed.unwrap(), key));
    EXPECT_TRUE(key.step);
    EXPECT_TRUE(key.front.enabled);
    EXPECT_FLOAT_EQ(key.front.x, 0.5f);
    EXPECT_FLOAT_EQ(key.front.y, 1.0f);
    EXPECT_FALSE(key.back.enabled);
}

TEST(SceneObjectClone, MembersProvideCloneTraitImplementation) {
    owe::wpscene::AnimCurve curve;
    curve.relative = true;
    curve.c0.push({ .frame = rstd::i32(3), .value = 1.5f });

    auto direct_curve = curve.clone();
    auto trait_curve  = rstd::as<rstd::clone::Clone>(curve).clone();
    ASSERT_EQ(direct_curve.c0.len(), rstd::usize(1));
    EXPECT_FLOAT_EQ(trait_curve.c0[rstd::usize()].value, 1.5f);

    owe::wpscene::Material material;
    material.shader      = "generic"_Str;
    auto direct_material = material.clone();
    auto trait_material  = rstd::as<rstd::clone::Clone>(material).clone();
    EXPECT_EQ(direct_material.shader, "generic"_str);
    EXPECT_EQ(trait_material.shader, "generic"_str);
}

TEST(UserBindingJson, OwnsNamesConditionsAndResetsOnReparse) {
    auto                             json = owe::ParseJson(R"({
        "visible": {"value": 0, "user": {"name": "mode", "condition": {"value": 2}}},
        "text": {"user": {"name": "title", "condition": ["first", "second"]}}
    })"_str)
                                                .unwrap();
    owe::wpscene::VisibleUserBinding visible;
    owe::wpscene::UserValueBinding   text;
    bool                             enabled = true;
    owe::wpscene::ReadVisibleProperty(json, enabled, visible);
    owe::wpscene::ReadUserValueBinding(json, "text"_str, text);
    EXPECT_FALSE(enabled);
    EXPECT_EQ(visible.name, "mode"_str);
    EXPECT_EQ(text.name, "title"_str);
    EXPECT_TRUE(visible.has_condition);
    EXPECT_TRUE(text.has_condition);
    auto visible_copy = visible.clone();
    auto text_copy    = text.clone();
    json              = owe::Json {};
    visible.name      = "changed"_Str;
    text.name         = "changed"_Str;
    visible.condition = owe::Json {};
    text.condition    = owe::Json {};
    EXPECT_EQ(visible_copy.name, "mode"_str);
    EXPECT_EQ(text_copy.name, "title"_str);
    EXPECT_TRUE(visible_copy.condition.is_object());
    EXPECT_TRUE(text_copy.condition.is_array());
    auto direct =
        owe::ParseJson(R"({"visible":{"value":1,"user":"enabled"},"text":{"user":"caption"}})"_str)
            .unwrap();
    owe::wpscene::ReadVisibleProperty(direct, enabled, visible_copy);
    owe::wpscene::ReadUserValueBinding(direct, "text"_str, text_copy);
    EXPECT_TRUE(enabled);
    EXPECT_EQ(visible_copy.name, "enabled"_str);
    EXPECT_EQ(text_copy.name, "caption"_str);
    EXPECT_FALSE(visible_copy.has_condition);
    EXPECT_TRUE(visible_copy.condition.is_null());
    EXPECT_FALSE(text_copy.has_condition);
    auto absent = owe::ParseJson("{}"_str).unwrap();
    owe::wpscene::ReadVisibleProperty(absent, enabled, visible_copy);
    owe::wpscene::ReadUserValueBinding(absent, "text"_str, text_copy);
    EXPECT_TRUE(enabled);
    EXPECT_TRUE(visible_copy.empty());
    EXPECT_TRUE(text_copy.empty());
}

TEST(SceneDocumentStorage, PreservesPathOrderAndBindingReplacement) {
    owe::wpscene::SceneCamera camera;
    auto first = owe::ParseJson(R"({"paths":["first",7,"second","first"]})"_str).unwrap();
    ASSERT_TRUE(camera.FromJson(first));
    auto second = owe::ParseJson(R"({"paths":["last"]})"_str).unwrap();
    ASSERT_TRUE(camera.FromJson(second));
    ASSERT_EQ(camera.paths.len(), rstd::usize(4));
    EXPECT_EQ(camera.paths[rstd::usize()], "first"_str);
    EXPECT_EQ(camera.paths[rstd::usize(1)], "second"_str);
    EXPECT_EQ(camera.paths[rstd::usize(2)], "first"_str);
    EXPECT_EQ(camera.paths[rstd::usize(3)], "last"_str);

    owe::wpscene::SceneGeneral general;
    auto                       bindings = owe::ParseJson(R"({
        "clearcolor":{"value":"1 1 1","user":"background"},
        "cameraparallaxamount":{"value":1,"user":"amount"},
        "camerashake":{"value":false,"user":{"name":"ignored"}}
    })"_str)
                                              .unwrap();
    ASSERT_TRUE(general.FromJson(bindings));
    bindings =
        owe::ParseJson(R"({"clearcolor":{"value":"0 0 0","user":"replacement"}})"_str).unwrap();
    ASSERT_TRUE(general.FromJson(bindings));
    ASSERT_EQ(general.user_bindings.len(), rstd::usize(2));
    ASSERT_TRUE(general.user_bindings.get("clearcolor"_str).is_some());
    EXPECT_EQ(**general.user_bindings.get("clearcolor"_str), "replacement"_str);
    EXPECT_EQ(**general.user_bindings.get("cameraparallaxamount"_str), "amount"_str);
}

TEST(SceneObjectDependencies, PreserveDuplicatesOrderAndCloneStorage) {
    owe::fs::VFS vfs;
    auto         json =
        owe::ParseJson(
            R"({"id":1,"name":"shared-name","attachment":"joint","dependencies":[3,-2,3],"sound":[]})"_str)
            .unwrap();
    owe::wpscene::ContainerObject container;
    owe::wpscene::SoundObject     sound;
    owe::wpscene::LightObject     light;
    owe::wpscene::TextObject      text;
    owe::wpscene::ModelObject     model;
    owe::wpscene::CameraObject    camera;
    ASSERT_TRUE(container.FromJson(json));
    ASSERT_TRUE(sound.FromJson(json, vfs));
    ASSERT_TRUE(light.FromJson(json, vfs));
    ASSERT_TRUE(text.FromJson(json, vfs));
    ASSERT_TRUE(model.FromJson(json, vfs));
    ASSERT_TRUE(camera.FromJson(json, vfs));
    for (const auto* values : { &container.dependencies,
                                &sound.dependencies,
                                &light.dependencies,
                                &text.dependencies,
                                &model.dependencies,
                                &camera.dependencies }) {
        ASSERT_EQ(values->len(), rstd::usize(3));
        EXPECT_EQ((*values)[rstd::usize()], rstd::i32(3));
        EXPECT_EQ((*values)[rstd::usize(1)], rstd::i32(-2));
        EXPECT_EQ((*values)[rstd::usize(2)], rstd::i32(3));
    }
    for (const auto* name :
         { &container.name, &sound.name, &light.name, &text.name, &model.name, &camera.name })
        EXPECT_EQ(*name, "shared-name"_str);
    for (const auto* attachment :
         { &container.attachment, &light.attachment, &text.attachment, &model.attachment })
        EXPECT_EQ(*attachment, "joint"_str);
    owe::wpscene::ParticleObject particle;
    particle.name                        = "particle"_Str;
    particle.attachment                  = "bone"_Str;
    particle.dependencies                = container.dependencies.clone();
    auto copy                            = particle.Clone();
    particle.dependencies[rstd::usize()] = rstd::i32(99);
    particle.name                        = "changed"_Str;
    particle.attachment                  = "changed"_Str;
    EXPECT_EQ(copy.name, "particle"_str);
    EXPECT_EQ(copy.attachment, "bone"_str);
    EXPECT_EQ(copy.dependencies[rstd::usize()], rstd::i32(3));
}

TEST(SoundObjectJson, OwnsPathsAndPreservesReparseSemantics) {
    owe::fs::VFS              vfs;
    owe::wpscene::SoundObject sound;
    auto                      json = owe::ParseJson(R"({
        "sound":["first.ogg","","second.ogg","first.ogg"],
        "volume":{"value":0.25,"user":"level"},
        "playbackmode":"random",
        "queuemode":"queue",
        "spatialization":true,
        "mindistance":3.0,
        "attenuation":0.25,
        "visible":{"value":false,"user":"enabled"}
    })"_str)
                                         .unwrap();
    ASSERT_TRUE(sound.FromJson(json, vfs));
    json = owe::Json {};
    ASSERT_EQ(sound.sound.len(), rstd::usize(3));
    EXPECT_EQ(sound.sound[rstd::usize()], "first.ogg"_str);
    EXPECT_EQ(sound.sound[rstd::usize(1)], "second.ogg"_str);
    EXPECT_EQ(sound.sound[rstd::usize(2)], "first.ogg"_str);
    EXPECT_EQ(sound.playbackmode, "random"_str);
    EXPECT_EQ(sound.queuemode, "queue"_str);
    EXPECT_TRUE(sound.spatialization);
    EXPECT_FLOAT_EQ(sound.mindistance, 3.0f);
    EXPECT_FLOAT_EQ(sound.attenuation, 0.25f);
    EXPECT_EQ(sound.volume_user_key, "level"_str);
    EXPECT_EQ(sound.visible_user_key, "enabled"_str);
    EXPECT_FALSE(sound.visible);
    auto more = owe::ParseJson(R"({"sound":["last.ogg"],"volume":0.5})"_str).unwrap();
    ASSERT_TRUE(sound.FromJson(more, vfs));
    ASSERT_EQ(sound.sound.len(), rstd::usize(4));
    EXPECT_EQ(sound.sound[rstd::usize(3)], "last.ogg"_str);
    EXPECT_EQ(sound.volume_user_key, "level"_str);
    EXPECT_TRUE(sound.visible_user_key.is_empty());
    EXPECT_FALSE(sound.visible);
}

TEST(ObjectInstanceJson, AppliesMaterialBindingOverridesBySlot) {
    auto parsed = owe::ParseJson(R"({
        "textures": [null, "linked"],
        "usertextures": [null, "replacement"],
        "combos": {"version": 2}
    })"_str);
    ASSERT_TRUE(parsed.is_ok());

    owe::wpscene::ObjectInstance instance;
    ASSERT_TRUE(instance.FromJson(parsed.unwrap()));
    owe::wpscene::Material material;
    material.textures.push("base-0"_Str);
    material.textures.push("base-1"_Str);
    instance.ApplyTo(material);

    ASSERT_EQ(material.textures.len(), rstd::usize(2));
    EXPECT_EQ(material.textures[rstd::usize(0)], "base-0"_str);
    EXPECT_EQ(material.textures[rstd::usize(1)], "linked"_str);
    ASSERT_EQ(material.usertextures.len(), rstd::usize(2));
    EXPECT_TRUE(material.usertextures[rstd::usize()].is_null());
    ASSERT_TRUE(material.usertextures[rstd::usize(1)].is_string());
    EXPECT_EQ(rstd::cppstd::to_string(*material.usertextures[rstd::usize(1)].as_str()),
              "replacement");
    EXPECT_EQ(*material.combos.get("version"_str).unwrap(), rstd::i32(2));
}

TEST(TextObjectJson, ReadsDirectUserValueBinding) {
    auto parsed = owe::ParseJson(R"({"text":{"user":"title","value":"default"}})"_str);
    ASSERT_TRUE(parsed.is_ok());

    owe::fs::VFS             vfs;
    owe::wpscene::TextObject text;
    ASSERT_TRUE(text.FromJson(parsed.unwrap(), vfs));
    EXPECT_EQ(text.text_user.name, "title"_str);
    EXPECT_TRUE(text.reflected);
}

TEST(TextObjectJson, ReadsReflectionParticipation) {
    auto parsed = owe::ParseJson(R"({"reflected":false})"_str);
    ASSERT_TRUE(parsed.is_ok());

    owe::fs::VFS             vfs;
    owe::wpscene::TextObject text;
    ASSERT_TRUE(text.FromJson(parsed.unwrap(), vfs));
    EXPECT_FALSE(text.reflected);
}

TEST(TextRenderMode, UsesDirectRenderingOnlyWithoutIndependentSurfaceRequirements) {
    EXPECT_EQ(owe::ResolveTextRenderMode({}), owe::TextRenderMode::Direct);
    EXPECT_EQ(owe::ResolveTextRenderMode({ .color_blend = true }), owe::TextRenderMode::Offscreen);
    EXPECT_EQ(owe::ResolveTextRenderMode({ .has_effect = true }), owe::TextRenderMode::Offscreen);
    EXPECT_EQ(owe::ResolveTextRenderMode({ .copy_background = true }),
              owe::TextRenderMode::Offscreen);
    EXPECT_EQ(owe::ResolveTextRenderMode({ .opaque_background = true }),
              owe::TextRenderMode::Offscreen);
    EXPECT_EQ(owe::ResolveTextRenderMode({ .linked_source = true }),
              owe::TextRenderMode::Offscreen);
}

TEST(SceneObjectExpansion, PreservesHiddenTextLayers) {
    auto parsed = owe::ParseJson(R"({
        "objects": [{
            "id": 7,
            "name": "Style1",
            "text": "progress",
            "visible": false
        }]
    })"_str);
    ASSERT_TRUE(parsed.is_ok());

    owe::fs::VFS vfs;
    auto objects = owe::ExpandObjects(parsed.unwrap(), vfs, owe::wpscene::kSceneVersionUnknown);

    ASSERT_EQ(objects.len(), rstd::usize(1));
    ASSERT_TRUE(objects[rstd::usize()].is_Text());
    EXPECT_FALSE(objects[rstd::usize()].as_Text().value.visible);
}

TEST(SceneObjectExpansion, PreservesHiddenModelChildrenInAuthoredOrder) {
    using namespace rstd::prelude;
    auto parsed = owe::ParseJson(R"({"objects":[
        {"id":1,"name":"group"},
        {"id":2,"name":"first","model":"models/test.mdl","parent":1},
        {"id":3,"name":"second","model":"models/test.mdl","parent":1,"visible":false},
        {"id":4,"name":"third","model":"models/test.mdl","parent":1,"visible":false}
    ]})"_str);
    ASSERT_TRUE(parsed);
    owe::fs::VFS vfs;
    auto objects = owe::ExpandObjects(parsed.unwrap(), vfs, owe::wpscene::kSceneVersionUnknown);
    ASSERT_EQ(objects.len(), usize(4));
    for (usize index(1); index < objects.len(); ++index) {
        ASSERT_TRUE(objects[index].is_Model());
        const auto& model = objects[index].as_Model().value;
        EXPECT_EQ(model.id, i32(static_cast<int>(index.to_primitive()) + 1));
        EXPECT_EQ(model.parent, u32(1));
        EXPECT_EQ(model.visible, index == usize(1));
    }
}

TEST(SceneLayerVisibility, ParentScriptSelectsInitiallyHiddenModelChildren) {
    using namespace rstd::prelude;
    auto pkg_path = rstd::path::PathBuf::from(rstd::cppstd::as_str(WAYWALLEN_WORKSHOP_DIR).unwrap())
                        .join("3434484888/scene.pkg"_str);
    auto pkg      = owe::fs::WPPkgFs::open(pkg_path.as_path());
    if (pkg.is_err()) GTEST_SKIP() << "workshop 3434484888 is not available";
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera":{},"general":{"orthogonalprojection":{"width":128,"height":128}},
        "objects":[
            {"id":1,"name":"group","origin":{"value":"0 0 0","script":"let index = 0; export function update(value) { let children = thisLayer.getChildren(); for (let child of children) child.visible = false; children[index % 3].visible = true; index++; return value; }"}},
            {"id":2,"name":"first","model":"models/tetromino_A/tetromino_A.mdl","parent":1},
            {"id":3,"name":"second","model":"models/tetromino_A/tetromino_A.mdl","parent":1,"visible":false},
            {"id":4,"name":"third","model":"models/tetromino_A/tetromino_A.mdl","parent":1,"visible":false}
        ]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document);
    owe::fs::VFS vfs;
    auto         assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets);
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()));
    ASSERT_TRUE(vfs.mount("/assets"_str, pkg->mount_handle()));
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("model-visibility"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed);
    auto* group = parsed->scene->RootMut()->FindByName("group"_str);
    ASSERT_NE(group, nullptr);
    ASSERT_EQ(group->GetChildren().len(), usize(3));
    for (usize index {}; index < usize(6); ++index) {
        owe::script::TickSceneScripts(*parsed->scene, owe::script::FrameInputs {});
        for (usize child {}; child < usize(3); ++child) {
            EXPECT_EQ(group->GetChildren()[child]->ID(),
                      i32(static_cast<int>(child.to_primitive()) + 2));
            EXPECT_EQ(group->GetChildren()[child]->Visible(), child == index % usize(3));
        }
    }
}

TEST(SceneObjectExpansion, PreservesLocalVisibilityBelowHiddenUserAncestor) {
    auto         parsed = owe::ParseJson(R"({
        "objects": [
            {"id": 1, "name": "Variant", "visible": {"value": false, "user": "enabled"}},
            {"id": 2, "name": "Nested", "parent": 1},
            {"id": 3, "name": "Label", "text": "child", "parent": 2},
            {"id": 4, "name": "Shape", "shape": "quad", "parent": 2},
            {"id": 5, "name": "Hidden Label", "text": "hidden", "parent": 2, "visible": false}
        ]
    })"_str)
                              .unwrap();
    owe::fs::VFS vfs;
    auto         objects = owe::ExpandObjects(parsed, vfs, owe::wpscene::kSceneVersionUnknown);
    ASSERT_EQ(objects.len(), rstd::usize(5));
    ASSERT_TRUE(objects[rstd::usize(0)].is_Container());
    EXPECT_FALSE(objects[rstd::usize(0)].as_Container().value.visible);
    ASSERT_TRUE(objects[rstd::usize(1)].is_Container());
    EXPECT_TRUE(objects[rstd::usize(1)].as_Container().value.visible);
    ASSERT_TRUE(objects[rstd::usize(2)].is_Text());
    EXPECT_TRUE(objects[rstd::usize(2)].as_Text().value.visible);
    ASSERT_TRUE(objects[rstd::usize(3)].is_Shape());
    EXPECT_TRUE(objects[rstd::usize(3)].as_Shape().value.visible);
    ASSERT_TRUE(objects[rstd::usize(4)].is_Text());
    EXPECT_FALSE(objects[rstd::usize(4)].as_Text().value.visible);
}

TEST(SceneObjectExpansion, UserVisibilityRestoresImageDescendants) {
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [
            {"id": 1, "name": "Variant", "image": "models/util/solidlayer.json",
             "size": "256 256", "visible": {"value": false, "user": {"name": "type", "condition": "2"}}},
            {"id": 2, "name": "Child", "image": "models/util/solidlayer.json", "size": "256 256", "parent": 1},
            {"id": 3, "name": "Hidden Child", "image": "models/util/solidlayer.json", "size": "256 256", "parent": 1, "visible": false}
        ]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap_unchecked()).is_ok());
    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "variant-visibility"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(parsed.is_ok());
    auto  result = rstd::move(parsed).unwrap();
    auto& scene  = *result.scene;
    ASSERT_NE(scene.RootMut()->FindByName("Child"_str), nullptr);
    EXPECT_TRUE(scene.IsLayerVisibilityElidable({ .value = rstd::i32(1) }));
    EXPECT_FALSE(scene.IsLayerVisibilityElidable({ .value = rstd::i32(2) }));
    EXPECT_TRUE(scene.IsLayerVisibilityElidable({ .value = rstd::i32(3) }));
    for (auto mode : { "2"_str, "1"_str, "2"_str }) {
        EXPECT_TRUE(scene.ApplyUserNodeVisibilityBindings("type"_str, rstd::into<owe::Json>(mode)));
        EXPECT_EQ(scene.IsLayerVisibilityElidable({ .value = rstd::i32(1) }), mode != "2"_str);
        EXPECT_FALSE(scene.IsLayerVisibilityElidable({ .value = rstd::i32(2) }));
        EXPECT_TRUE(scene.IsLayerVisibilityElidable({ .value = rstd::i32(3) }));
    }
}

TEST(SceneLegacyObjectIds, PreserveAuthoredIdsAndSeparateDynamicLayers) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width":128,"height":128}},
        "objects": [
            {"name":"first", "image":"models/util/solidlayer.json", "size":"32 32"},
            {"id":-1, "name":"authored", "image":"models/util/solidlayer.json", "size":"32 32"},
            {"name":"second", "image":"models/util/solidlayer.json", "size":"32 32"},
            {"id":2, "name":"creator", "scale":{"value":"1 1 1", "script":"let done=false; export function update(v) { if (!done) { thisScene.createLayer({image:'models/util/solidlayer.json',name:'dynamic',size:'32 32'}); done=true; } return v; }"}},
            {"id":-2147483648, "name":"minimum-id"}
        ]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    ASSERT_EQ(document->objects.len(), usize(5));
    EXPECT_FALSE(document->objects[usize(0)].metadata.has_id);
    EXPECT_EQ(document->objects[usize(0)].metadata.id, i32(-2));
    EXPECT_TRUE(document->objects[usize(1)].metadata.has_id);
    EXPECT_EQ(document->objects[usize(1)].metadata.id, i32(-1));
    EXPECT_FALSE(document->objects[usize(2)].metadata.has_id);
    EXPECT_EQ(document->objects[usize(2)].metadata.id, i32(-3));

    auto assets_path =
        rstd::path::PathBuf::from(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap());
    if (rstd::fs::metadata(assets_path.as_path()).is_err())
        assets_path = rstd::path::PathBuf::from("../assets"_str);
    auto assets = owe::fs::make_physical_fs(assets_path.as_path());
    ASSERT_TRUE(assets.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("legacy-ids"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    auto* first    = scene.scene->RootMut()->FindByName("first"_str);
    auto* authored = scene.scene->RootMut()->FindByName("authored"_str);
    auto* second   = scene.scene->RootMut()->FindByName("second"_str);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(authored, nullptr);
    ASSERT_NE(second, nullptr);
    ASSERT_NE(scene.scene->RootMut()->FindByName("minimum-id"_str), nullptr);
    EXPECT_EQ(first->ID(), i32(-2));
    EXPECT_EQ(authored->ID(), i32(-1));
    EXPECT_EQ(second->ID(), i32(-3));
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    auto* dynamic = scene.scene->RootMut()->FindByName("dynamic"_str);
    ASSERT_NE(dynamic, nullptr);
    EXPECT_NE(dynamic->Identity(), first->Identity());
    EXPECT_NE(dynamic->Identity(), authored->Identity());
    EXPECT_NE(dynamic->Identity(), second->Identity());
}

TEST(SceneGeneralScript, FovUpdatesPerspectiveCameraAndSharedState) {
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {"eye":"0 0 5", "center":"0 0 0", "up":"0 1 0"},
        "general": {"orthogonalprojection": null,
          "fov": {"value": 50, "script": "shared.zooming = 0; export function update(value) { return value + 5; }"}},
        "objects": [{"id":1, "name":"Interface Root",
          "scale": {"value":"1 1 1", "script":"export function update(value) { return shared.zooming === 0 ? 1 : 0.4; }"}}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap_unchecked()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "general-fov"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto  scene  = rstd::move(parsed).unwrap();
    auto  camera = scene.scene->CameraHandle("global_perspective"_str);
    auto* node   = scene.scene->RootMut()->FindByName("Interface Root"_str);
    ASSERT_TRUE(camera.is_some());
    ASSERT_NE(node, nullptr);
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    EXPECT_DOUBLE_EQ((**camera).Fov(), 55.0);
    scene.scene->UpdateCameraFillMode(rstd::u32(1280), rstd::u32(720), owe::FillMode::ASPECTCROP);
    EXPECT_DOUBLE_EQ((**camera).Fov(), 55.0);
    EXPECT_FLOAT_EQ(node->Scale().x(), 1.0f);
}

TEST(SceneGeneralScript, ReceivesConfiguredGeneralSettingsBeforeUpdate) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": null,
          "fov": {"value":50, "script":"let lang; export function applyGeneralSettings(s) { lang = s.language; } export function update() { return lang === 'zh-chs' ? 60 : 40; }"}},
        "objects": []
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    auto settings = rstd::json::Map::make();
    settings.insert("language"_Str, owe::Json::String("zh-chs"_Str));
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "general-settings"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)),
        { .general_settings = Some(ref<rstd::json::Map>::from_raw_parts(&settings)) });
    ASSERT_TRUE(parsed.is_ok());
    auto scene  = rstd::move(parsed).unwrap();
    auto camera = scene.scene->CameraHandle("global_perspective"_str);
    ASSERT_TRUE(camera.is_some());
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    EXPECT_DOUBLE_EQ((**camera).Fov(), 60.0);
}

TEST(SceneTextScript, CanvasExtentAndPaddingAreAvailableBeforeFirstFrame) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 3840, "height": 2160}},
        "objects": [
            {"id":1, "name":"Label", "text":"Day", "font":"systemfont_DejaVu Sans",
             "padding":{"value":"2 4", "script":
                "const canvas = engine.canvasSize; shared.paddingLoaded = true; export function init(v) { shared.initialized = canvas.x === 3840 && engine.canvasSize.y === 2160 && v.x === 2 && v.y === 4; } export function update(v) { return shared.entered ? new Vec2(10, 16) : v; }"}},
            {"id":2, "name":"Hover region", "image":"models/util/solidlayer.json",
             "origin":"960 540 0", "size":"200 100", "alpha":0,
             "visible":{"value":true, "script":
                "export function cursorEnter() { shared.entered = shared.paddingLoaded && shared.initialized; }"}}
        ]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("text-padding-script"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed.is_ok());
    auto  scene = rstd::move(parsed).unwrap();
    auto* label = scene.scene->RootMut()->FindByName("Label"_str);
    ASSERT_NE(label, nullptr);
    const Eigen::Vector2f    initial = label->Size();
    owe::script::FrameInputs frame;
    frame.cursor_x         = 0.25f;
    frame.cursor_y         = 0.75f;
    frame.cursor_in_window = true;
    owe::script::TickSceneScripts(*scene.scene, frame);
    EXPECT_FLOAT_EQ(label->Size().x(), initial.x() + 16.0f);
    EXPECT_FLOAT_EQ(label->Size().y(), initial.y() + 24.0f);
}

TEST(SceneTextScript, ReadsLastAcceptedContentAcrossWritePaths) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [
            {"id":1, "name":"Label", "font":"systemfont_DejaVu Sans", "text":{
                "value":"seed", "user":"label", "script":
                "const codes = { seed:1, seedLine:2, user:3, direct:4 }; export function update(value) { thisLayer.origin = new Vec3(codes[value] || -1, codes[thisLayer.text] || -1, 0); if (value === 'seed') return value + 'Line'; if (value === 'user') { thisLayer.text = 'direct'; return; } return value; }"}}
        ]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("text-binding-readback"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed.is_ok());
    auto  scene = rstd::move(parsed).unwrap();
    auto* label = scene.scene->RootMut()->FindByName("Label"_str);
    ASSERT_NE(label, nullptr);
    auto tick = [&](float code) {
        owe::script::TickSceneScripts(*scene.scene, {});
        EXPECT_FLOAT_EQ(label->Translate().x(), code);
        EXPECT_FLOAT_EQ(label->Translate().y(), code);
    };
    tick(1.0f);
    tick(2.0f);
    tick(2.0f);
    ASSERT_TRUE(scene.scene->ApplyUserTextBindings("label"_str, owe::Json::String("user"_Str)));
    tick(3.0f);
    tick(4.0f);
}

TEST(SceneDynamicLayer, CreatesImageConfigurationDuringInitialization) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [{"id": 1, "name": "creator", "scale": {
            "value": "1 1 1",
            "script": "export function init() { const created = thisScene.createLayer({image:'models/util/solidlayer.json', name:'initial-runtime', size:'32 32', origin:'0 0 0', scale:new Vec2(2, 3), color:{value:'1 1 1', user:'tint'}}); created.origin = new Vec3(10, 20, 0); }"
        }}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap_unchecked()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("initial-image"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto  scene   = rstd::move(parsed).unwrap();
    auto* created = scene.scene->RootMut()->FindByName("initial-runtime"_str);
    ASSERT_NE(created, nullptr);
    ASSERT_NE(created->Mesh(), nullptr);
    EXPECT_FLOAT_EQ(created->Translate().x(), 10.0f);
    EXPECT_FLOAT_EQ(created->Translate().y(), 20.0f);
    EXPECT_FLOAT_EQ(created->Scale().x(), 2.0f);
    EXPECT_FLOAT_EQ(created->Scale().y(), 3.0f);
    EXPECT_FLOAT_EQ(created->Scale().z(), 1.0f);
    EXPECT_TRUE(scene.scene->ResourceIndex().nodeId(*created).is_some());
    EXPECT_EQ(scene.scene->ImageColorUserBindings("tint"_str).len(), usize(1));
    EXPECT_TRUE(scene.scene->RemoveNodeMaterialBindings(created->Identity()) > usize());
    EXPECT_TRUE(scene.scene->ImageColorUserBindings("tint"_str).is_empty());
}

TEST(SceneDynamicLayer, CreatesSharedModelDataDuringInitAndUpdate) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [{"id": 1, "name": "creator", "scale": {
            "value": "1 1 1",
            "script": "let model; let done = false; const vertices = new Float32Array([0,0,0,0,0, 8,0,0,1,0, 0,8,0,0,1]); export function init() { model = thisScene.createModelData({shapes:[{vertexBuffer:vertices,indexBuffer:new Uint16Array([0,1,2]),vertexFormat:[IModelData.POSITION,IModelData.UV],material:engine.registerAsset('materials/util/solidlayer_instance_3.json',true),isVertexBufferDynamic:true}]}); thisScene.createLayer({model,name:'model-init'}); thisScene.createLayer({model,name:'model-shared'}); } export function update(value) { if (!done) { vertices[0] = 12; model.applyData({vertexBuffer:vertices}); thisScene.createLayer({model,name:'model-update'}); thisScene.destroyModelData(model); done = true; } return value; }"
        }}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("model-data"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    auto* initial = scene.scene->RootMut()->FindByName("model-init"_str);
    auto* shared  = scene.scene->RootMut()->FindByName("model-shared"_str);
    ASSERT_NE(initial, nullptr);
    ASSERT_NE(shared, nullptr);
    ASSERT_NE(initial->Mesh(), nullptr);
    EXPECT_EQ(initial->Mesh()->Primitive(), owe::MeshPrimitive::TRIANGLE);
    EXPECT_EQ(initial->Mesh()->GetVertexArray(usize()).OneSize(), usize(5));
    EXPECT_EQ(initial->Mesh()->GetVertexArray(usize()).VertexCount(), usize(3));
    EXPECT_EQ(initial->Mesh()->GetIndexArray(usize()).DataCount(), usize(3));
    EXPECT_EQ(initial->Mesh()->MaterialSlots()[usize()]->Pipeline().depth_compare,
              owe::CompareOp::GreaterEqual);
    EXPECT_FLOAT_EQ(initial->Mesh()->GetVertexArray(usize()).Data()[0], 0.0f);

    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    auto* updated = scene.scene->RootMut()->FindByName("model-update"_str);
    ASSERT_NE(updated, nullptr);
    ASSERT_NE(updated->Mesh(), nullptr);
    EXPECT_EQ(updated->Mesh()->MaterialSlots()[usize()]->Pipeline().depth_compare,
              owe::CompareOp::GreaterEqual);
    EXPECT_FLOAT_EQ(initial->Mesh()->GetVertexArray(usize()).Data()[0], 12.0f);
    EXPECT_FLOAT_EQ(shared->Mesh()->GetVertexArray(usize()).Data()[0], 12.0f);
    EXPECT_FLOAT_EQ(updated->Mesh()->GetVertexArray(usize()).Data()[0], 12.0f);
    EXPECT_TRUE(initial->Mesh()->Dirty().load());
    EXPECT_TRUE(shared->Mesh()->Dirty().load());
    EXPECT_TRUE(scene.scene->ResourceIndex().nodeId(*updated).is_some());
}

TEST(SceneDynamicLayer, PreservesInitialUserPropertiesAfterParsing) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"({"camera":{},"general":{},"objects":[]})"_str, owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto initial = owe::ParseJson(R"({"brightness":{"type":"slider","value":0.5}})"_str).unwrap();
    auto properties = initial.as_object();
    ASSERT_TRUE(properties.is_some());
    owe::fs::VFS                vfs;
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("property-state"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)),
                     { .user_properties = Some(*properties) });
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    initial    = owe::ParseJson("{}"_str).unwrap();

    auto state = scene.scene->Extension<owe::SceneUserPropertyState>();
    ASSERT_TRUE(state.is_some());
    auto property = (**state).Values()->get("brightness"_str);
    ASSERT_TRUE(property.is_some());
    auto value = (**property).get("value"_str);
    ASSERT_TRUE(value.is_some());
    EXPECT_EQ((*value)->as_f64().unwrap_or(f64()), f64(0.5));
}

TEST(SceneDynamicLayer, CreatesImageConfigurationDuringUpdate) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [{"id": 1, "name": "creator", "scale": {
            "value": "1 1 1",
            "script": "let created; export function update(value) { if (!created) { created = thisScene.createLayer({image:'models/util/solidlayer.json', name:'runtime', size:'32 32', origin:'0 0 0', scale:'1 1 1', alpha:{value:1, script:'export function init() { thisScene.createLayer({image:`models/util/solidlayer.json`, name:`nested-runtime`, size:`8 8`}); thisLayer.origin = new Vec3(3, 4, 0); return 1; }'}}); if (created.origin.x === 3) created.origin = new Vec3(10, 20, 0); thisScene.createLayer({image:'models/util/solidlayer.json', name:'hidden-runtime', size:'32 32', visible:false}); thisScene.createLayer({image:'models/util/solidlayer.json', name:'bound-runtime', size:'32 32', visible:{value:true,user:'shown'}, color:{value:'1 1 1',user:'tint'}, alpha:{value:1,user:'fade'}}); thisScene.createLayer({image:'models/util/solidlayer.json', name:'effect-runtime', size:'32 32', effects:[{file:'effects/blur/effect.json'}]}); thisScene.createLayer({image:'models/runtime-auto.json', name:'auto-runtime', origin:'0 0 0'}); thisScene.createLayer({image:'models/runtime-auto.json', name:'explicit-runtime', origin:'0 0 0', size:'20 10'}); } return value; }"
        }}, {"id":2, "name":"auto-initial", "image":"models/runtime-auto.json", "origin":"0 0 0", "color":{"value":"1 1 1","user":"tint"}}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap_unchecked()).is_ok());
    auto effect_assets = owe::fs::make_physical_fs(owe::fs::Path(
        rstd::cppstd::as_str(std::string(WAYWALLEN_ASSETS_DIR) + "/effects/blur").unwrap()));
    ASSERT_TRUE(effect_assets.is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(effect_assets).unwrap()).is_ok());
    auto temporary = rstd::fs::TempDir::make("owe-runtime-auto"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("models"_str).as_path()).is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("models/runtime-auto.json"_str).as_path(),
            R"({"autosize":true,"material":"materials/util/solidlayer_instance_3.json"})"_bytes)
            .is_ok());
    auto local = owe::fs::make_physical_fs(temporary.path());
    ASSERT_TRUE(local.is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(local).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        initial_properties =
        owe::ParseJson(
            R"({"shown":{"value":false},"tint":{"value":"0.2 0.3 0.4"},"fade":{"value":0.4}})"_str)
            .unwrap();
    auto parsed =
        parser.Parse("runtime-image"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)),
                     { .user_properties = Some(*initial_properties.as_object()) });
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    initial_properties = owe::ParseJson("{}"_str).unwrap();
    auto* initial_node = scene.scene->RootMut()->FindByName("auto-initial"_str);
    ASSERT_NE(initial_node, nullptr);
    initial_node->SetColor(Eigen::Vector3f(0.9f, 0.8f, 0.7f));

    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    auto* created = scene.scene->RootMut()->FindByName("runtime"_str);
    ASSERT_NE(created, nullptr);
    ASSERT_NE(created->Mesh(), nullptr);
    EXPECT_FLOAT_EQ(created->Translate().x(), 10.0f);
    EXPECT_FLOAT_EQ(created->Translate().y(), 20.0f);
    EXPECT_NE(scene.scene->RootMut()->FindByName("nested-runtime"_str), nullptr);
    auto* hidden = scene.scene->RootMut()->FindByName("hidden-runtime"_str);
    ASSERT_NE(hidden, nullptr);
    EXPECT_FALSE(hidden->Visible());
    auto* bound = scene.scene->RootMut()->FindByName("bound-runtime"_str);
    ASSERT_NE(bound, nullptr);
    EXPECT_FALSE(bound->Visible());
    EXPECT_FLOAT_EQ(bound->Color().x(), 0.2f);
    EXPECT_FLOAT_EQ(bound->Color().y(), 0.3f);
    EXPECT_FLOAT_EQ(bound->Color().z(), 0.4f);
    auto shown = owe::ParseJson(R"({"value":true})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::Apply(*scene.scene, "shown"_str, shown);
    EXPECT_TRUE(bound->Visible());
    EXPECT_FLOAT_EQ(bound->EffectiveAlpha(), 0.4f);
    EXPECT_FLOAT_EQ(initial_node->Color().x(), 0.9f);
    auto* effect = scene.scene->RootMut()->FindByName("effect-runtime"_str);
    ASSERT_NE(effect, nullptr);
    EXPECT_TRUE(effect->HasLayer());
    auto* auto_initial     = scene.scene->RootMut()->FindByName("auto-initial"_str);
    auto* auto_runtime     = scene.scene->RootMut()->FindByName("auto-runtime"_str);
    auto* explicit_runtime = scene.scene->RootMut()->FindByName("explicit-runtime"_str);
    ASSERT_NE(auto_initial, nullptr);
    ASSERT_NE(auto_runtime, nullptr);
    ASSERT_NE(explicit_runtime, nullptr);
    EXPECT_GT(auto_runtime->Size().x(), 0.0f);
    EXPECT_GT(auto_runtime->Size().y(), 0.0f);
    EXPECT_FLOAT_EQ(auto_initial->Size().x(), auto_runtime->Size().x());
    EXPECT_FLOAT_EQ(auto_initial->Size().y(), auto_runtime->Size().y());
    EXPECT_FLOAT_EQ(explicit_runtime->Size().x(), 20.0f);
    EXPECT_FLOAT_EQ(explicit_runtime->Size().y(), 10.0f);
}

TEST(SceneDynamicLayer, CreatesTextConfigurationDuringUpdate) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [{"id": 1, "name": "creator", "scale": {
            "value": "1 1 1",
            "script": "let done = false; export function update(value) { if (!done) { let layer = thisScene.createLayer({text:'Hello', font:'systemfont_DejaVu Sans', pointsize:32, name:'runtime-text', alpha:{value:1, script:'export function init() { thisLayer.text = `Updated`; return 1; }'}}); let empty = thisScene.createLayer({text:'', font:'systemfont_DejaVu Sans', pointsize:32, name:'empty-text'}); empty.text = 'Filled'; let hidden = thisScene.createLayer({text:'Hidden', font:'systemfont_DejaVu Sans', pointsize:32, name:'hidden-text', visible:{value:true,user:'shown'}}); let effect = thisScene.createLayer({text:'Blur', font:'systemfont_DejaVu Sans', pointsize:32, name:'effect-text', effects:[{file:'effects/blur/effect.json'}]}); if (layer.text === 'Updated' && empty.text === 'Filled' && !hidden.visible && effect.text === 'Blur') thisLayer.origin = new Vec3(23, 0, 0); done = true; } return value; }"
        }}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    auto effect_assets = owe::fs::make_physical_fs(owe::fs::Path(
        rstd::cppstd::as_str(std::string(WAYWALLEN_ASSETS_DIR) + "/effects/blur").unwrap()));
    ASSERT_TRUE(effect_assets.is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(effect_assets).unwrap()).is_ok());
    auto initial = owe::ParseJson(R"({"shown":{"value":false}})"_str).unwrap();
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("runtime-text"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)),
                     { .user_properties = Some(*initial.as_object()) });
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    auto targets = scene.scene->RenderTargetNames().len();
    auto cameras = scene.scene->CameraNames().len();
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    auto* creator = scene.scene->RootMut()->FindByName("creator"_str);
    auto* text    = scene.scene->RootMut()->FindByName("runtime-text"_str);
    auto* empty   = scene.scene->RootMut()->FindByName("empty-text"_str);
    auto* hidden  = scene.scene->RootMut()->FindByName("hidden-text"_str);
    auto* effect  = scene.scene->RootMut()->FindByName("effect-text"_str);
    ASSERT_NE(creator, nullptr);
    ASSERT_NE(text, nullptr);
    ASSERT_NE(empty, nullptr);
    ASSERT_NE(hidden, nullptr);
    ASSERT_NE(effect, nullptr);
    EXPECT_FLOAT_EQ(creator->Translate().x(), 23.0f);
    EXPECT_FALSE(hidden->Visible());
    ASSERT_NE(text->Mesh(), nullptr);
    ASSERT_NE(empty->Mesh(), nullptr);
    EXPECT_GT(scene.scene->RenderTargetNames().len(), targets);
    EXPECT_GT(scene.scene->CameraNames().len(), cameras);
    auto shown = owe::ParseJson(R"({"value":true})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::Apply(*scene.scene, "shown"_str, shown);
    EXPECT_TRUE(hidden->Visible());
}

TEST(SceneDynamicLayer, RollsBackTextWhenDeferredModuleFails) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [{"id": 1, "name": "creator", "scale": {
            "value": "1 1 1",
            "script": "let done = false; export function update(value) { if (!done) { try { thisScene.createLayer({text:'Failed', font:'systemfont_DejaVu Sans', pointsize:32, name:'failed-text', effects:[{file:'effects/blur/effect.json'}], alpha:{value:1, script:'throw new Error(7); export function update(v) { return v; }'}}); } catch (e) { thisLayer.origin = new Vec3(31, 0, 0); thisScene.createLayer({text:'After', font:'systemfont_DejaVu Sans', pointsize:32, name:'after-text'}); } done = true; } return value; }"
        }}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto effect_assets = owe::fs::make_physical_fs(owe::fs::Path(
        rstd::cppstd::as_str(std::string(WAYWALLEN_ASSETS_DIR) + "/effects/blur").unwrap()));
    ASSERT_TRUE(effect_assets.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(effect_assets).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("runtime-text-rollback"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    auto targets = scene.scene->RenderTargetNames().len();
    auto cameras = scene.scene->CameraNames().len();
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    auto* creator = scene.scene->RootMut()->FindByName("creator"_str);
    ASSERT_NE(creator, nullptr);
    EXPECT_FLOAT_EQ(creator->Translate().x(), 31.0f);
    EXPECT_EQ(scene.scene->RootMut()->FindByName("failed-text"_str), nullptr);
    EXPECT_NE(scene.scene->RootMut()->FindByName("after-text"_str), nullptr);
    EXPECT_EQ(scene.scene->RenderTargetNames().len(), targets);
    EXPECT_EQ(scene.scene->CameraNames().len(), cameras);
    auto scripts = scene.scene->ExtensionMut<owe::script::ScriptScene>();
    ASSERT_TRUE(scripts.is_some());
    int count = 0;
    (**scripts).runtime().ForEachScript(
        [](owe::script::FieldScript*, void* out) {
            ++*static_cast<int*>(out);
        },
        &count);
    EXPECT_EQ(count, 1);
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
}

TEST(SceneDynamicLayer, DeletesCreatedAndAuthoredLayersAfterScriptTick) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [{"id": 1, "name": "creator", "scale": {
            "value": "1 1 1",
            "script": "let stage = 0, image, text, original; export function update(value) { if (stage === 0) { image = thisScene.createLayer({image:'models/util/solidlayer.json', name:'delete-image', size:'32 32'}); text = thisScene.createLayer({text:'Delete', font:'systemfont_DejaVu Sans', pointsize:32, name:'delete-text', effects:[{file:'effects/blur/effect.json'}]}); original = thisScene.getLayer('original-text'); const ok = thisScene.destroyLayer(image) && thisScene.destroyLayer('delete-text') && thisScene.destroyLayer(1) && !thisScene.destroyLayer(image); if (ok && image.name === 'delete-image' && text.name === 'delete-text' && original.name === 'original-text') thisLayer.origin = new Vec3(47, 0, 0); stage = 1; } else if (stage === 1) { if (image.name === '' && text.name === '' && original.name === '' && !thisScene.destroyLayer(image)) thisLayer.origin = new Vec3(53, 0, 0); stage = 2; } return value; }"
        }}, {"id": 2, "name": "original-text", "text": "Original", "font":"systemfont_DejaVu Sans", "pointsize":32}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    auto effect_assets = owe::fs::make_physical_fs(owe::fs::Path(
        rstd::cppstd::as_str(std::string(WAYWALLEN_ASSETS_DIR) + "/effects/blur").unwrap()));
    ASSERT_TRUE(assets.is_ok());
    ASSERT_TRUE(effect_assets.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(effect_assets).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("delete-layers"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    auto targets = scene.scene->RenderTargetNames().len();
    auto cameras = scene.scene->CameraNames().len();
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    auto* creator = scene.scene->RootMut()->FindByName("creator"_str);
    ASSERT_NE(creator, nullptr);
    EXPECT_FLOAT_EQ(creator->Translate().x(), 47.0f);
    EXPECT_EQ(scene.scene->RootMut()->FindByName("delete-image"_str), nullptr);
    EXPECT_EQ(scene.scene->RootMut()->FindByName("delete-text"_str), nullptr);
    EXPECT_EQ(scene.scene->RootMut()->FindByName("original-text"_str), nullptr);
    EXPECT_EQ(scene.scene->RenderTargetNames().len(), targets);
    EXPECT_EQ(scene.scene->CameraNames().len(), cameras);
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    EXPECT_FLOAT_EQ(creator->Translate().x(), 53.0f);
}

TEST(SceneDynamicLayer, UnmountsOnlyDeletedSoundAfterScriptTick) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [
            {"id":1,"name":"sound-a","sound":["missing-a.ogg"],"volume":{"value":0.5,"user":"volume"},"playbackmode":"loop"},
            {"id":2,"name":"sound-b","sound":["missing-b.ogg"],"volume":{"value":0.5,"user":"volume"},"playbackmode":"loop"},
            {"id":3,"name":"creator","scale":{"value":"1 1 1","script":"let done = false; export function update(value) { if (!done) { thisScene.destroyLayer('sound-a'); done = true; } return value; }"}}
        ]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    usize                       unmounted {};
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("delete-sound"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)),
                     { .sound_unmount = Some(owe::SceneSoundUnmountCallback::make(
                           [&sound, &unmounted](wavsen::audio::SoundStreamId id) {
                               ++unmounted;
                               (void)sound.unmount(id);
                           })) });
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    EXPECT_EQ(scene.scene->SoundVolumeBindings("volume"_str).len(), usize(2));
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    EXPECT_EQ(scene.scene->RootMut()->FindByName("sound-a"_str), nullptr);
    EXPECT_NE(scene.scene->RootMut()->FindByName("sound-b"_str), nullptr);
    EXPECT_EQ(scene.scene->SoundVolumeBindings("volume"_str).len(), usize(1));
    EXPECT_EQ(unmounted, usize(1));
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    EXPECT_EQ(unmounted, usize(1));
}

TEST(SceneSoundMount, CancelsBeforeOrAfterAttachExactlyOnce) {
    owe::SceneSoundMountState before;
    EXPECT_FALSE(before.IsCanceled());
    EXPECT_TRUE(before.Cancel().is_none());
    EXPECT_TRUE(before.IsCanceled());
    EXPECT_FALSE(before.Attach(wavsen::audio::SoundStreamId { rstd::u64(1) }));

    owe::SceneSoundMountState after;
    EXPECT_TRUE(after.Attach(wavsen::audio::SoundStreamId { rstd::u64(2) }));
    EXPECT_FALSE(after.Attach(wavsen::audio::SoundStreamId { rstd::u64(3) }));
    auto id = after.Cancel();
    ASSERT_TRUE(id.is_some());
    EXPECT_EQ(id->value, rstd::u64(2));
    EXPECT_TRUE(after.Cancel().is_none());
}

TEST(SceneSoundMount, ConcurrentAttachAndCancelHaveOneOwner) {
    using namespace rstd::prelude;
    for (int iteration = 0; iteration < 100; ++iteration) {
        owe::SceneSoundMountState        state;
        rstd::sync::atomic::Atomic<bool> start { false };
        auto                             worker = rstd::thread::spawn([&] {
                          while (! start.load()) rstd::thread::yield_now();
                          return state.Attach(wavsen::audio::SoundStreamId { u64(17) });
                                                  }).unwrap();
        start.store(true);
        auto canceled = state.Cancel();
        auto attached = rstd::move(worker).join().unwrap();
        EXPECT_EQ(attached, canceled.is_some());
        if (canceled.is_some()) EXPECT_EQ(canceled->value, u64(17));
        EXPECT_TRUE(state.Cancel().is_none());
    }
}

namespace
{
bool WriteSoundFixture(rstd::ref<rstd::path::Path> path, rstd::uint32_t channels = 1,
                       bool varying = false) {
    using namespace rstd::prelude;
    auto bytes = Vec<u8>::make();
    auto tag   = [&bytes](ref<str> value) {
        bytes.extend_from_slice(value->as_bytes());
    };
    auto word = [&bytes](rstd::uint32_t value, int count) {
        for (int i = 0; i < count; ++i) bytes.push(u8((value >> (i * 8)) & 255u));
    };
    constexpr rstd::uint32_t data_size = 9600;
    tag("RIFF"_str);
    word(36 + data_size, 4);
    tag("WAVE"_str);
    tag("fmt "_str);
    word(16, 4);
    word(1, 2);
    word(channels, 2);
    word(48000, 4);
    word(96000 * channels, 4);
    word(2 * channels, 2);
    word(16, 2);
    tag("data"_str);
    word(data_size, 4);
    for (rstd::uint32_t i = 0; i < data_size / 2; ++i)
        word((i % channels == 0 ? 0x4000 : 0x2000) + (varying ? i : 0), 2);
    return rstd::fs::write(path, bytes.as_slice()).is_ok();
}

auto PrepareSoundFixture(rstd::ref<rstd::path::Path> root, const owe::wpscene::SoundObject& sound)
    -> owe::ScenePreparedSound {
    owe::fs::VFS vfs;
    auto         local = owe::fs::make_physical_fs(root);
    EXPECT_TRUE(local.is_ok());
    EXPECT_TRUE(vfs.mount("/assets"_str, rstd::move(local).unwrap()).is_ok());
    return owe::SoundParser::Prepare(sound, vfs, nullptr);
}
} // namespace

TEST(SceneSoundMount, DecodesAfterSourceVfsIsDestroyed) {
    using namespace rstd::prelude;
    auto temporary = rstd::fs::TempDir::make("owe-sound-vfs"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(WriteSoundFixture(root.join("sound.wav"_str).as_path()));
    owe::wpscene::SoundObject sound;
    sound.sound.push("sound.wav"_Str);
    auto prepared = PrepareSoundFixture(temporary.path(), sound);
    prepared.stream->stream().pass_desc({ u32(2), u32(48000) });
    float output[512] {};
    auto  frames = prepared.stream->stream().next_pcm(output, u32(256));
    EXPECT_GT(frames, u64());
    EXPECT_GT(output[0], 0.1f);
}

TEST(SceneSoundPlayback, SpatializesMonoWithOpenALDistanceAndDirection) {
    using namespace rstd::prelude;
    auto temporary = rstd::fs::TempDir::make("owe-spatial-sound"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(WriteSoundFixture(root.join("mono.wav"_str).as_path()));
    ASSERT_TRUE(WriteSoundFixture(root.join("stereo.wav"_str).as_path(), 2));

    auto render = [&](array<float, 3> position, float rolloff, ref<str> path = "mono.wav"_str) {
        owe::wpscene::SoundObject sound {
            .spatialization = true,
            .mindistance    = 3.0f,
            .attenuation    = rolloff,
        };
        sound.sound.push(String::make(path));
        auto prepared = PrepareSoundFixture(temporary.path(), sound);
        {
            auto locked = (*prepared.position)->lock().unwrap();
            *locked     = position;
        }
        auto& stream = prepared.stream->stream();
        stream.pass_desc({ u32(2), u32(48000) });
        float output[512] {};
        EXPECT_EQ(stream.next_pcm(output, u32(256)), u64(256));
        const array<float, 2> first { output[0], output[1] };
        for (int frames : { 17, 173, 256 }) {
            EXPECT_EQ(stream.next_pcm(output, u32(frames)), u64(frames));
            for (int i = 0; i < frames * 2; ++i)
                EXPECT_NEAR(output[i], first[usize(i % 2)], 1.0e-5f);
        }
        return first;
    };

    const auto near = render({ 0.0f, 0.0f, -2.0f }, 0.25f);
    const auto far  = render({ 0.0f, 0.0f, -15.0f }, 0.25f);
    const auto flat = render({ 0.0f, 0.0f, -15.0f }, 0.0f);
    EXPECT_GT(near[usize()], 0.1f);
    for (usize i {}; i < usize(2); ++i) {
        EXPECT_NEAR(far[i], 0.5f * near[i], 1.0e-4f);
        EXPECT_NEAR(flat[i], near[i], 1.0e-4f);
    }
    const auto left  = render({ -3.0f, 0.0f, 0.0f }, 0.0f);
    const auto right = render({ 3.0f, 0.0f, 0.0f }, 0.0f);
    EXPECT_GT(left[usize()], left[usize(1)] + 0.1f);
    EXPECT_GT(right[usize(1)], right[usize()] + 0.1f);
    EXPECT_NEAR(left[usize()], right[usize(1)], 1.0e-4f);
    EXPECT_NEAR(left[usize(1)], right[usize()], 1.0e-4f);

    const auto stereo = render({ -3.0f, 0.0f, 0.0f }, 1.0f, "stereo.wav"_str);
    EXPECT_NEAR(stereo[usize()], 0.5f, 1.0e-4f);
    EXPECT_NEAR(stereo[usize(1)], 0.25f, 1.0e-4f);
}

TEST(SceneSoundPlayback, PublishesParentAndCameraTransforms) {
    using namespace rstd::prelude;
    using rstd::sync::Arc;
    owe::Scene scene;
    auto       camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(1.0, 0.1, 100.0, 60.0));
    camera->SetLookAt({ 1.0, 0.0, 0.0 }, { 1.0, 0.0, -1.0 }, Eigen::Vector3d::UnitY());
    scene.RegisterCamera("camera"_Str, camera.clone());
    ASSERT_TRUE(scene.SetActiveCamera("camera"_str));

    auto parent  = owe::SceneRef<owe::SceneNode>::make();
    auto emitter = owe::SceneRef<owe::SceneNode>::make();
    parent->SetTranslate({ 5.0, 0.0, 0.0 });
    emitter->SetTranslate({ 2.0, 0.0, -4.0 });
    parent->AppendChild(emitter.clone());
    scene.RootMut()->AppendChild(parent.clone());

    auto perspective = Arc<owe::SceneSoundPosition>::make(array<float, 3> {});
    auto ortho       = Arc<owe::SceneSoundPosition>::make(array<float, 3> {});
    scene.SetOrtho({ i32(32), i32(32) });
    owe::SoundParser::TrackPosition(scene, *emitter, perspective.clone(), false);
    owe::SoundParser::TrackPosition(scene, *emitter, ortho.clone(), true);
    {
        auto p = perspective->lock().unwrap();
        EXPECT_FLOAT_EQ((*p)[usize()], 6.0f);
        EXPECT_FLOAT_EQ((*p)[usize(2)], -4.0f);
    }
    {
        auto p = ortho->lock().unwrap();
        EXPECT_NEAR((*p)[usize()], 1.25f * 6.0f / std::sqrt(52.0f), 1.0e-5f);
        EXPECT_NEAR((*p)[usize(2)], -1.25f * 4.0f / std::sqrt(52.0f), 1.0e-5f);
    }

    parent->SetTranslate({ -2.0, 0.0, 0.0 });
    camera->SetLookAt({ 2.0, 0.0, 0.0 }, { 1.0, 0.0, 0.0 }, Eigen::Vector3d::UnitY());
    scene.TickTransformUpdaters();
    auto p = perspective->lock().unwrap();
    EXPECT_FLOAT_EQ((*p)[usize()], 4.0f);
    EXPECT_FLOAT_EQ((*p)[usize(2)], -2.0f);
}

TEST(SceneSoundPlayback, SpatialBufferBoundariesPreserveEveryDecodedFrame) {
    using namespace rstd::prelude;
    auto temporary = rstd::fs::TempDir::make("owe-spatial-pcm"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(WriteSoundFixture(root.join("ramp.wav"_str).as_path(), 1, true));
    owe::wpscene::SoundObject sound { .spatialization = true };
    sound.sound.push("ramp.wav"_Str);
    auto  prepared = PrepareSoundFixture(temporary.path(), sound);
    auto& stream   = prepared.stream->stream();
    stream.pass_desc({ u32(2), u32(48000) });
    float    output[512] {};
    unsigned cursor = 0;
    float    gain   = 0.0f;
    for (unsigned frames : { 13u, 1u, 256u, 27u }) {
        ASSERT_EQ(stream.next_pcm(output, u32(frames)), u64(frames));
        if (cursor == 0) gain = output[0] * 2.0f;
        for (unsigned i = 0; i < frames; ++i) {
            const auto expected = gain * (0x4000u + cursor + i) / 32768.0f;
            EXPECT_NEAR(output[i * 2], expected, 1.0e-6f);
            EXPECT_NEAR(output[i * 2 + 1], expected, 1.0e-6f);
        }
        cursor += frames;
    }
    EXPECT_GT(gain, 0.1f);
    prepared.control->Stop();
    ASSERT_EQ(stream.next_pcm(output, u32(16)), u64());
    prepared.control->Play();
    ASSERT_EQ(stream.next_pcm(output, u32(16)), u64(16));
    EXPECT_NEAR(output[0], gain * 0.5f, 1.0e-6f);
}

TEST(SceneSoundPlayback, RandomWaitsBetweenClipsAtTheSampleBoundary) {
    using namespace rstd::prelude;
    auto temporary = rstd::fs::TempDir::make("owe-random-sound"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(WriteSoundFixture(root.join("sound.wav"_str).as_path()));
    owe::wpscene::SoundObject sound {
        .playbackmode = "random"_Str,
        .maxtime      = 0.25f,
        .mintime      = 0.25f,
    };
    sound.sound.push("sound.wav"_Str);
    auto  prepared = PrepareSoundFixture(temporary.path(), sound);
    auto& stream   = prepared.stream->stream();
    stream.pass_desc({ u32(2), u32(48000) });
    auto pcm = Vec<float>::with_capacity(usize(12000 * 2));
    pcm.resize(usize(12000 * 2), 1.0f);

    // A 4800-frame clip followed by a 12000-frame gap; the first request consumes
    // 200 frames of that gap even though it reports only the PCM it produced.
    ASSERT_EQ(stream.next_pcm(pcm.data(), u32(5000)), u64(4800));
    EXPECT_GT(pcm[usize()], 0.1f);
    EXPECT_EQ(stream.next_pcm(pcm.data(), u32(11740)), u64());
    ASSERT_EQ(stream.next_pcm(pcm.data(), u32(256)), u64(256));
    for (usize i {}; i < usize(60 * 2); ++i) EXPECT_EQ(pcm[i], 0.0f);
    EXPECT_GT(pcm[usize(60 * 2)], 0.1f);

    ASSERT_EQ(stream.next_pcm(pcm.data(), u32(5000)), u64(4604));
    prepared.control->Stop();
    EXPECT_EQ(stream.next_pcm(pcm.data(), u32(256)), u64());
    prepared.control->Play();
    EXPECT_EQ(stream.next_pcm(pcm.data(), u32(256)), u64(256));
    EXPECT_GT(pcm[usize()], 0.1f);
}

TEST(SceneSoundPlayback, LoopAndSingleIgnoreRandomDelay) {
    using namespace rstd::prelude;
    auto temporary = rstd::fs::TempDir::make("owe-continuous-sound"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(WriteSoundFixture(root.join("sound.wav"_str).as_path()));
    for (auto mode : { "loop"_str, "single"_str }) {
        owe::wpscene::SoundObject sound {
            .playbackmode = String::make(mode),
            .maxtime      = 0.25f,
            .mintime      = 0.25f,
        };
        sound.sound.push("sound.wav"_Str);
        auto  prepared = PrepareSoundFixture(temporary.path(), sound);
        auto& stream   = prepared.stream->stream();
        stream.pass_desc({ u32(2), u32(48000) });
        Vec<float> pcm;
        pcm.resize(usize(5000 * 2), 0.0f);
        ASSERT_EQ(stream.next_pcm(pcm.data(), u32(5000)), u64(4800));
        if (mode == "loop"_str) {
            EXPECT_EQ(stream.next_pcm(pcm.data(), u32(256)), u64(256));
            EXPECT_GT(pcm[usize()], 0.1f);
        } else {
            EXPECT_EQ(stream.next_pcm(pcm.data(), u32(256)), u64());
            EXPECT_FALSE(prepared.control->IsPlaying());
        }
    }
}

TEST(SceneDynamicLayer, CreatesAndCancelsAsynchronousSounds) {
    using namespace rstd::prelude;
    using rstd::sync::Arc;
    struct PendingSound {
        Box<dyn<wavsen::audio::SoundStreamObject>> stream;
        Arc<owe::SceneSoundMountState>             state;
    };
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [{"id":1,"name":"creator","scale":{"value":"1 1 1",
            "script":"let stage=0, b; export function update(value) { if (stage === 0) { let a=thisScene.createLayer({name:'pending-a',sound:['sound/runtime.ogg'],volume:{value:0.5,user:'volume'},playbackmode:'loop',startsilent:true}); b=thisScene.createLayer('sound/runtime.ogg'); let failed=0; try { thisScene.createLayer({name:'failed-sound',sound:['sound/runtime.ogg'],volume:1,playbackmode:'loop',scale:{value:'1 1 1',script:'throw new Error(7); export function update(v) { return v; }'}}); } catch(e) { failed++; } try { thisScene.createLayer({name:'rejected-sound',sound:['sound/runtime.ogg'],volume:1,playbackmode:'loop'}); } catch(e) { failed++; } if (a.volume === 0.75 && !a.isPlaying() && b.isPlaying() && failed === 2) thisLayer.origin=new Vec3(17,0,0); thisScene.destroyLayer(a); stage=1; } else if (stage === 1) { thisScene.destroyLayer(b); stage=2; } return value; }"}}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto temporary = rstd::fs::TempDir::make("owe-runtime-sound"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("sound"_str).as_path()).is_ok());
    ASSERT_TRUE(
        rstd::fs::write(root.join("sound/runtime.ogg"_str).as_path(), "audio"_bytes).is_ok());
    auto local = owe::fs::make_physical_fs(temporary.path());
    ASSERT_TRUE(local.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(local).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    Vec<PendingSound>           pending;
    usize                       attempts {}, unmounted {};
    auto             properties = owe::ParseJson(R"({"volume":{"value":0.75}})"_str).unwrap();
    owe::SceneParser parser;
    auto             parsed =
        parser.Parse("runtime-sound"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)),
                     { .user_properties = Some(*properties.as_object()),
                       .sound_unmount   = Some(owe::SceneSoundUnmountCallback::make(
                           [&sound, &unmounted](wavsen::audio::SoundStreamId id) {
                               ++unmounted;
                               (void)sound.unmount(id);
                           })),
                       .sound_mount     = Some(owe::SceneSoundMountCallback::make(
                           [&pending, &attempts](Box<dyn<wavsen::audio::SoundStreamObject>> stream,
                                                 Arc<owe::SceneSoundMountState>
                                                     state) {
                               ++attempts;
                               if (attempts == usize(3)) return false;
                               pending.push({ rstd::move(stream), rstd::move(state) });
                               return true;
                           })) });
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    auto* creator = scene.scene->RootMut()->FindByName("creator"_str);
    ASSERT_NE(creator, nullptr);
    EXPECT_FLOAT_EQ(creator->Translate().x(), 17.0f);
    EXPECT_EQ(attempts, usize(3));
    ASSERT_EQ(pending.len(), usize(2));
    EXPECT_TRUE(pending[usize()].state->IsCanceled());
    EXPECT_FALSE(pending[usize()].state->Attach(wavsen::audio::SoundStreamId { u64(99) }));
    EXPECT_FALSE(pending[usize(1)].state->IsCanceled());
    EXPECT_EQ(scene.scene->RootMut()->FindByName("pending-a"_str), nullptr);
    EXPECT_EQ(scene.scene->RootMut()->FindByName("failed-sound"_str), nullptr);
    EXPECT_EQ(scene.scene->RootMut()->FindByName("rejected-sound"_str), nullptr);
    ASSERT_NE(scene.scene->RootMut()->FindByName("sound/runtime.ogg"_str), nullptr);
    auto id = sound.mount(rstd::move(pending[usize(1)].stream));
    ASSERT_TRUE(id.is_some());
    ASSERT_TRUE(pending[usize(1)].state->Attach(*id));
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    EXPECT_TRUE(pending[usize(1)].state->IsCanceled());
    EXPECT_EQ(unmounted, usize(1));
    EXPECT_EQ(scene.scene->RootMut()->FindByName("sound/runtime.ogg"_str), nullptr);
}

TEST(SceneDynamicLayer, PreservesEarlierLayersDuringRepeatedCreation) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [{"id": 1, "name": "creator", "scale": {
            "value": "1 1 1",
            "script": "let n = 0; export function update(value) { for (let i = 0; i < 4; ++i) { let layer = thisScene.createLayer({image:'models/util/solidlayer.json', name:'point-' + n, size:'8 8'}); layer.origin = new Vec3(n++, 0, 0); } return value; }"
        }}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("runtime-image-repeated"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    auto* first = scene.scene->RootMut()->FindByName("point-0"_str);
    ASSERT_NE(first, nullptr);
    auto first_id = scene.scene->ResourceIndex().nodeId(*first);
    ASSERT_TRUE(first_id.is_some());
    auto first_draw = scene.scene->ResourceIndex().drawItemFor(*first_id, u32());
    ASSERT_TRUE(first_draw.is_some());
    for (int frame = 1; frame < 400; ++frame)
        owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    auto* last = scene.scene->RootMut()->FindByName("point-1599"_str);
    ASSERT_NE(last, nullptr);
    EXPECT_FLOAT_EQ(last->Translate().x(), 1599.0f);
    EXPECT_EQ(scene.scene->ResourceIndex().nodeId(*first), first_id);
    EXPECT_EQ(scene.scene->ResourceIndex().drawItemFor(*first_id, u32()), first_draw);
    EXPECT_EQ(scene.scene->ResourceIndex().resolve(*first_draw)->node, first);
}

TEST(SceneDynamicLayer, RollsBackImageWhenDeferredModuleFails) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [{"id": 1, "name": "creator", "scale": {
            "value": "1 1 1",
            "script": "let done = false; export function update(value) { if (!done) { let failures = 0; try { thisScene.createLayer({image:'models/runtime-bad.json', name:'bad-material', size:'16 16'}); } catch (e) { failures++; } try { thisScene.createLayer({image:'models/util/solidlayer.json', name:'failed-runtime', size:'32 32', effects:[{file:'effects/blur/effect.json'}], alpha:{value:1, script:'export function init() { return 1; }'}, scale:{value:'1 1 1', script:'throw new Error(7); export function update(v) { return v; }'}}); } catch (e) { failures++; } if (failures === 2) { thisLayer.origin = new Vec3(17, 0, 0); thisScene.createLayer({image:'models/util/solidlayer.json', name:'after-rollback', size:'16 16'}); } done = true; } return value; }"
        }}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    auto effect_assets = owe::fs::make_physical_fs(owe::fs::Path(
        rstd::cppstd::as_str(std::string(WAYWALLEN_ASSETS_DIR) + "/effects/blur").unwrap()));
    ASSERT_TRUE(effect_assets.is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(effect_assets).unwrap()).is_ok());
    auto temporary = rstd::fs::TempDir::make("owe-runtime-failure"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("models"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("materials"_str).as_path()).is_ok());
    ASSERT_TRUE(
        rstd::fs::write(root.join("models/runtime-bad.json"_str).as_path(),
                        R"({"width":16,"height":16,"material":"materials/runtime-bad.json"})"_bytes)
            .is_ok());
    ASSERT_TRUE(rstd::fs::write(root.join("materials/runtime-bad.json"_str).as_path(),
                                R"({"passes":[{"shader":"missing-runtime-shader"}]})"_bytes)
                    .is_ok());
    auto local = owe::fs::make_physical_fs(temporary.path());
    ASSERT_TRUE(local.is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(local).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("runtime-image-rollback"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    auto before_targets = scene.scene->RenderTargetNames().len();
    auto before_cameras = scene.scene->CameraNames().len();
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    auto* creator = scene.scene->RootMut()->FindByName("creator"_str);
    ASSERT_NE(creator, nullptr);
    EXPECT_FLOAT_EQ(creator->Translate().x(), 17.0f);
    EXPECT_EQ(scene.scene->RootMut()->FindByName("failed-runtime"_str), nullptr);
    EXPECT_EQ(scene.scene->RootMut()->FindByName("bad-material"_str), nullptr);
    EXPECT_NE(scene.scene->RootMut()->FindByName("after-rollback"_str), nullptr);
    EXPECT_EQ(scene.scene->RenderTargetNames().len(), before_targets);
    EXPECT_EQ(scene.scene->CameraNames().len(), before_cameras);
    auto scripts = scene.scene->ExtensionMut<owe::script::ScriptScene>();
    ASSERT_TRUE(scripts.is_some());
    int count = 0;
    (**scripts).runtime().ForEachScript(
        [](owe::script::FieldScript*, void* out) {
            ++*static_cast<int*>(out);
        },
        &count);
    EXPECT_EQ(count, 1);
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
}

TEST(SceneDynamicLayer, CreatesUnregisteredImageAssetsDuringUpdate) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [{"id": 1, "name": "creator", "scale": {
            "value": "1 1 1",
            "script": "export const __workshopId = '123'; let done = false; export function update(value) { if (!done) { let a = thisScene.createLayer('models/runtime-unregistered.json'); let b = thisScene.createLayer('models/runtime-unregistered.json'); a.origin = new Vec3(10, 0, 0); b.origin = new Vec3(20, 0, 0); let automatic = thisScene.createLayer('models/runtime-unregistered-auto.json'); let cross = thisScene.createLayer('models/runtime-cross.json'); let missing = false; try { thisScene.createLayer('models/missing-runtime.json'); } catch (e) { missing = true; } if (a.origin.x === 10 && b.origin.x === 20 && automatic && cross && missing) thisLayer.origin = new Vec3(29, 0, 0); done = true; } return value; }"
        }}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto temporary = rstd::fs::TempDir::make("owe-runtime-unregistered"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("models"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("models/workshop"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("models/workshop/123"_str).as_path()).is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("models/runtime-unregistered.json"_str).as_path(),
            R"({"width":48,"height":24,"material":"materials/util/solidlayer_instance_3.json"})"_bytes)
            .is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("models/runtime-unregistered-auto.json"_str).as_path(),
            R"({"autosize":true,"material":"materials/util/solidlayer_instance_3.json"})"_bytes)
            .is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("models/workshop/123/runtime-cross.json"_str).as_path(),
            R"({"width":16,"height":12,"material":"materials/util/solidlayer_instance_3.json"})"_bytes)
            .is_ok());
    auto local = owe::fs::make_physical_fs(temporary.path());
    ASSERT_TRUE(local.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(local).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("unregistered-image"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    auto* creator = scene.scene->RootMut()->FindByName("creator"_str);
    auto* image   = scene.scene->RootMut()->FindByName("models/runtime-unregistered.json"_str);
    auto* automatic =
        scene.scene->RootMut()->FindByName("models/runtime-unregistered-auto.json"_str);
    auto* cross = scene.scene->RootMut()->FindByName("models/workshop/123/runtime-cross.json"_str);
    ASSERT_NE(creator, nullptr);
    ASSERT_NE(image, nullptr);
    ASSERT_NE(automatic, nullptr);
    ASSERT_NE(cross, nullptr);
    EXPECT_FLOAT_EQ(creator->Translate().x(), 29.0f);
    EXPECT_FLOAT_EQ(image->Size().x(), 48.0f);
    EXPECT_FLOAT_EQ(image->Size().y(), 24.0f);
    EXPECT_GT(automatic->Size().x(), 0.0f);
    EXPECT_GT(automatic->Size().y(), 0.0f);
    EXPECT_FLOAT_EQ(cross->Size().x(), 16.0f);
    EXPECT_FLOAT_EQ(cross->Size().y(), 12.0f);
    EXPECT_TRUE(scene.scene->ResourceIndex().nodeId(*image).is_some());
    EXPECT_TRUE(scene.scene->ResourceIndex().nodeId(*automatic).is_some());
}

TEST(SceneDynamicLayer, CreatesShapeWithEffectsDuringUpdate) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [{"id": 1, "name": "creator", "scale": {
            "value": "1 1 1",
            "script": "let shape, stage = 0; export function update(value) { if (stage === 0) { shape = thisScene.createLayer({name:'runtime-shape', shape:'quad', origin:[0,0,0], angles:[0,0,0], scale:[1,1,1], effects:[{file:'effects/lightshafts/effect.json', visible:true, passes:[{combos:{DIRECTDRAW:1,RAYMODE:1}, constantshadervalues:{point0:'-1 -1',point1:'-1 1',point2:'1 1',point3:'1 -1'}}]}]}); shape.origin = new Vec3(17, 0, 0); if (shape.origin.x === 17) thisLayer.origin = new Vec3(29, 0, 0); stage = 1; } else if (stage === 1) { if (thisScene.destroyLayer(shape)) thisLayer.origin = new Vec3(31, 0, 0); stage = 2; } return value; }"
        }}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    auto effect_assets = owe::fs::make_physical_fs(owe::fs::Path(
        rstd::cppstd::as_str(std::string(WAYWALLEN_ASSETS_DIR) + "/effects/lightshafts").unwrap()));
    ASSERT_TRUE(assets.is_ok());
    ASSERT_TRUE(effect_assets.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(effect_assets).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("runtime-shape"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    auto target_count = scene.scene->RenderTargetNames().len();
    auto camera_count = scene.scene->CameraNames().len();
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    auto* creator = scene.scene->RootMut()->FindByName("creator"_str);
    auto* shape   = scene.scene->RootMut()->FindByName("runtime-shape"_str);
    ASSERT_NE(creator, nullptr);
    ASSERT_NE(shape, nullptr);
    EXPECT_FLOAT_EQ(creator->Translate().x(), 29.0f);
    auto id = scene.scene->ResourceIndex().nodeId(*shape);
    ASSERT_TRUE(id.is_some());
    EXPECT_GE(scene.scene->NodeSources(*id).len(), usize(1));
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    EXPECT_FLOAT_EQ(creator->Translate().x(), 31.0f);
    EXPECT_EQ(scene.scene->RootMut()->FindByName("runtime-shape"_str), nullptr);
    EXPECT_EQ(scene.scene->RenderTargetNames().len(), target_count);
    EXPECT_EQ(scene.scene->CameraNames().len(), camera_count);
}

TEST(SceneDynamicLayer, CreatesModelAssetsAndConfigurations) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [{"id": 1, "name": "creator", "scale": {
            "value": "1 1 1",
            "script": "const asset = engine.registerAsset('models/editor/camera/camera.mdl'); let done = false; export function init(value) { let initial = thisScene.createLayer(asset); initial.origin = new Vec3(33, 0, 0); return value; } export function update(value) { if (!done) { let a = thisScene.createLayer(asset); let b = thisScene.createLayer({model:'models/editor/camera/camera.mdl', name:'configured-model'}); a.origin = new Vec3(11, 0, 0); b.origin = new Vec3(22, 0, 0); if (a.origin.x === 11 && b.origin.x === 22) thisLayer.origin = new Vec3(37, 0, 0); done = true; } return value; }"
        }}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto temporary = rstd::fs::TempDir::make("owe-runtime-model"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("materials"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("materials/models"_str).as_path()).is_ok());
    ASSERT_TRUE(
        rstd::fs::create_dir(root.join("materials/models/editorcamera"_str).as_path()).is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("materials/models/editorcamera/editorcamera.json"_str).as_path(),
            R"({"passes":[{"shader":"flat","cullmode":"nocull","depthtest":"disabled","depthwrite":"disabled","blending":"translucent"}]})"_bytes)
            .is_ok());
    auto local = owe::fs::make_physical_fs(temporary.path());
    ASSERT_TRUE(local.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(local).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("runtime-model"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    auto* initial_model = scene.scene->RootMut()->FindByName("models/editor/camera/camera.mdl"_str);
    ASSERT_NE(initial_model, nullptr);
    ASSERT_NE(initial_model->Mesh(), nullptr);
    EXPECT_FLOAT_EQ(initial_model->Translate().x(), 33.0f);
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    auto*           creator = scene.scene->RootMut()->FindByName("creator"_str);
    owe::SceneNode* asset   = nullptr;
    for (const auto& child : scene.scene->Root()->GetChildren())
        if (child.as_ptr().as_raw_ptr() != initial_model &&
            child->Name() == "models/editor/camera/camera.mdl"_str)
            asset = child.as_ptr();
    auto* configured = scene.scene->RootMut()->FindByName("configured-model"_str);
    ASSERT_NE(creator, nullptr);
    ASSERT_NE(asset, nullptr);
    ASSERT_NE(configured, nullptr);
    ASSERT_NE(asset->Mesh(), nullptr);
    ASSERT_NE(configured->Mesh(), nullptr);
    EXPECT_FLOAT_EQ(creator->Translate().x(), 37.0f);
}

TEST(ParticleMaterial, MeshMatchesAvailableGeometryStage) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [
            {"id": 1, "name": "with-geometry", "particle": "particles/with-geometry.json"},
            {"id": 2, "name": "without-geometry", "particle": "particles/without-geometry.json"}
        ]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets_path =
        rstd::path::PathBuf::from(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap());
    if (rstd::fs::metadata(assets_path.as_path()).is_err()) {
        assets_path = rstd::path::PathBuf::from("../assets"_str);
    }
    auto assets = owe::fs::make_physical_fs(assets_path.as_path());
    ASSERT_TRUE(assets.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    auto vertex =
        owe::fs::ReadFileBytes(*vfs, owe::fs::Path("/assets/shaders/genericparticle.vert"_str));
    auto fragment =
        owe::fs::ReadFileBytes(*vfs, owe::fs::Path("/assets/shaders/genericparticle.frag"_str));
    ASSERT_TRUE(vertex.is_ok());
    ASSERT_TRUE(fragment.is_ok());

    auto temporary = rstd::fs::TempDir::make("owe-particle-stage"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("particles"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("materials"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("shaders"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::write(root.join("shaders/particle-no-geometry.vert"_str).as_path(),
                                vertex.unwrap().as_slice())
                    .is_ok());
    ASSERT_TRUE(rstd::fs::write(root.join("shaders/particle-no-geometry.frag"_str).as_path(),
                                fragment.unwrap().as_slice())
                    .is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("particles/with-geometry.json"_str).as_path(),
            R"({"material":"materials/with-geometry.json","maxcount":16,"emitter":[{"name":"sphererandom","rate":1}]})"_bytes)
            .is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("particles/without-geometry.json"_str).as_path(),
            R"({"material":"materials/without-geometry.json","maxcount":16,"emitter":[{"name":"sphererandom","rate":1}]})"_bytes)
            .is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("materials/with-geometry.json"_str).as_path(),
            R"({"passes":[{"shader":"genericparticle","blending":"additive","textures":["particle/halo"]}]})"_bytes)
            .is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("materials/without-geometry.json"_str).as_path(),
            R"({"passes":[{"shader":"particle-no-geometry","blending":"additive","combos":{"GS_ENABLED":1},"textures":["particle/halo"]}]})"_bytes)
            .is_ok());
    auto local = owe::fs::make_physical_fs(temporary.path());
    ASSERT_TRUE(local.is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(local).unwrap()).is_ok());

    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("particle-stage"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    const array<ref<str>, 2> names { "with-geometry"_str, "without-geometry"_str };
    for (usize i {}; i < names.len(); ++i) {
        const bool geometry = i == usize();
        auto*      node     = scene.scene->RootMut()->FindByName(names[i]);
        ASSERT_NE(node, nullptr);
        ASSERT_NE(node->Mesh(), nullptr);
        auto* mesh = node->Mesh();
        ASSERT_NE(mesh->Material(), nullptr);
        ASSERT_TRUE(mesh->Material()->customShader.variant.is_some());
        const auto& variant = mesh->Material()->customShader.variant->Description();
        EXPECT_EQ(variant.geometry_shader_enabled, geometry);
        ASSERT_TRUE(variant.input_combos.get("GS_ENABLED"_str).is_some());
        EXPECT_EQ(*variant.input_combos.get("GS_ENABLED"_str).unwrap(),
                  geometry ? "1"_str : "0"_str);
        EXPECT_EQ(mesh->Primitive(),
                  geometry ? owe::MeshPrimitive::POINT : owe::MeshPrimitive::TRIANGLE);
        EXPECT_EQ(mesh->GetVertexArray(usize()).GetOption("GS_ENABLED"_str), geometry);
        EXPECT_EQ(
            mesh->GetVertexArray(usize()).AttributeOffset(owe::VAttr::TexCoordC2.name).is_some(),
            ! geometry);
    }
}

TEST(ParticleMaterial, WorldSpaceEventFollowRetainsTheChildTransform) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection":{"width":1920,"height":1080}},
        "objects": [
            {"id":1,"name":"emitter","particle":"particles/emitter.json",
             "origin":"100 200 0","scale":"7 7 1","angles":"0 0 1.2"}
        ]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());

    auto temporary = rstd::fs::TempDir::make("owe-follow-transform"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("particles"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("materials"_str).as_path()).is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("materials/glow.json"_str).as_path(),
            R"({"passes":[{"shader":"genericparticle","textures":["particle/halo"]}]})"_bytes)
            .is_ok());
    const auto child =
        R"({"material":"materials/glow.json","maxcount":1,"emitter":[{"name":"sphererandom","instantaneous":1}]})"_bytes;
    ASSERT_TRUE(rstd::fs::write(root.join("particles/follow.json"_str).as_path(), child).is_ok());
    ASSERT_TRUE(rstd::fs::write(root.join("particles/spawn.json"_str).as_path(), child).is_ok());
    ASSERT_TRUE(rstd::fs::write(root.join("particles/emitter.json"_str).as_path(),
                                R"({
        "material":"materials/glow.json",
        "flags":1,"maxcount":1,
        "emitter":[{"name":"sphererandom","instantaneous":1}],
        "children":[
            {"name":"particles/follow.json","type":"eventfollow",
             "origin":"8 -4 0","scale":"2 3 1","angles":"0 0 0.3"},
            {"name":"particles/spawn.json","type":"eventspawn","scale":"2 3 1"}
        ]
    })"_bytes)
                    .is_ok());

    auto assets_path =
        rstd::path::PathBuf::from(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap());
    if (rstd::fs::metadata(assets_path.as_path()).is_err()) {
        assets_path = rstd::path::PathBuf::from("../assets"_str);
    }
    auto vfs    = Box<owe::fs::VFS>::make();
    auto assets = owe::fs::make_physical_fs(assets_path.as_path());
    auto local  = owe::fs::make_physical_fs(temporary.path());
    ASSERT_TRUE(assets.is_ok());
    ASSERT_TRUE(local.is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(local).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("follow-transform"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    auto* emitter = scene.scene->RootMut()->FindByName("emitter"_str);
    ASSERT_NE(emitter, nullptr);
    auto* follow = emitter->FindByName("particles/follow.json"_str);
    auto* spawn  = emitter->FindByName("particles/spawn.json"_str);
    ASSERT_NE(follow, nullptr);
    ASSERT_NE(spawn, nullptr);
    EXPECT_EQ(follow->NodeState().Owner(), emitter);
    EXPECT_EQ(follow->Parent(), nullptr);
    EXPECT_EQ(spawn->Parent(), emitter);
    follow->UpdateTrans();
    const Eigen::Matrix4d follow_model = follow->ModelTrans();
    EXPECT_TRUE(follow_model.isApprox(follow->GetLocalTrans()));
    EXPECT_FLOAT_EQ(follow_model(0, 3), 8.0);
    EXPECT_FLOAT_EQ(follow_model(1, 3), -4.0);
    EXPECT_NEAR((follow_model.block<3, 1>(0, 0).norm()), 2.0, 1e-6);
    EXPECT_NEAR((follow_model.block<3, 1>(0, 1).norm()), 3.0, 1e-6);
    emitter->SetScale({ 5.0f, 9.0f, 1.0f });
    follow->UpdateTrans();
    EXPECT_TRUE(follow->ModelTrans().isApprox(follow_model));
}

TEST(ParticleScripts, InstanceBindingsUseParticleContextAndUserProperties) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [{"id": 1, "name": "particle", "particle": "particles/runtime.json",
            "instanceoverride": {
                "colorn": {"value": "0.1 0.2 0.3", "scriptproperties": {"brightness": {"user": "brightness", "value": 0.5}},
                    "script": "import * as WEColor from 'WEColor'; export let scriptProperties = createScriptProperties().addSlider({name:'brightness', label:'Brightness', value:1, min:0, max:1}).finish(); let colorful = false; export function init(value) { if (Math.abs(thisObject.colorn.x - value.x) < 0.001 && thisLayer.instance.colorn.y === thisObject.colorn.y) thisLayer.origin = new Vec3(37, 0, 0); return value; } export function applyUserProperties(p) { if (p.hasOwnProperty('colorful')) colorful = p.colorful; } export function update(value) { return colorful ? WEColor.hsv2rgb(new Vec3(engine.runtime * 0.025, 0.75, scriptProperties.brightness)) : value; }"},
                "rate": {"value": 0.5, "script": "let initial, created = false; export function init(value) { initial = value; return value; } export function update() { if (!created) { thisScene.createLayer({particle:'particles/runtime.json', name:'dynamic-color', instanceoverride:{colorn:{value:'0.1 0.2 0.3', script:'export function init(value) { thisLayer.origin = new Vec3(71, 0, 0); return value; } export function update() { return new Vec3(0.7, 0.8, 0.9); }'}}}); created = true; } return initial * 2; }"}
            }}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto temporary = rstd::fs::TempDir::make("owe-particle-scripts"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("particles"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("materials"_str).as_path()).is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("particles/runtime.json"_str).as_path(),
            R"({"material":"materials/runtime-particle.json","maxcount":16,"emitter":[{"name":"sphererandom","rate":1}],"initializer":[{"name":"lifetimerandom","min":10,"max":10}]})"_bytes)
            .is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("materials/runtime-particle.json"_str).as_path(),
            R"({"passes":[{"shader":"genericparticle","blending":"additive","textures":["particle/halo"]}]})"_bytes)
            .is_ok());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    auto local = owe::fs::make_physical_fs(temporary.path());
    ASSERT_TRUE(assets.is_ok());
    ASSERT_TRUE(local.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(local).unwrap()).is_ok());
    auto properties = owe::ParseJson(R"({"colorful":true,"brightness":0.5})"_str).unwrap();
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("particle-scripts"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)),
                     { .user_properties = properties.as_object() });
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    auto* node = scene.scene->RootMut()->FindByName("particle"_str);
    ASSERT_NE(node, nullptr);
    EXPECT_FLOAT_EQ(node->Translate().x(), 37.0f);
    auto control = node->ParticleControlHandle();
    ASSERT_TRUE(control.is_some());
    owe::script::FrameInputs frame;
    frame.runtime = 2.0f;
    owe::script::TickSceneScripts(*scene.scene, frame);
    auto color = (*control)->Get("colorn"_str);
    ASSERT_EQ(color.len(), usize(3));
    EXPECT_NEAR(color[usize()], 0.5f, 1e-6f);
    EXPECT_NEAR(color[usize(1)], 0.2375f, 1e-6f);
    EXPECT_NEAR(color[usize(2)], 0.125f, 1e-6f);
    EXPECT_FLOAT_EQ((*control)->Get("rate"_str)[usize()], 1.0f);
    auto* dynamic = scene.scene->RootMut()->FindByName("dynamic-color"_str);
    ASSERT_NE(dynamic, nullptr);
    EXPECT_FLOAT_EQ(dynamic->Translate().x(), 71.0f);
    auto dynamic_control = dynamic->ParticleControlHandle();
    ASSERT_TRUE(dynamic_control.is_some());
    owe::script::TickSceneScripts(*scene.scene, frame);
    auto dynamic_color = (*dynamic_control)->Get("colorn"_str);
    ASSERT_EQ(dynamic_color.len(), usize(3));
    EXPECT_NEAR(dynamic_color[usize()], 0.7f, 1e-6f);
    EXPECT_NEAR(dynamic_color[usize(1)], 0.8f, 1e-6f);
    EXPECT_NEAR(dynamic_color[usize(2)], 0.9f, 1e-6f);
    owe::script::SetSceneUserProperty(
        *scene.scene, "brightness"_str, rstd::into<owe::Json>(f64(0.8)));
    frame.runtime = 4.0f;
    owe::script::TickSceneScripts(*scene.scene, frame);
    color = (*control)->Get("colorn"_str);
    EXPECT_NEAR(color[usize()], 0.8f, 1e-6f);
    EXPECT_NEAR(color[usize(1)], 0.56f, 1e-6f);
    EXPECT_NEAR(color[usize(2)], 0.2f, 1e-6f);
}

TEST(SceneDynamicLayer, CreatesUnregisteredParticleWithoutInitialParticles) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [{"id": 1, "name": "creator", "scale": {
            "value": "1 1 1",
            "script": "let done = false; export function update(value) { if (!done) { let a = thisScene.createLayer('particles/runtime.json'); let b = thisScene.createLayer('particles/runtime.json'); a.origin = new Vec3(11, 0, 0); b.origin = new Vec3(22, 0, 0); let configured = thisScene.createLayer({particle:'particles/runtime.json', name:'configured-particle', origin:'0 0 0', scale:{value:'1 1 1', script:'export function init(value) { thisLayer.origin = new Vec3(33, 0, 0); return value; }'}}); let missing = false; try { thisScene.createLayer('particles/missing.json'); } catch (e) { missing = true; } let failed = false; try { thisScene.createLayer({particle:'particles/runtime.json', name:'failed-particle', scale:{value:'1 1 1', script:'throw new Error(7); export function update(v) { return v; }'}}); } catch (e) { failed = true; } if (a.origin.x === 11 && b.origin.x === 22 && configured.origin.x === 33 && missing && failed) thisLayer.origin = new Vec3(37, 0, 0); done = true; } return value; }"
        }}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto temporary = rstd::fs::TempDir::make("owe-runtime-particle"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("particles"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("materials"_str).as_path()).is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("particles/runtime.json"_str).as_path(),
            R"({"material":"materials/runtime-particle.json","maxcount":16,"emitter":[{"name":"sphererandom","rate":1}],"initializer":[{"name":"lifetimerandom","min":1,"max":2}]})"_bytes)
            .is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("materials/runtime-particle.json"_str).as_path(),
            R"({"passes":[{"shader":"genericparticle","depthtest":"disabled","depthwrite":"disabled","blending":"additive","cullmode":"nocull","textures":["particle/halo"]}]})"_bytes)
            .is_ok());
    auto local = owe::fs::make_physical_fs(temporary.path());
    ASSERT_TRUE(local.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(local).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("unregistered-particle"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    auto* creator    = scene.scene->RootMut()->FindByName("creator"_str);
    auto* particle   = scene.scene->RootMut()->FindByName("particles/runtime.json"_str);
    auto* configured = scene.scene->RootMut()->FindByName("configured-particle"_str);
    ASSERT_NE(creator, nullptr);
    ASSERT_NE(particle, nullptr);
    ASSERT_NE(configured, nullptr);
    EXPECT_EQ(scene.scene->RootMut()->FindByName("failed-particle"_str), nullptr);
    EXPECT_FLOAT_EQ(creator->Translate().x(), 37.0f);
    ASSERT_NE(particle->Mesh(), nullptr);
    auto id = scene.scene->ResourceIndex().nodeId(*particle);
    ASSERT_TRUE(id.is_some());
    EXPECT_GE(scene.scene->NodeSources(*id).len(), usize(3));
}

TEST(SceneDynamicLayer, CreatesRegisteredImageAndParticleDuringUpdate) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [{"id": 1, "name": "creator", "scale": {
            "value": "1 1 1",
            "script": "const asset = engine.registerAsset('models/runtime-image.json'); const particle = engine.registerAsset('particles/runtime.json'); let initial, created; export function init(value) { initial = thisScene.createLayer(asset); initial.origin = new Vec3(33, 0, 0); initial.alignment = 'top'; return value; } export function update(value) { if (!created) { created = thisScene.createLayer(asset); created.origin = new Vec3(10, 20, 0); created.alignment = 'bottom'; if (initial.alignment === 'top' && created.alignment === 'bottom') thisLayer.origin = new Vec3(47, 0, 0); thisScene.createLayer(particle); } return value; }"
        }}, {"id": 2, "name": "initial-particle", "particle": "particles/runtime.json"}]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto temporary = rstd::fs::TempDir::make("owe-runtime-layer"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("models"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("particles"_str).as_path()).is_ok());
    ASSERT_TRUE(rstd::fs::create_dir(root.join("materials"_str).as_path()).is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("models/runtime-image.json"_str).as_path(),
            R"({"width":32,"height":32,"material":"materials/util/solidlayer.json","solidlayer":true})"_bytes)
            .is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("particles/runtime.json"_str).as_path(),
            R"({"material":"materials/runtime-particle.json","maxcount":16,"emitter":[{"name":"sphererandom","rate":1}],"initializer":[{"name":"lifetimerandom","min":1,"max":2}]})"_bytes)
            .is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("materials/runtime-particle.json"_str).as_path(),
            R"({"passes":[{"shader":"genericparticle","depthtest":"disabled","depthwrite":"disabled","blending":"additive","cullmode":"nocull","textures":["particle/halo"],"constantshadervalues":{"ui_editor_properties_overbright":{"value":2.5,"animation":{"c0":[{"frame":0,"value":2.5},{"frame":60,"value":3.0}]}}}}]})"_bytes)
            .is_ok());
    auto local = owe::fs::make_physical_fs(temporary.path());
    ASSERT_TRUE(local.is_ok());
    auto vfs = Box<owe::fs::VFS>::make();
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(assets).unwrap_unchecked()).is_ok());
    ASSERT_TRUE(vfs->mount("/assets"_str, rstd::move(local).unwrap_unchecked()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("registered-image"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(vfs.get()),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    scene.scene->InstallExtension(rstd::move(vfs));
    auto* initial_image = scene.scene->RootMut()->FindByName("models/runtime-image.json"_str);
    ASSERT_NE(initial_image, nullptr);
    ASSERT_NE(initial_image->Mesh(), nullptr);
    EXPECT_FLOAT_EQ(initial_image->Translate().x(), 33.0f);
    auto initial_image_id = scene.scene->ResourceIndex().nodeId(*initial_image);
    ASSERT_TRUE(initial_image_id.is_some());
    EXPECT_GE(scene.scene->NodeSources(*initial_image_id).len(), usize(1));
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});

    owe::SceneNode* created = nullptr;
    for (const auto& child : scene.scene->Root()->GetChildren())
        if (child.as_ptr().as_raw_ptr() != initial_image &&
            child->Name() == "models/runtime-image.json"_str)
            created = child.as_ptr();
    ASSERT_NE(created, nullptr);
    ASSERT_NE(created->Mesh(), nullptr);
    auto* creator = scene.scene->RootMut()->FindByName("creator"_str);
    ASSERT_NE(creator, nullptr);
    EXPECT_FLOAT_EQ(creator->Translate().x(), 47.0f);
    EXPECT_FLOAT_EQ(created->Translate().x(), 10.0f);
    EXPECT_FLOAT_EQ(created->Translate().y(), 20.0f);
    EXPECT_TRUE(scene.scene->ResourceIndex().nodeId(*created).is_some());
    auto* particle = scene.scene->RootMut()->FindByName("particles/runtime.json"_str);
    ASSERT_NE(particle, nullptr);
    auto particle_id = scene.scene->ResourceIndex().nodeId(*particle);
    ASSERT_TRUE(particle_id.is_some());
    EXPECT_GE(scene.scene->NodeSources(*particle_id).len(), usize(3));
    ASSERT_NE(particle->Mesh(), nullptr);
    ASSERT_NE(particle->Mesh()->Material(), nullptr);
    auto animation = particle->Mesh()->Material()->ShaderValueAnimation("g_Overbright"_str);
    ASSERT_TRUE(animation.is_some());
    auto* initial_particle = scene.scene->RootMut()->FindByName("initial-particle"_str);
    ASSERT_NE(initial_particle, nullptr);
    ASSERT_NE(initial_particle->Mesh(), nullptr);
    ASSERT_NE(initial_particle->Mesh()->Material(), nullptr);
    auto initial_animation =
        initial_particle->Mesh()->Material()->ShaderValueAnimation("g_Overbright"_str);
    ASSERT_TRUE(initial_animation.is_some());
    EXPECT_NE((*animation).as_ptr(), (*initial_animation).as_ptr());
    scene.scene->TickNodeFieldAnimations();
    scene.scene->PassFrameTime(0.25);
    scene.scene->TickNodeFieldAnimations();
    EXPECT_GT((*animation)->PositionSeconds(), 0.0);
    EXPECT_GT((*initial_animation)->PositionSeconds(), 0.0);
    auto layer_count = scene.scene->Root()->GetChildren().len();
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    EXPECT_EQ(scene.scene->Root()->GetChildren().len(), layer_count);
}

TEST(SceneShaderReflection, InitialMaterialsRetainSharedReflectionAfterFinalize) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
        "objects": [
            {"id": 1, "name": "First", "image": "models/util/solidlayer.json", "size": "256 256"},
            {"id": 2, "name": "Second", "image": "models/util/solidlayer.json", "size": "256 256"}
        ]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("initial-reflection"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto  scene  = rstd::move(parsed).unwrap();
    auto* first  = scene.scene->RootMut()->FindByName("First"_str);
    auto* second = scene.scene->RootMut()->FindByName("Second"_str);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    ASSERT_NE(first->Mesh(), nullptr);
    ASSERT_NE(second->Mesh(), nullptr);
    auto& a = first->Mesh()->Material()->customShader;
    auto& b = second->Mesh()->Material()->customShader;
    ASSERT_TRUE(a.shader.is_some());
    ASSERT_TRUE(b.shader.is_some());
    ASSERT_TRUE((*a.shader)->reflection.is_some());
    ASSERT_TRUE((*b.shader)->reflection.is_some());
    EXPECT_NE(&**a.shader, &**b.shader);
    EXPECT_EQ(&**(*a.shader)->reflection, &**(*b.shader)->reflection);
    EXPECT_TRUE((*(*a.shader)->reflection)->Matches((*a.shader)->codes.as_slice()));
    EXPECT_EQ((*a.shader)->ContentVersion(), (*b.shader)->ContentVersion());
    a.shader = None();
    EXPECT_FALSE((*b.shader)->codes.is_empty());
    EXPECT_TRUE((*(*b.shader)->reflection)->Matches((*b.shader)->codes.as_slice()));
}

TEST(SceneDocumentObjects, PreservesDeclarationOrderAndObjectKinds) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {},
            "objects": [
                {"id": 10, "name": "Group", "parent": 0},
                {"id": 11, "name": "Shape", "shape": "quad", "parent": 10},
                {"id": 12, "name": "Text", "text": "hello", "parent": 10}
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    ASSERT_EQ(document->objects.len(), rstd::usize(3));
    EXPECT_EQ(document->objects[rstd::usize()].metadata.id, rstd::i32(10));
    EXPECT_EQ(document->objects[rstd::usize()].metadata.kind,
              owe::wpscene::SceneObjectKind::Container);
    EXPECT_EQ(document->objects[rstd::usize(1)].metadata.id, rstd::i32(11));
    EXPECT_EQ(document->objects[rstd::usize(1)].metadata.kind,
              owe::wpscene::SceneObjectKind::Shape);
    EXPECT_EQ(document->objects[rstd::usize(2)].metadata.id, rstd::i32(12));
    EXPECT_EQ(document->objects[rstd::usize(2)].metadata.kind, owe::wpscene::SceneObjectKind::Text);
}

TEST(SceneDocumentObjects, RejectsNonArrayObjectsAtTheCanonicalParseEntry) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({"camera": {}, "general": {}, "objects": {}})JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    ASSERT_FALSE(document->objects_are_array);

    owe::fs::VFS                vfs;
    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "invalid-objects"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(parsed.is_err());
    EXPECT_EQ(parsed.unwrap_err().kind, owe::SceneParseErrorKind::ObjectExpansion);
}

TEST(SceneDocumentObjects, CapturesAuthoredAutoOrthoCanvas) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {"orthogonalprojection": {"auto": true}},
            "objects": [
                {"id": 1, "image": "small", "size": "640 480"},
                {"id": 2, "image": "canvas", "size": "1920 1080"}
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    ASSERT_TRUE(document->metadata.canvas_extent.is_some());
    EXPECT_EQ((*document->metadata.canvas_extent)[rstd::usize(0)], rstd::u32(1920));
    EXPECT_EQ((*document->metadata.canvas_extent)[rstd::usize(1)], rstd::u32(1080));
}

TEST(SceneObjectExpansion, AutoOrthoExtentUsesDecodedImageSize) {
    owe::wpscene::SceneMetadata metadata;
    metadata.general.orthogonalprojection.auto_ = true;
    metadata.canvas_extent =
        rstd::Some(rstd::array<rstd::u32, 2> { rstd::u32(640), rstd::u32(480) });

    owe::wpscene::ImageObject image;
    image.size = { 1920.0f, 1080.0f };
    rstd::vec::Vec<owe::SceneObjectVar> objects;
    objects.push(owe::SceneObjectVar::Image(rstd::move(image)));

    auto extent = owe::ResolveOrthoProjectionExtent(metadata, objects.as_slice());
    EXPECT_EQ(extent[rstd::usize()], rstd::i32(1920));
    EXPECT_EQ(extent[rstd::usize(1)], rstd::i32(1080));
}

TEST(SceneObjectExpansion, IgnoresContainerWithoutAuthoredId) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {},
            "objects": [
                {"name": "Missing Id"},
                {"id": 7, "name": "Valid Container"}
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());

    owe::fs::VFS vfs;
    auto         objects = owe::wpscene::DecodeSceneObjects(
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)));

    ASSERT_EQ(objects.len(), rstd::usize(1));
    ASSERT_TRUE(objects[rstd::usize()].is_Container());
    EXPECT_EQ(objects[rstd::usize()].as_Container().value.id, rstd::i32(7));
}

TEST(SceneObjectExpansion, SingleObjectDecodeUsesDocumentSchema) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {},
            "objects": [
                {"id": 7, "name": "container", "visible": false},
                {"id": 8, "name": "audio", "sound": [], "visible": false},
                {"id": 9, "name": "image", "image": "models/util/solidlayer.json",
                 "size": "32 32", "visible": false}
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    owe::fs::VFS vfs;
    auto         assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap_unchecked()).is_ok());
    auto vfs_ref = rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs));
    auto objects = owe::wpscene::DecodeSceneObjects(
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        vfs_ref);
    ASSERT_EQ(objects.len(), rstd::usize(3));
    for (rstd::usize i {}; i < objects.len(); ++i) {
        const auto& record = document->objects[i];
        EXPECT_EQ(owe::wpscene::ClassifySceneObject(record.authored), record.metadata.kind);
        auto decoded = owe::wpscene::DecodeSceneObject(
            record.authored, vfs_ref, document->metadata.pkg_version);
        ASSERT_TRUE(decoded.is_some());
        if (objects[i].is_Container()) {
            ASSERT_TRUE(decoded->is_Container());
            EXPECT_EQ(decoded->as_Container().value.id, objects[i].as_Container().value.id);
            EXPECT_FALSE(decoded->as_Container().value.visible);
        } else if (objects[i].is_Sound()) {
            ASSERT_TRUE(decoded->is_Sound());
            EXPECT_EQ(decoded->as_Sound().value.id, objects[i].as_Sound().value.id);
            EXPECT_EQ(decoded->as_Sound().value.visible, objects[i].as_Sound().value.visible);
        } else {
            ASSERT_TRUE(decoded->is_Image());
            EXPECT_EQ(decoded->as_Image().value.id, objects[i].as_Image().value.id);
            EXPECT_FALSE(decoded->as_Image().value.visible);
        }
    }
}

TEST(SceneObjectExpansion, PreservesHiddenSourceReferencedByContainer) {
    auto parsed = owe::ParseJson(R"JSON({
        "objects": [
            {"id": 7, "name": "Hidden Source", "sound": [], "visible": false},
            {"id": 8, "name": "Container", "dependencies": [7]}
        ]
    })JSON"_str);
    ASSERT_TRUE(parsed.is_ok());

    owe::fs::VFS vfs;
    auto objects = owe::ExpandObjects(parsed.unwrap(), vfs, owe::wpscene::kSceneVersionUnknown);

    ASSERT_EQ(objects.len(), rstd::usize(2));
    ASSERT_TRUE(objects[rstd::usize()].is_Sound());
    EXPECT_TRUE(objects[rstd::usize()].as_Sound().value.visible);
    EXPECT_TRUE(objects[rstd::usize(1)].is_Container());
}

TEST(SceneObjectExpansion, ShapeOwnsItsWallpaperLayerIdentity) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
            "objects": [{
                "id": 42,
                "name": "Direct Draw Shape",
                "shape": "quad",
                "origin": [0.0, 0.0, 0.0],
                "angles": [0.0, 0.0, 0.0],
                "scale": [1.0, 1.0, 1.0],
                "effects": [{
                    "file": "effects/lightshafts/effect.json",
                    "visible": true,
                    "passes": [{
                        "combos": {"DIRECTDRAW": 1, "RAYMODE": 1},
                        "constantshadervalues": {
                            "point0": "-1.0 -1.0",
                            "point1": "-1.0 1.0",
                            "point2": "1.0 1.0",
                            "point3": "1.0 -1.0"
                        }
                    }]
                }]
            }]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());

    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto effect_assets = owe::fs::make_physical_fs(owe::fs::Path(
        rstd::cppstd::as_str(std::string(WAYWALLEN_ASSETS_DIR) + "/effects/lightshafts").unwrap()));
    ASSERT_TRUE(effect_assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, std::move(assets).unwrap_unchecked()).is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, std::move(effect_assets).unwrap_unchecked()).is_ok());

    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "shape-layer-identity"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(parsed.is_ok());

    auto scene = rstd::move(parsed).unwrap();
    auto shape = scene.scene->RootMut()->FindByName("Direct Draw Shape"_str);
    ASSERT_NE(shape, nullptr);
    ASSERT_TRUE(shape->WallpaperIdentity().is_some());
    EXPECT_EQ(shape->WallpaperIdentity()->value, rstd::i32(42));
}

TEST(PuppetScriptParsing, JellySimpleDragsChildBoneAndReturnsToRest) {
    using namespace rstd::prelude;

    auto path = rstd::env::var("OWE_JELLY_SIMPLE_SCENE"_str);
    if (path.is_err()) GTEST_SKIP() << "set OWE_JELLY_SIMPLE_SCENE to the simple sample";

    wavsen::audio::SoundManager sound;
    auto                        loaded =
        owe::LoadScene({ .source_pkg_path = rstd::path::PathBuf::from(path->as_str()),
                         .assets_dir = rstd::path::PathBuf::from(WAYWALLEN_ASSETS_DIR ""_str) },
                       mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(loaded.is_ok());
    auto& scene = *loaded->parsed.scene;
    auto* jelly = scene.RootMut()->FindByName("jelly_simple"_str);
    ASSERT_NE(jelly, nullptr);
    auto scripts = scene.ExtensionMut<owe::script::ScriptScene>();
    ASSERT_TRUE(scripts.is_some());
    auto* pose = (**scripts).runtime().MakeFieldScript(
        R"JS(export function update() {
            const position = thisLayer.getBoneTransform(1).translation();
            return new Vec3(position.x, position.y, thisLayer.getBoneIndex('missing'));
        })JS"_str,
        "jelly-test-pose"_str,
        owe::script::FieldKind::Vec3,
        owe::Json(),
        owe::Json(),
        jelly);
    ASSERT_NE(pose, nullptr);

    owe::script::FrameInputs input;
    input.canvas_w = input.screen_w = 1920;
    input.canvas_h = input.screen_h = 1080;
    input.cursor_in_window          = true;
    input.frametime                 = 1.0f / 60.0f;
    const auto tick                 = [&] {
        input.runtime = static_cast<float>(scene.Runtime().Frame().elapsed.to_primitive());
        scene.TickNodeFieldAnimations();
        owe::script::TickSceneScripts(scene, input);
        scene.PassFrameTime(input.frametime);
    };
    tick();
    ASSERT_TRUE(pose->last_value().is_Vec3());
    const auto rest = pose->last_value().as_Vec3().value;
    EXPECT_EQ(rest.z, -1.0);
    input.cursor_x           = static_cast<float>((rest.x + 1.0) / 1920.0);
    input.cursor_y           = 1.0f - static_cast<float>(rest.y / 1080.0);
    input.mouse_buttons_down = input.mouse_buttons_pressed = 1;
    tick();
    input.mouse_buttons_pressed = 0;
    input.cursor_x += 80.0f / 1920.0f;
    tick();
    EXPECT_NEAR(pose->last_value().as_Vec3().value.x, rest.x + 80.0, 1.0);
    input.mouse_buttons_down     = 0;
    input.mouse_buttons_released = 1;
    tick();
    input.mouse_buttons_released = 0;
    for (int i = 0; i < 180; ++i) tick();
    EXPECT_NEAR(pose->last_value().as_Vec3().value.x, rest.x, 0.01);
}

TEST(PuppetScriptParsing, JellyTutorialDragsBoneZeroAndPlaysReleaseAnimation) {
    using namespace rstd::prelude;
    auto path = rstd::env::var("OWE_JELLY_TUTORIAL_SCENE"_str);
    if (path.is_err()) GTEST_SKIP() << "set OWE_JELLY_TUTORIAL_SCENE to the advanced sample";

    wavsen::audio::SoundManager sound;
    auto                        loaded =
        owe::LoadScene({ .source_pkg_path = rstd::path::PathBuf::from(path->as_str()),
                         .assets_dir = rstd::path::PathBuf::from(WAYWALLEN_ASSETS_DIR ""_str) },
                       mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(loaded.is_ok());
    auto& scene   = *loaded->parsed.scene;
    auto* jelly   = scene.RootMut()->FindByName("jelly_sheet_001"_str);
    auto* loop    = scene.RootMut()->FindByName("stretchloop"_str);
    auto* release = scene.RootMut()->FindByName("stretchend"_str);
    ASSERT_NE(jelly, nullptr);
    ASSERT_NE(loop, nullptr);
    ASSERT_NE(release, nullptr);
    auto scripts = scene.ExtensionMut<owe::script::ScriptScene>();
    ASSERT_TRUE(scripts.is_some());
    auto* pose = (**scripts).runtime().MakeFieldScript(
        R"JS(export function update() {
            return new Vec3(thisLayer.getBoneTransform(0).translation().x,
                            thisLayer.getBoneTransform(1).translation().x,
                            thisLayer.getBoneCount());
        })JS"_str,
        "jelly-test-pose"_str,
        owe::script::FieldKind::Vec3,
        owe::Json(),
        owe::Json(),
        jelly);
    ASSERT_NE(pose, nullptr);

    owe::script::FrameInputs input;
    input.canvas_w = input.screen_w = 1920;
    input.canvas_h = input.screen_h = 1080;
    input.cursor_in_window          = true;
    input.frametime                 = 1.0f / 60.0f;
    const auto tick                 = [&] {
        input.runtime = static_cast<float>(scene.Runtime().Frame().elapsed.to_primitive());
        scene.TickNodeFieldAnimations();
        owe::script::TickSceneScripts(scene, input);
        scene.PassFrameTime(input.frametime);
    };
    tick();
    ASSERT_TRUE(pose->last_value().is_Vec3());
    const auto rest = pose->last_value().as_Vec3().value;
    EXPECT_EQ(rest.z, 13.0);
    EXPECT_NEAR(rest.x, 825.0, 1.0);
    EXPECT_FALSE(jelly->TexAnim().playing);

    input.cursor_x           = static_cast<float>(rest.x / 1920.0);
    input.cursor_y           = 1.0f - 491.3f / 1080.0f;
    input.mouse_buttons_down = input.mouse_buttons_pressed = 1;
    tick();
    EXPECT_TRUE(loop->IsPlaying());
    input.mouse_buttons_pressed = 0;
    input.cursor_x += 120.0f / 1920.0f;
    tick();
    EXPECT_EQ(jelly->TexAnim().current_frame, 2);
    EXPECT_NEAR(pose->last_value().as_Vec3().value.x, rest.x + 120.0, 1.0);

    input.mouse_buttons_down     = 0;
    input.mouse_buttons_released = 1;
    input.cursor_x               = 0.72f;
    tick();
    EXPECT_FALSE(loop->IsPlaying());
    EXPECT_TRUE(release->IsPlaying());
    EXPECT_EQ(jelly->TexAnim().current_frame, 0);
    EXPECT_GT(pose->last_value().as_Vec3().value.x, rest.x);
    input.mouse_buttons_released = 0;
    bool neighboring_bone_moved  = false;
    bool bounced                 = false;
    for (int i = 0; i < 180; ++i) {
        tick();
        neighboring_bone_moved |= std::abs(pose->last_value().as_Vec3().value.y - rest.y) > 0.1;
        bounced |= jelly->Scale().x() < 1.35f;
    }
    EXPECT_TRUE(neighboring_bone_moved);
    EXPECT_TRUE(bounced);
    EXPECT_NEAR(pose->last_value().as_Vec3().value.x, rest.x, 0.01);
    EXPECT_NEAR(pose->last_value().as_Vec3().value.y, rest.y, 0.01);
}

TEST(PuppetScriptParsing, VisibilityScriptsInitializeTheirOwnPlayback) {
    const auto pkg_path =
        std::filesystem::path(WAYWALLEN_WORKSHOP_DIR) / "3462491575" / "scene.pkg";
    if (! std::filesystem::exists(pkg_path)) GTEST_SKIP() << "workshop 3462491575 is not available";
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
            "objects": [
                {"id": 1, "name": "First", "image": "models/身体.json",
                 "animationlayers": [{"id": 101, "animation": 3835, "name": "Offset",
                    "visible": {"user": "breath", "value": true, "scriptproperties": {"offset": 0.8},
                    "script": "export var scriptProperties = createScriptProperties().addSlider({name:'offset', value:0}).finish(); export function init(value) { if (thisObject === thisLayer || value !== false || thisObject.visible !== false) throw new Error('unexpected animation layer state'); const animation = 'addEndedCallback' in thisObject ? thisObject : thisObject.getAnimation(); animation.play(); animation.setFrame(animation.frameCount * scriptProperties.offset); } export function update(value) { return value; }"}}]},
                {"id": 2, "name": "Second", "image": "models/身体.json",
                 "animationlayers": [{"id": 201, "animation": 3835, "name": "Offset",
                    "visible": {"value": false, "scriptproperties": {"offset": 0.36},
                    "script": "export var scriptProperties = createScriptProperties().addSlider({name:'offset', value:0}).finish(); export function init(value) { const animation = thisObject.getAnimation(); animation.play(); animation.setFrame(animation.frameCount * scriptProperties.offset); return true; }"}}]}
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto pkg =
        owe::fs::WPPkgFs::open(owe::fs::Path(rstd::cppstd::as_str(pkg_path.string()).unwrap()));
    ASSERT_TRUE(pkg.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, std::move(assets).unwrap_unchecked()).is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, pkg->mount_handle()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        properties = rstd::json::Map::make();
    properties.insert("breath"_Str, rstd::into<owe::Json>(false));
    auto parsed = parser.Parse(
        "puppet-script"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)),
        { .user_properties = Some(rstd::ref<rstd::json::Map>::from_raw_parts(&properties)) });
    ASSERT_TRUE(parsed.is_ok());
    auto scene  = rstd::move(parsed).unwrap();
    auto first  = scene.scene->RootMut()->FindByName("First"_str);
    auto second = scene.scene->RootMut()->FindByName("Second"_str);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    auto first_playback  = first->NamedAnimation("Offset"_str);
    auto second_playback = second->NamedAnimation("Offset"_str);
    ASSERT_TRUE(first_playback.is_some());
    ASSERT_TRUE(second_playback.is_some());
    EXPECT_EQ((*first_playback)->Frame(), rstd::i32(96));
    EXPECT_EQ((*second_playback)->Frame(), rstd::i32(43));
    EXPECT_NEAR((*second_playback)->Sample().current, 43.2f, 0.0001f);
    EXPECT_NE((*first_playback).as_ptr(), (*second_playback).as_ptr());
    auto layer = first->AnimationLayer("Offset"_str);
    ASSERT_TRUE(layer.is_some());
    EXPECT_FALSE((*layer)->Visible());
    for (bool visible : { true, false }) {
        (void)owe::SceneUserPropertyApplier::Apply(
            *scene.scene, "breath"_str, rstd::into<owe::Json>(visible));
        owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
        EXPECT_EQ((*layer)->Visible(), visible);
    }
}

TEST(SceneLayerVisibility, ReturnedBooleansSelectOneLayout) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection":{"width":128,"height":128}},
        "objects": [
            {"id":1,"name":"both","image":"models/util/solidlayer.json","size":"16 16",
             "visible":{"value":true,"script":"export function update() { return engine.userProperties.day && engine.userProperties.clock; }"}},
            {"id":2,"name":"day","image":"models/util/solidlayer.json","size":"16 16",
             "visible":{"value":true,"script":"export function update() { return engine.userProperties.day && !engine.userProperties.clock; }"}},
            {"id":3,"name":"clock","image":"models/util/solidlayer.json","size":"16 16",
             "visible":{"value":true,"script":"export function update() { return !engine.userProperties.day && engine.userProperties.clock; }"}},
            {"id":4,"name":"neither","image":"models/util/solidlayer.json","size":"16 16",
             "visible":{"value":true,"script":"export function update() { return !engine.userProperties.day && !engine.userProperties.clock; }"}}
        ]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    owe::fs::VFS vfs;
    auto         assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("layer-visibility"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed.is_ok());
    auto                     scene = rstd::move(parsed).unwrap();
    const array<ref<str>, 4> names { "both"_str, "day"_str, "clock"_str, "neither"_str };
    for (bool day : { true, false, true }) {
        for (bool clock : { true, false, true }) {
            owe::script::SetSceneUserProperty(*scene.scene, "day"_str, rstd::into<owe::Json>(day));
            owe::script::SetSceneUserProperty(
                *scene.scene, "clock"_str, rstd::into<owe::Json>(clock));
            owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
            const array<bool, 4> expected {
                day && clock, day && ! clock, ! day && clock, ! day && ! clock
            };
            for (usize index {}; index < names.len(); ++index) {
                auto* node = scene.scene->RootMut()->FindByName(names[index]);
                ASSERT_NE(node, nullptr);
                EXPECT_EQ(node->Visible(), expected[index]);
                EXPECT_EQ(scene.scene->IsLayerVisibilityElidable(
                              owe::WallpaperLayerId { .value = i32(index.to_primitive() + 1) }),
                          ! expected[index]);
            }
        }
    }
}

TEST(SceneLayerVisibility, EmptyAndInvalidReturnsPreservePropertyWrites) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {}, "general": {}, "objects": [
            {"id":1,"name":"undefined","visible":{"value":true,"script":"export function update() { thisLayer.visible = false; }"}},
            {"id":2,"name":"null","visible":{"value":true,"script":"export function update() { thisLayer.visible = false; return null; }"}},
            {"id":3,"name":"invalid","visible":{"value":false,"script":"export function update() { return 'visible'; }"}},
            {"id":4,"name":"init","visible":{"value":true,"script":"export function init() { thisLayer.visible = false; }"}}
        ]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    owe::fs::VFS                vfs;
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("visibility-return"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    for (int frame = 0; frame < 2; ++frame) {
        owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
        for (auto name : { "undefined"_str, "null"_str, "invalid"_str, "init"_str }) {
            auto* node = scene.scene->RootMut()->FindByName(name);
            ASSERT_NE(node, nullptr);
            EXPECT_FALSE(node->Visible()) << rstd::cppstd::as_string_view(name);
        }
    }
}

TEST(ImageEffectVisibility, InvalidScriptReturnPreservesUserBinding) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection": {"width": 128, "height": 128}},
        "objects": [{
            "id": 1, "name": "image", "image": "models/util/solidlayer.json",
            "origin": "64 64 0", "size": "128 128", "scale": "1 1 1",
            "effects": [{"file": "effects/tint/effect.json", "visible": {
                "value": false, "user": "filter",
                "script": "export function update() { return '2026-11-11'; }"
            }}]
        }]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets_path =
        rstd::path::PathBuf::from(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap());
    if (rstd::fs::metadata(assets_path.as_path()).is_err()) {
        assets_path = rstd::path::PathBuf::from("../assets"_str);
    }
    auto assets = owe::fs::make_physical_fs(assets_path.as_path());
    ASSERT_TRUE(assets.is_ok());
    auto effects_path = assets_path.join(owe::fs::Path("effects/tint"_str));
    auto effects      = owe::fs::make_physical_fs(effects_path.as_path());
    ASSERT_TRUE(effects.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(effects).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("effect-visibility"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto  scene = rstd::move(parsed).unwrap();
    auto* node  = scene.scene->RootMut()->FindByName("image"_str);
    ASSERT_NE(node, nullptr);
    ASSERT_TRUE(node->HasLayer());
    auto& layer = node->Layer();
    ASSERT_EQ(layer->EffectCount(), usize(1));
    auto& effect = layer->GetEffect(usize());
    EXPECT_FALSE(effect->runtime_visible);
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    EXPECT_FALSE(effect->runtime_visible);
    for (bool visible : { true, false, true }) {
        EXPECT_TRUE(scene.scene->ApplyUserImageEffectVisibilityBindings(
            "filter"_str, rstd::into<owe::Json>(visible)));
        EXPECT_EQ(effect->runtime_visible, visible);
        owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
        EXPECT_EQ(effect->runtime_visible, visible);
    }
}

TEST(ImageGeometryParsing, PaddedSpriteAtlasesUseFrameLocalUvs) {
    using namespace rstd::prelude;
    auto dino_assets =
        owe::fs::make_physical_fs(owe::fs::Path(WAYWALLEN_DEFAULTPROJECT_DIR "/dino_run"_str));
    if (dino_assets.is_err()) GTEST_SKIP() << "default Dino Run project is not available";
    auto assets = owe::fs::make_physical_fs(owe::fs::Path(WAYWALLEN_ASSETS_DIR ""_str));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(dino_assets).unwrap()).is_ok());

    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {"orthogonalprojection": {"width": 1280, "height": 720}},
            "objects": [
                {"id": 1, "name": "Doux", "image": "models/doux_walk.json"},
                {"id": 2, "name": "Mort", "image": "models/mort_walk.json"},
                {"id": 3, "name": "Tard", "image": "models/tard_walk.json"},
                {"id": 4, "name": "Background", "image": "models/bg1_3.json"}
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("dino-sprite-uv"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    for (ref<str> name : { "Doux"_str, "Mort"_str, "Tard"_str, "Background"_str }) {
        auto* node = scene.scene->RootMut()->FindByName(name);
        ASSERT_NE(node, nullptr);
        auto* mesh = node->Mesh();
        ASSERT_NE(mesh, nullptr);
        const auto& vertices = mesh->GetVertexArray(usize());
        ASSERT_EQ(vertices.VertexCount(), usize(4));
        auto uv = vertices.AttributeOffset(owe::VAttr::TexCoord.name);
        ASSERT_TRUE(uv.is_some());
        const auto  offset   = *uv / usize(sizeof(float)) + usize(3) * vertices.OneSize();
        const auto* data     = vertices.Data() + offset.to_primitive();
        const bool  is_atlas = name != "Background"_str;
        EXPECT_FLOAT_EQ(data[0], is_atlas ? 1.0f : 544.0f / 1024.0f);
        EXPECT_FLOAT_EQ(data[1], is_atlas ? 1.0f : 160.0f / 256.0f);
    }
}

TEST(ImageAlignmentParsing, DisabledEffectsPreserveSourceDrawAnchor) {
    using namespace rstd::prelude;
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto effects = owe::fs::make_physical_fs(owe::fs::Path(
        rstd::format("{}/effects/tint", rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap())
            .as_str()));
    ASSERT_TRUE(effects.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(effects).unwrap()).is_ok());
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {"orthogonalprojection": {"width": 8192, "height": 2576}},
            "objects": [{
                "id": 49, "name": "Clock housing", "image": "models/util/solidlayer.json",
                "origin": "5070 2127 0", "size": "296 118", "scale": "3.5 3.5 3.5",
                "alignment": "bottom",
                "effects": [{"file": "effects/tint/effect.json", "visible": false}]
            }]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("image-alignment"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto  scene = rstd::move(parsed).unwrap();
    auto* node  = scene.scene->RootMut()->FindByName("Clock housing"_str);
    ASSERT_NE(node, nullptr);
    ASSERT_TRUE(node->HasLayer());
    auto& layer = node->Layer();
    ASSERT_EQ(layer->EffectCount(), usize(1));
    auto& effect = layer->GetEffect(usize());
    node->UpdateTrans();
    auto bottom = [&](const owe::SceneMesh& mesh) {
        const auto& vertices = mesh.GetVertexArray(usize());
        const auto  offset =
            vertices.AttributeOffset(owe::VAttr::Position.name).unwrap() / usize(sizeof(float));
        const auto*           data = vertices.Data() + (offset + vertices.OneSize()).to_primitive();
        const Eigen::Vector4d point { data[0], data[1], data[2], 1.0 };
        return (node->ModelTrans() * node->GeometryTransform() * mesh.GeometryTransform() * point)
            .y();
    };
    for (bool enabled : { false, true, false, true, false }) {
        layer->SetEffectRuntimeVisible(*effect, enabled);
        const bool intermediate = layer->RequiresIntermediateTarget();
        EXPECT_EQ(intermediate, enabled);
        layer->ConfigureSourceDraw(intermediate);
        EXPECT_NEAR(bottom(*node->Mesh()), enabled ? 1920.5 : 2127.0, 1e-5);
        if (enabled) {
            layer->ResolveEffect(*scene.scene->DefaultEffectMesh(), "effect"_str);
            EXPECT_NEAR(bottom(layer->FinalMesh()), 2127.0, 1e-5);
        }
        EXPECT_FLOAT_EQ(node->Translate().y(), 2127.0f);
    }
}

TEST(PuppetLightingParsing, EffectCompositeDoesNotRelightSource) {
    using namespace rstd::prelude;
    auto path = rstd::format("{}/3229704729/scene.pkg",
                             rstd::cppstd::as_str(WAYWALLEN_WORKSHOP_DIR).unwrap());
    auto pkg  = owe::fs::WPPkgFs::open(owe::fs::Path(path.as_str()));
    if (pkg.is_err()) GTEST_SKIP() << "workshop 3229704729 is not available";
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, pkg->mount_handle()).is_ok());
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {"orthogonalprojection": {"width": 2560, "height": 1440},
                        "ambientcolor": "1 1 1", "lightconfig": {"directional": 1}},
            "objects": [
                {"id": 1, "name": "Direct", "image": "models/Waves.json",
                 "size": "2560 1440", "perspective": true},
                {"id": 2, "name": "Effect", "image": "models/Waves.json",
                 "size": "2560 1440", "perspective": true, "colorBlendMode": 31,
                 "effects": [{"file": "effects/opacity/effect.json", "visible": true}]}
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("puppet-lighting"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene        = rstd::move(parsed).unwrap();
    auto has_lighting = [](const owe::SceneMaterial& material) {
        if (! material.customShader.shader) return false;
        for (const auto& block : (*material.customShader.shader)->uniform_blocks) {
            if (block.name == "ww_SceneLightingUniforms"_str) return true;
        }
        return false;
    };
    for (auto name : { "Direct"_str, "Effect"_str }) {
        auto* node = scene.scene->RootMut()->FindByName(name);
        ASSERT_NE(node, nullptr);
        ASSERT_NE(node->Mesh(), nullptr);
        ASSERT_NE(node->Mesh()->Material(), nullptr);
        EXPECT_TRUE(has_lighting(*node->Mesh()->Material()));
        if (name == "Direct"_str) {
            EXPECT_FALSE(node->HasLayer());
            continue;
        }
        ASSERT_TRUE(node->HasLayer());
        auto& layer = node->Layer();
        layer->ResolveEffect(*scene.scene->DefaultEffectMesh(), "effect"_str);
        ASSERT_FALSE(layer->ResolvedEffects().is_empty());
        auto* effect = layer->ResolvedEffects().last().unwrap().get();
        ASSERT_FALSE(effect->Nodes().is_empty());
        auto* mesh = effect->Nodes().last().unwrap().get()->sceneNode->Mesh();
        ASSERT_NE(mesh, nullptr);
        ASSERT_NE(mesh->Material(), nullptr);
        EXPECT_FALSE(has_lighting(*mesh->Material()));
        EXPECT_EQ(mesh->Material()->Pipeline().blend_mode, owe::BlendMode::Additive);
    }
}

TEST(PuppetMaskParsing, ImageAndEffectMasksCullBackFaces) {
    using namespace rstd::prelude;
    auto path = rstd::format("{}/3493636545/scene.pkg",
                             rstd::cppstd::as_str(WAYWALLEN_WORKSHOP_DIR).unwrap());
    auto pkg  = owe::fs::WPPkgFs::open(owe::fs::Path(path.as_str()));
    if (pkg.is_err()) GTEST_SKIP() << "workshop 3493636545 is not available";
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, pkg->mount_handle()).is_ok());
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
            "objects": [
                {"id": 1, "name": "Direct", "image": "models/图层 1.json",
                 "size": "442 347"},
                {"id": 2, "name": "Effect", "image": "models/图层 1.json",
                 "size": "442 347",
                 "effects": [{"file": "effects/opacity/effect.json", "visible": true}]}
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("puppet-mask"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    for (ref<str> name : { "Direct"_str, "Effect"_str }) {
        auto* node = scene.scene->RootMut()->FindByName(name);
        ASSERT_NE(node, nullptr);
        auto* mesh = node->Mesh();
        if (name == "Effect"_str) {
            ASSERT_TRUE(node->HasLayer());
            auto& layer = node->Layer();
            layer->ResolveEffect(*scene.scene->DefaultEffectMesh(), "effect"_str);
            ASSERT_FALSE(layer->ResolvedEffects().is_empty());
            auto* effect = layer->ResolvedEffects().last().unwrap().get();
            ASSERT_FALSE(effect->Nodes().is_empty());
            mesh = effect->Nodes().last().unwrap().get()->sceneNode->Mesh();
        }
        ASSERT_NE(mesh, nullptr);
        ASSERT_NE(mesh->Material(), nullptr);
        EXPECT_EQ(mesh->Material()->Pipeline().cull_mode, owe::CullMode::Back);
        usize masks {};
        for (const auto& submesh : mesh->Submeshes()) {
            if (submesh.output_override != "_rt_puppet_mask"_str) continue;
            ++masks;
            const auto slot = rstd::as_cast<usize>(submesh.material_slot);
            ASSERT_LT(slot, mesh->MaterialSlots().len());
            const auto& material = mesh->MaterialSlots()[slot];
            ASSERT_TRUE(material);
            EXPECT_EQ(material->Pipeline().cull_mode, owe::CullMode::Back);
        }
        EXPECT_EQ(masks, usize(2));
    }
}

TEST(PuppetUvParsing, ImageAndEffectMasksUseTheirBoundTextureSpace) {
    using namespace rstd::prelude;
    auto path = rstd::format("{}/3493636545/scene.pkg",
                             rstd::cppstd::as_str(WAYWALLEN_WORKSHOP_DIR).unwrap());
    auto pkg  = owe::fs::WPPkgFs::open(owe::fs::Path(path.as_str()));
    if (pkg.is_err()) GTEST_SKIP() << "workshop 3493636545 is not available";
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, pkg->mount_handle()).is_ok());
    auto padded_path = rstd::format("{}/3757177441/scene.pkg",
                                    rstd::cppstd::as_str(WAYWALLEN_WORKSHOP_DIR).unwrap());
    auto padded_pkg  = owe::fs::WPPkgFs::open(owe::fs::Path(padded_path.as_str()));
    if (padded_pkg.is_err()) GTEST_SKIP() << "workshop 3757177441 is not available";
    ASSERT_TRUE(vfs.mount("/assets"_str, padded_pkg->mount_handle()).is_ok());
    auto effect_assets = owe::fs::make_physical_fs(owe::fs::Path(
        rstd::format("{}/effects/scroll", rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap())
            .as_str()));
    ASSERT_TRUE(effect_assets.is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(effect_assets).unwrap()).is_ok());
    auto temporary = rstd::fs::TempDir::make("owe-puppet-uv"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("direct.json"_str).as_path(),
            R"({"autosize":true,"material":"materials/睫毛.json","puppet":"models/图层 1_puppet.mdl"})"_bytes)
            .is_ok());
    ASSERT_TRUE(
        rstd::fs::write(
            root.join("unpadded.json"_str).as_path(),
            R"({"autosize":true,"nopadding":true,"material":"materials/睫毛.json","puppet":"models/图层 1_puppet.mdl"})"_bytes)
            .is_ok());
    auto mount = owe::fs::make_physical_fs(temporary.path());
    ASSERT_TRUE(mount.is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(mount).unwrap()).is_ok());
    owe::Mdl mdl;
    ASSERT_TRUE(owe::MdlParser::Parse("models/图层 1_puppet.mdl"_str, vfs, mdl));
    ASSERT_FALSE(mdl.meshes.is_empty());
    const auto& source = mdl.meshes[usize()];
    ASSERT_FALSE(source.masks.is_empty());

    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
            "objects": [
                {"id": 1, "name": "Direct", "image": "direct.json"},
                {"id": 2, "name": "Unpadded", "image": "unpadded.json"},
                {"id": 3, "name": "Effect", "image": "direct.json",
                 "effects": [{"file": "effects/scroll/effect.json", "visible": true}]}
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("puppet-uv"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
                     mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    for (ref<str> name : { "Direct"_str, "Unpadded"_str, "Effect"_str }) {
        auto* node = scene.scene->RootMut()->FindByName(name);
        ASSERT_NE(node, nullptr);
        owe::SceneMesh* mesh = node->Mesh();
        if (name == "Effect"_str) {
            ASSERT_TRUE(node->HasLayer());
            auto& layer = node->Layer();
            layer->ResolveEffect(*scene.scene->DefaultEffectMesh(), "effect"_str);
            ASSERT_FALSE(layer->ResolvedEffects().is_empty());
            auto* effect = layer->ResolvedEffects().last().unwrap().get();
            ASSERT_FALSE(effect->Nodes().is_empty());
            mesh = effect->Nodes().last().unwrap().get()->sceneNode->Mesh();
        }
        ASSERT_NE(mesh, nullptr);
        const auto batches = owe::MdlParser::BuildMaskedDrawBatches(source);
        ASSERT_EQ(mesh->Submeshes().len(), batches.len());
        array<float, 2> scale { 1.0f, 1.0f };
        if (name == "Direct"_str) {
            auto resolution =
                mesh->Material()->customShader.constValues.get("g_Texture0Resolution"_str);
            ASSERT_TRUE(resolution.is_some());
            const auto& value = **resolution;
            scale = { value[usize(2)] / value[usize()], value[usize(3)] / value[usize(1)] };
            EXPECT_TRUE(scale[usize()] != 1.0f || scale[usize(1)] != 1.0f);
        }
        for (usize i {}; i < mesh->Submeshes().len(); ++i) {
            const auto* geometry = mesh->GeometrySubmesh(rstd::as_cast<u32>(i));
            ASSERT_NE(geometry, nullptr);
            EXPECT_EQ(geometry, mesh->GeometrySubmesh(u32()));
            ASSERT_EQ(geometry->vertex_arrays.len(), usize(1));
            const auto& vertices = geometry->vertex_arrays[usize()];
            const auto  uv =
                vertices.AttributeOffset(owe::VAttr::TexCoord.name).unwrap() / usize(sizeof(float));
            EXPECT_FLOAT_EQ(vertices.Data()[uv.to_primitive()],
                            source.texcoords[usize()][usize()] * scale[usize()]);
            EXPECT_FLOAT_EQ(vertices.Data()[uv.to_primitive() + 1],
                            source.texcoords[usize()][usize(1)] * scale[usize(1)]);
        }
    }
}

TEST(TextColorBlendParsing, PreservesOverlayAdditiveAndDirectModes) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
            "objects": [
                {"id": 11, "name": "Overlay", "text": "12:34",
                 "font": "systemfont_DejaVu Sans", "pointsize": 96, "colorBlendMode": 11},
                {"id": 31, "name": "Additive", "text": "12:34",
                 "font": "systemfont_DejaVu Sans", "pointsize": 96, "colorBlendMode": 31},
                {"id": 1, "name": "Direct", "text": "12:34",
                 "font": "systemfont_DejaVu Sans", "pointsize": 96}
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, std::move(assets).unwrap_unchecked()).is_ok());
    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "text-color-blend"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene   = rstd::move(parsed).unwrap();
    auto overlay = scene.scene->RootMut()->FindByName("Overlay"_str);
    ASSERT_NE(overlay, nullptr);
    ASSERT_NE(overlay->Mesh(), nullptr);
    auto* material = overlay->Mesh()->Material();
    ASSERT_NE(material, nullptr);
    ASSERT_TRUE(material->customShader.variant.is_some());
    EXPECT_EQ(
        *material->customShader.variant->Description().input_combos.get("BLENDMODE"_str).unwrap(),
        "11"_str);
    EXPECT_EQ(material->Pipeline().blend_mode, owe::BlendMode::Translucent);
    EXPECT_FALSE(material->Pipeline().depth_test);
    auto additive = scene.scene->RootMut()->FindByName("Additive"_str);
    ASSERT_NE(additive, nullptr);
    ASSERT_NE(additive->Mesh(), nullptr);
    ASSERT_NE(additive->Mesh()->Material(), nullptr);
    EXPECT_EQ(additive->Mesh()->Material()->Pipeline().blend_mode, owe::BlendMode::Additive);
    auto direct = scene.scene->RootMut()->FindByName("Direct"_str);
    ASSERT_NE(direct, nullptr);
    ASSERT_NE(direct->Mesh(), nullptr);
    ASSERT_NE(direct->Mesh()->Material(), nullptr);
    EXPECT_EQ(direct->Mesh()->Material()->name, "text"_str);
    EXPECT_FALSE(direct->Mesh()->Material()->Pipeline().depth_test);
}

TEST(TextDepthParsing, PerspectiveTextReadsDepthOnlyWhenDrawnIntoScene) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {"eye":"0 0 5"},
            "general": {"orthogonalprojection":null},
            "objects": [
                {"id": 1, "name": "Direct", "text": "Direct",
                 "font": "systemfont_DejaVu Sans", "pointsize": 24},
                {"id": 2, "name": "Scrolled", "text": "Scrolled",
                 "font": "systemfont_DejaVu Sans", "pointsize": 24,
                 "effects":[{"id":3,"file":"effects/scroll/effect.json","visible":true}]}
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap_unchecked()).is_ok());
    wavsen::audio::SoundManager sound;
    auto                        parsed = owe::SceneParser().Parse(
        "text-depth"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed.is_ok());
    auto root = parsed->scene->RootMut();
    for (auto name : { "Direct"_str, "Scrolled"_str }) {
        auto* node = root->FindByName(name);
        ASSERT_NE(node, nullptr);
        ASSERT_NE(node->Mesh(), nullptr);
        auto* material = node->Mesh()->Material();
        ASSERT_NE(material, nullptr);
        EXPECT_TRUE(material->Pipeline().depth_test);
        EXPECT_FALSE(material->Pipeline().depth_write);
        EXPECT_EQ(material->Pipeline().depth_compare, owe::CompareOp::Less);
        EXPECT_EQ(material->Pipeline().cull_mode, owe::CullMode::None);
    }
    bool found_glyph_source = false;
    for (const auto& child : root->GetChildren()) {
        if (! child->HasLayer() || ! child->Mesh() || ! child->Mesh()->Material() ||
            child->Mesh()->Material()->name != "text"_str)
            continue;
        EXPECT_FALSE(child->Mesh()->Material()->Pipeline().depth_test);
        EXPECT_FALSE(child->Mesh()->Material()->Pipeline().depth_write);
        EXPECT_FALSE(child->Layer()->FinalDepthTest());
        found_glyph_source = true;
    }
    EXPECT_TRUE(found_glyph_source);
}

TEST(ImageColorBlendParsing, LinearDodgeUsesAdditiveAttachmentOwner) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
            "objects": [{
                "id": 31,
                "name": "Linear Dodge",
                "image": "models/util/fullscreenlayer.json",
                "colorBlendMode": 31,
                "visible": true
            }]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());

    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, std::move(assets).unwrap_unchecked()).is_ok());

    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "linear-dodge-owner"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(parsed.is_ok());

    auto scene = rstd::move(parsed).unwrap();
    auto node  = scene.scene->RootMut()->FindByName("Linear Dodge"_str);
    ASSERT_NE(node, nullptr);
    ASSERT_NE(node->Mesh(), nullptr);
    ASSERT_NE(node->Mesh()->Material(), nullptr);
    EXPECT_EQ(node->Mesh()->Material()->Pipeline().blend_mode, owe::BlendMode::Additive);
    ASSERT_TRUE(node->Mesh()->Material()->customShader.variant.is_some());
    EXPECT_EQ(*node->Mesh()
                   ->Material()
                   ->customShader.variant->Description()
                   .input_combos.get("SCENE_ORTHO"_str)
                   .unwrap(),
              "1"_str);
    EXPECT_EQ(*node->Mesh()
                   ->Material()
                   ->customShader.variant->Description()
                   .input_combos.get("OWE_IMAGE_LAYER"_str)
                   .unwrap(),
              "1"_str);
}

TEST(ImageColorBlendParsing, EffectLayerPreservesLinearDodgeAttachmentOwner) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
            "objects": [{
                "id": 31,
                "name": "Linear Dodge Effect",
                "image": "models/util/solidlayer.json",
                "colorBlendMode": 31,
                "effects": [{
                    "file": "effects/scroll/effect.json",
                    "visible": true
                }],
                "visible": true
            }]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());

    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, std::move(assets).unwrap_unchecked()).is_ok());

    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "linear-dodge-effect-owner"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(parsed.is_ok());

    auto scene = rstd::move(parsed).unwrap();
    auto node  = scene.scene->RootMut()->FindByName("Linear Dodge Effect"_str);
    ASSERT_NE(node, nullptr);
    ASSERT_TRUE(node->HasLayer());

    auto& layer = node->Layer();
    layer->ResolveEffect(*scene.scene->DefaultEffectMesh(), "effect"_str);
    ASSERT_FALSE(layer->ResolvedEffects().is_empty());
    auto* final_effect = layer->ResolvedEffects().last().unwrap().get();
    ASSERT_NE(final_effect, nullptr);
    ASSERT_FALSE(final_effect->Nodes().is_empty());
    auto* final_material =
        final_effect->Nodes().last().unwrap().get()->sceneNode->Mesh()->Material();
    ASSERT_NE(final_material, nullptr);
    EXPECT_EQ(final_material->Pipeline().blend_mode, owe::BlendMode::Additive);
    auto target_key = scene.scene->NodeResourceKey(node->Identity(), "layer_composite"_str);
    ASSERT_TRUE(scene.scene->RenderTarget(target_key.as_str()).is_some());
    rstd::array<owe::SceneNodeId, 1> owners { node->Identity() };
    EXPECT_TRUE(scene.scene->RemoveNodeRenderTargets(owners.as_slice()) > rstd::usize());
    EXPECT_TRUE(scene.scene->RenderTarget(target_key.as_str()).is_none());
    EXPECT_TRUE(scene.scene->RenderTarget("_rt_default"_str).is_some());
    auto camera_key = scene.scene->NodeResourceKey(node->Identity(), "layer_camera"_str);
    auto camera     = scene.scene->CameraHandle(camera_key.as_str());
    auto active     = scene.scene->ActiveCameraHandle();
    ASSERT_TRUE(camera.is_some());
    ASSERT_TRUE(active.is_some());
    owe::UniformCameraResolver resolver((*active).clone(), scene.scene->CameraRegistry());
    EXPECT_TRUE(resolver.Resolve(*node).is_some());
    EXPECT_EQ(scene.scene->RemoveNodeCameras(owners.as_slice()).len(), rstd::usize(1));
    EXPECT_TRUE(scene.scene->Camera(camera_key.as_str()).is_none());
    EXPECT_TRUE(resolver.Resolve(*node).is_none());
    EXPECT_TRUE((*camera)->CameraSnapshot().projection.allFinite());
}

TEST(ImageColorBlendParsing, EffectCompositeDoesNotRepeatLayerModulation) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera":{},"general":{"orthogonalprojection":{"width":128,"height":128}},
        "objects":[
            {"id":1,"name":"Overlay","image":"models/util/solidlayer.json",
             "size":"64 64","color":"0 0 0","alpha":0.4,"brightness":10,
             "colorBlendMode":11,"copybackground":true,
             "effects":[{"file":"effects/scroll/effect.json","visible":true}]},
            {"id":2,"name":"Additive","image":"models/util/solidlayer.json",
             "size":"64 64","color":"0.2 0.4 0.6","alpha":0.3,"brightness":3,
             "colorBlendMode":31,"copybackground":true,
             "effects":[{"file":"effects/scroll/effect.json","visible":true}]}
        ]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document);
    auto         assets = owe::fs::make_physical_fs(
                              owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()))
                              .unwrap();
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets)));
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("effect-modulation"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed);
    auto& scene = *parsed->scene;
    for (ref<str> name : { "Overlay"_str, "Additive"_str }) {
        auto* node = scene.RootMut()->FindByName(name);
        ASSERT_NE(node, nullptr);
        ASSERT_TRUE(node->HasLayer());
        auto& layer = node->Layer();
        layer->ResolveEffect(*scene.DefaultEffectMesh(), "effect"_str);
        ASSERT_FALSE(layer->ResolvedEffects().is_empty());
        const auto* effect = layer->ResolvedEffects().last().unwrap().get();
        ASSERT_FALSE(effect->Nodes().is_empty());
        const auto* material = effect->Nodes().last().unwrap().get()->sceneNode->Mesh()->Material();
        ASSERT_NE(material, nullptr);
        for (ref<str> uniform : { "g_Color4"_str,
                                  "g_Color"_str,
                                  "g_Alpha"_str,
                                  "g_UserAlpha"_str,
                                  "g_Brightness"_str }) {
            auto value = material->customShader.constValues.get(uniform);
            ASSERT_TRUE(value);
            for (usize index {}; index < (**value).size(); ++index)
                EXPECT_FLOAT_EQ((**value)[index], 1.0f);
        }
        auto source = node->Mesh()->Material()->customShader.constValues.get("g_Color"_str);
        ASSERT_TRUE(source);
        EXPECT_FLOAT_EQ((**source)[usize()], name == "Overlay"_str ? 0.0f : 0.2f);
        EXPECT_EQ(material->Pipeline().blend_mode,
                  name == "Overlay"_str ? owe::BlendMode::Translucent : owe::BlendMode::Additive);
    }
}

TEST(ImageColorBlendParsing, ScriptReadsAuthoredLayerFields) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera":{},"general":{"orthogonalprojection":{"width":128,"height":128}},
        "objects":[{"id":1,"name":"Hidden","image":"models/util/solidlayer.json",
            "size":"64 64",
            "visible":{"value":false,"script":"export function update(value){return value;}"},
            "alpha":{"value":0.4,"script":"export function update(value){return value;}"},
            "color":{"value":"0.2 0.4 0.6","script":"export function update(value){return value;}"}}]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document);
    auto         assets = owe::fs::make_physical_fs(
                              owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()))
                              .unwrap();
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets)));
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("authored-script-fields"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed);
    auto& scene = *parsed->scene;
    auto* node  = scene.RootMut()->FindByName("Hidden"_str);
    ASSERT_NE(node, nullptr);
    EXPECT_FALSE(node->Visible());
    owe::script::TickSceneScripts(scene, owe::script::FrameInputs {});
    EXPECT_FALSE(node->Visible());
    EXPECT_TRUE(scene.IsLayerVisibilityElidable(owe::WallpaperLayerId { .value = i32(1) }));
    EXPECT_FLOAT_EQ(node->Alpha(), 0.4f);
    EXPECT_FLOAT_EQ(node->Color().x(), 0.2f);
    EXPECT_FLOAT_EQ(node->Color().y(), 0.4f);
    EXPECT_FLOAT_EQ(node->Color().z(), 0.6f);
}

TEST(ImageColorBlendParsing, UserModulationDoesNotTargetEffectComposite) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera":{},"general":{"orthogonalprojection":{"width":128,"height":128}},
        "objects":[{"id":1,"name":"Bound","image":"models/util/solidlayer.json",
            "size":"64 64","color":{"value":"0 0 0","user":"tint"},
            "alpha":{"value":0.4,"user":"fade"},"colorBlendMode":11,
            "effects":[{"file":"effects/scroll/effect.json","visible":true}]}]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document);
    auto         assets = owe::fs::make_physical_fs(
                              owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()))
                              .unwrap();
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets)));
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("bound-effect-modulation"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed);
    auto& scene = *parsed->scene;
    auto* node  = scene.RootMut()->FindByName("Bound"_str);
    ASSERT_NE(node, nullptr);
    ASSERT_TRUE(node->HasLayer());
    auto& layer = node->Layer();
    layer->ResolveEffect(*scene.DefaultEffectMesh(), "effect"_str);
    ASSERT_FALSE(layer->ResolvedEffects().is_empty());
    const auto* effect = layer->ResolvedEffects().last().unwrap().get();
    ASSERT_FALSE(effect->Nodes().is_empty());
    const auto* material = effect->Nodes().last().unwrap().get()->sceneNode->Mesh()->Material();
    ASSERT_NE(material, nullptr);
    for (const auto& binding : scene.ImageColorUserBindings("tint"_str))
        for (const auto& target : binding.materials)
            EXPECT_NE(target.as_ptr().as_raw_ptr(), material);
    for (const auto& binding : scene.ImageAlphaUserBindings("fade"_str))
        for (const auto& target : binding.materials)
            EXPECT_NE(target.as_ptr().as_raw_ptr(), material);
    auto color = owe::ParseJson(R"({"type":"color","value":"0.2 0.4 0.6"})"_str).unwrap();
    auto alpha = owe::ParseJson(R"({"type":"slider","value":0.25})"_str).unwrap();
    (void)owe::SceneUserPropertyApplier::Apply(scene, "tint"_str, color);
    (void)owe::SceneUserPropertyApplier::Apply(scene, "fade"_str, alpha);
    EXPECT_FLOAT_EQ(node->Color().x(), 0.2f);
    EXPECT_FLOAT_EQ(node->UserAlpha(), 0.25f);
    auto value = material->customShader.constValues.get("g_Color4"_str);
    ASSERT_TRUE(value);
    for (usize index {}; index < (**value).size(); ++index) EXPECT_FLOAT_EQ((**value)[index], 1.0f);
}

TEST(ModelMaterialParsing, SamplerFormatsIncludeNormalMapsAndDefaultTextures) {
    auto path = rstd::path::PathBuf::from(rstd::cppstd::as_str(WAYWALLEN_WORKSHOP_DIR).unwrap())
                    .join("3453730450/scene.pkg"_str);
    if (! rstd::fs::exists(path.as_path()).unwrap())
        GTEST_SKIP() << "workshop 3453730450 is not available";
    auto         pkg    = owe::fs::WPPkgFs::open(path.as_path()).unwrap();
    auto         assets = owe::fs::make_physical_fs(
                              owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()))
                              .unwrap();
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets)).is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, pkg.mount_handle()).is_ok());
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera": {}, "general": {"orthogonalprojection": {"width":128,"height":128}},
        "objects": [{"id":1,"name":"Moon","model":"models/model/model.mdl"}]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown)
                        .unwrap();
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser
            .Parse(
                "model-sampler-formats"_str,
                rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(document)),
                rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
                rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)))
            .unwrap();
    auto* node = parsed.scene->RootMut()->FindByName("Moon"_str);
    ASSERT_NE(node, nullptr);
    ASSERT_NE(node->Mesh(), nullptr);
    auto* material = node->Mesh()->Material();
    ASSERT_NE(material, nullptr);
    ASSERT_TRUE(material->customShader.variant.is_some());
    const auto& combos = material->customShader.variant->Description().resolved_combos;
    const rstd::array<rstd::array<rstd::ref<rstd::str>, 2>, 4> expected {
        rstd::array<rstd::ref<rstd::str>, 2> { "TEX0FORMAT"_str, "FORMAT_RGBA8888"_str },
        rstd::array<rstd::ref<rstd::str>, 2> { "TEX1FORMAT"_str, "FORMAT_RG88"_str },
        rstd::array<rstd::ref<rstd::str>, 2> { "TEX2FORMAT"_str, "FORMAT_RGBA8888"_str },
        rstd::array<rstd::ref<rstd::str>, 2> { "TEX4FORMAT"_str, "FORMAT_R8"_str },
    };
    for (auto value : expected) {
        auto format = combos.get(value[rstd::usize()]);
        ASSERT_TRUE(format.is_some());
        EXPECT_EQ(**format, value[rstd::usize(1)]);
    }
    EXPECT_FALSE(combos.contains_key("TEX3FORMAT"_str));
    EXPECT_EQ(material->textures[rstd::usize(4)], "gradient/gradient_toon_smooth"_str);
}

TEST(ModelMaterialParsing, DepthCompareFollowsSceneCameras) {
    using namespace rstd::prelude;
    auto path = rstd::path::PathBuf::from(rstd::cppstd::as_str(WAYWALLEN_WORKSHOP_DIR).unwrap())
                    .join("3229704729/scene.pkg"_str);
    if (! rstd::fs::exists(path.as_path()).unwrap())
        GTEST_SKIP() << "workshop 3229704729 is not available";
    auto         pkg    = owe::fs::WPPkgFs::open(path.as_path()).unwrap();
    auto         assets = owe::fs::make_physical_fs(
                              owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()))
                              .unwrap();
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets)).is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, pkg.mount_handle()).is_ok());
    for (bool orthographic : { true, false }) {
        auto document = owe::wpscene::ParseSceneDocumentJson(R"({
            "camera": {},
            "general": {"orthogonalprojection":{"width":2560,"height":1440}},
            "objects": [
                {"id":1,"name":"Perspective","perspective":true,
                 "model":"models/uploads_files_780645_Fishing_Ship_Asset/uploads_files_780645_Fishing_Ship_Asset.mdl"},
                {"id":2,"name":"Default","perspective":false,
                 "model":"models/uploads_files_780645_Fishing_Ship_Asset/uploads_files_780645_Fishing_Ship_Asset.mdl"}]
        })"_str,
                                                             owe::wpscene::kSceneVersionUnknown)
                            .unwrap();
        document.metadata.general.isOrtho = orthographic;
        wavsen::audio::SoundManager sound;
        owe::SceneParser            parser;
        auto parsed = parser
                          .Parse("model-depth-policy"_str,
                                 ref<owe::wpscene::SceneDocument>::from_raw_parts(&document),
                                 mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                                 mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound))
                          .unwrap();
        for (auto name : { "Perspective"_str, "Default"_str }) {
            auto* node = parsed.scene->RootMut()->FindByName(name);
            ASSERT_NE(node, nullptr);
            ASSERT_NE(node->Mesh(), nullptr);
            ASSERT_FALSE(node->Mesh()->MaterialSlots().is_empty());
            const auto expected =
                orthographic ? owe::CompareOp::Greater : owe::CompareOp::LessEqual;
            for (const auto& material : node->Mesh()->MaterialSlots()) {
                ASSERT_TRUE(material);
                EXPECT_EQ(material->Pipeline().depth_compare, expected);
            }
        }
        if (orthographic) {
            auto                  camera = parsed.scene->CameraHandle("global"_str).unwrap();
            const auto            view_projection = camera->GetViewProjectionMatrix();
            const Eigen::Vector4d coral = view_projection * Eigen::Vector4d(1280, 720, -280, 1);
            EXPECT_NEAR(coral.z() / coral.w(), 0.43, 1e-6);
            EXPECT_GT(view_projection(2, 2), 0.0);
        }
    }
}

TEST(ModelMaterialParsing, OpaqueSubmeshesPrecedeBlendedSubmeshes) {
    const auto path =
        rstd::path::PathBuf::from(rstd::cppstd::as_str(WAYWALLEN_WORKSHOP_DIR).unwrap())
            .join("3047596375/scene.pkg"_str);
    if (! rstd::fs::exists(path.as_path()).unwrap())
        GTEST_SKIP() << "workshop 3047596375 is not available";
    auto pkg = owe::fs::WPPkgFs::open(path.as_path());
    ASSERT_TRUE(pkg.is_ok());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, pkg->mount_handle()).is_ok());
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera": {}, "general": {"orthogonalprojection": {"width":128,"height":128}},
        "objects": [{"id":1,"name":"Model","model":"models/space boi/space boi.mdl"}]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "model-material-order"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto  scene = rstd::move(parsed).unwrap();
    auto* node  = scene.scene->RootMut()->FindByName("Model"_str);
    ASSERT_NE(node, nullptr);
    auto* mesh = node->Mesh();
    ASSERT_NE(mesh, nullptr);
    ASSERT_EQ(mesh->Submeshes().len(), rstd::usize(2));
    EXPECT_EQ(mesh->Submeshes()[rstd::usize()].material_slot, rstd::u32(1));
    EXPECT_EQ(mesh->Submeshes()[rstd::usize(1)].material_slot, rstd::u32());
    EXPECT_EQ(mesh->MaterialSlots()[rstd::usize(1)]->Pipeline().blend_mode, owe::BlendMode::Normal);
    EXPECT_EQ(mesh->MaterialSlots()[rstd::usize()]->Pipeline().blend_mode,
              owe::BlendMode::Translucent);
}

TEST(SceneLinkedSources, PublishedImagesRespectClampUvs) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
            "objects": [
                {"id": 1, "name": "Repeated", "image": "models/util/fullscreenlayer.json",
                 "visible": false, "clampuvs": false},
                {"id": 2, "name": "Clamped", "image": "models/util/fullscreenlayer.json",
                 "visible": false, "clampuvs": true},
                {"id": 3, "name": "Consumer", "image": "models/util/fullscreenlayer.json",
                 "dependencies": [1, 2]}
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "linked-image-sampling"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene    = rstd::move(parsed).unwrap();
    auto repeated = scene.scene->RenderTarget("_rt_link_1"_str);
    auto clamped  = scene.scene->RenderTarget("_rt_link_2"_str);
    ASSERT_TRUE(repeated.is_some());
    ASSERT_TRUE(clamped.is_some());
    EXPECT_EQ((**repeated).sample.wrapS, owe::TextureWrap::REPEAT);
    EXPECT_EQ((**repeated).sample.wrapT, owe::TextureWrap::REPEAT);
    EXPECT_EQ((**clamped).sample.wrapS, owe::TextureWrap::CLAMP_TO_EDGE);
    EXPECT_EQ((**clamped).sample.wrapT, owe::TextureWrap::CLAMP_TO_EDGE);
    auto screen = scene.scene->RenderTarget(owe::SpecTex_Default);
    ASSERT_TRUE(screen.is_some());
    EXPECT_EQ((**screen).sample.wrapS, owe::TextureWrap::CLAMP_TO_EDGE);
    EXPECT_EQ((**screen).sample.wrapT, owe::TextureWrap::CLAMP_TO_EDGE);
}

TEST(SceneLinkedSources, EffectSelfCompositeStaysInOwningLayer) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
            "objects": [{
                "id": 568,
                "name": "Self Composite",
                "image": "models/util/fullscreenlayer.json",
                "copybackground": true,
                "dependencies": [568],
                "effects": [{
                    "file": "effects/godrays/effect.json",
                    "visible": true,
                    "passes": [{}, {}, {}, {}, {
                        "textures": [null, "_rt_imageLayerComposite_568_a"]
                    }]
                }],
                "visible": true
            }]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());

    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto effect_assets = owe::fs::make_physical_fs(owe::fs::Path(
        rstd::cppstd::as_str(std::string(WAYWALLEN_ASSETS_DIR) + "/effects/godrays").unwrap()));
    ASSERT_TRUE(effect_assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, std::move(assets).unwrap_unchecked()).is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, std::move(effect_assets).unwrap_unchecked()).is_ok());

    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "self-composite"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(parsed.is_ok());

    auto scene = rstd::move(parsed).unwrap();
    auto node  = scene.scene->RootMut()->FindByName("Self Composite"_str);
    ASSERT_NE(node, nullptr);
    ASSERT_TRUE(node->HasLayer());
    EXPECT_EQ(
        scene.scene->RegisteredLayerLinkSource(owe::WallpaperLayerId { .value = rstd::i32(568) }),
        nullptr);
    EXPECT_TRUE(scene.scene->RenderTarget("_rt_link_568"_str).is_none());
}

TEST(SceneLightParsing, RecognizesPrefixedKindsAndFullConeAngles) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
            "objects": [{
                "id": 1,
                "name": "Spot",
                "light": "lspot",
                "origin": [0.0, 0.0, 0.0],
                "angles": [0.0, 0.0, 0.0],
                "scale": [1.0, 1.0, 1.0],
                "innercone": 72.29,
                "outercone": 77.94
            }, {
                "id": 2,
                "name": "Directional",
                "light": "ldirectional",
                "origin": [0.0, 0.0, 0.0],
                "angles": [0.0, 0.0, 0.0],
                "scale": [1.0, 1.0, 1.0]
            }]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());

    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, std::move(assets).unwrap_unchecked()).is_ok());

    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "prefixed-light-kinds"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(parsed.is_ok());

    auto scene  = rstd::move(parsed).unwrap();
    auto lights = scene.scene->Lights();
    ASSERT_EQ(lights.len(), rstd::usize(2));
    EXPECT_EQ(lights[rstd::usize()]->type(), owe::SceneLightType::Spot);
    EXPECT_EQ(lights[rstd::usize(1)]->type(), owe::SceneLightType::Directional);
    const float deg_to_rad = rstd::f32::consts::PI.to_primitive() / 180.0f;
    EXPECT_NEAR(lights[rstd::usize()]->desc().inner_cone_cos, std::cos(72.29f * deg_to_rad), 1e-5f);
    EXPECT_NEAR(lights[rstd::usize()]->desc().outer_cone_cos, std::cos(77.94f * deg_to_rad), 1e-5f);
}

TEST(SceneLightParsing, PreservesTubeConfigAndUpdatesOwnedParameters) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera": {},
        "general": {"lightconfig":{"point":1,"tube":15,"directional":4},
            "orthogonalprojection":{"width":1920,"height":1080}},
        "objects": [{"id":1,"name":"Tube","light":"ltube",
            "controlpoint":"1 2 3","radius":{"value":30,"user":"radius"},
            "intensity":{"value":9,"script":"export function update(value) { return 2; }"},
            "exponent":{"value":1,"script":"export function update(value) { return 4; }"}}]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document);
    EXPECT_EQ(document->metadata.general.lightconfig.tube, u32(15));
    owe::fs::VFS vfs;
    auto         assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets);
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()));
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("tube-parameters"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed);
    auto& scene = *parsed->scene;
    ASSERT_EQ(scene.Lights().len(), usize(1));
    const auto& light = *scene.Lights()[usize()];
    EXPECT_EQ(light.type(), owe::SceneLightType::Tube);
    EXPECT_TRUE(light.controlPoint().isApprox(Eigen::Vector3f(1.0f, 2.0f, 3.0f)));
    owe::script::TickSceneScripts(scene, owe::script::FrameInputs {});
    EXPECT_FLOAT_EQ(light.intensity(), 2.0f);
    EXPECT_FLOAT_EQ(light.exponent(), 4.0f);
    auto radius = owe::ParseJson("12"_str).unwrap();
    EXPECT_TRUE(scene.ApplyUserPropertyBindings("radius"_str, radius));
    EXPECT_FLOAT_EQ(light.radius(), 12.0f);
}

TEST(SceneLightParsing, FollowsTheSameModelAttachmentAsContainer) {
    using namespace rstd::prelude;
    auto file = rstd::format("{}/3708206626/scene.pkg",
                             rstd::cppstd::as_str(WAYWALLEN_WORKSHOP_DIR).unwrap());
    auto pkg  = owe::fs::WPPkgFs::open(owe::fs::Path(file.as_str()));
    if (! pkg) GTEST_SKIP() << "workshop 3708206626 is not available";
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera": {},
        "general": {"orthogonalprojection": {"width":1920,"height":1080}},
        "objects": [
            {"id":1,"name":"Stage","model":"models/StageAuto/StageAuto.mdl",
             "origin":"0 -1 0","scale":"0.0075 0.0075 0.0075"},
            {"id":2,"name":"Sun","light":"ldirectional","parent":1,
             "attachment":"Stage","origin":"2 3 4","angles":"0 1.22173 2.02458"},
            {"id":3,"name":"Reference","parent":1,"attachment":"Stage",
             "origin":"2 3 4","angles":"0 1.22173 2.02458"}
        ]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document);
    owe::fs::VFS vfs;
    auto         assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets);
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()));
    ASSERT_TRUE(vfs.mount("/assets"_str, pkg->mount_handle()));
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("light-attachment"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed);
    auto& scene = *parsed->scene;
    ASSERT_EQ(scene.Lights().len(), usize(1));
    auto* sun       = scene.Lights()[usize()]->node();
    auto* reference = scene.RootMut()->FindByName("Reference"_str);
    ASSERT_NE(sun, nullptr);
    ASSERT_NE(reference, nullptr);
    owe::SceneNode unbound(
        { 2.0f, 3.0f, 4.0f }, Eigen::Vector3f::Ones(), { 0.0f, 1.22173f, 2.02458f }, "Unbound"_str);
    EXPECT_FALSE(reference->LocalFrame().isApprox(unbound.LocalFrame(), 1e-6));
    EXPECT_TRUE(sun->LocalFrame().isApprox(reference->LocalFrame(), 1e-6));
    sun->UpdateTrans();
    reference->UpdateTrans();
    EXPECT_TRUE(sun->ModelTrans().isApprox(reference->ModelTrans(), 1e-6));
}

TEST(ImageEffectCamera, QuadFinalUsesAuthorEffectAndLinkedOutputStaysLocal) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera":{},"general":{"orthogonalprojection":{"width":1920,"height":1080}},
        "objects":[
            {"id":1,"name":"container","solid":true},
            {"id":2,"name":"quad","image":"models/util/solidlayer.json","size":"10 10",
             "effects":[{"file":"effects/edgedetection/effect.json"}]},
            {"id":3,"name":"child","parent":1,"image":"models/util/solidlayer.json","size":"100 100",
             "effects":[{"file":"effects/edgedetection/effect.json"}]},
            {"id":4,"name":"linked","image":"models/util/solidlayer.json","size":"100 100",
             "effects":[{"file":"effects/edgedetection/effect.json"}]},
            {"id":5,"name":"consumer","image":"models/util/fullscreenlayer.json","dependencies":[4]}
        ]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document);
    auto         assets = owe::fs::make_physical_fs(
                              owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()))
                              .unwrap();
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets)));
    auto effect_path = rstd::format("{}/effects/edgedetection",
                                    rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap());
    auto effects     = owe::fs::make_physical_fs(owe::fs::Path(effect_path.as_str())).unwrap();
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(effects)));
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("quad-final-effect"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed);
    auto& scene = *parsed->scene;
    for (auto name : { "quad"_str, "child"_str, "linked"_str }) {
        auto* node = scene.RootMut()->FindByName(name);
        ASSERT_NE(node, nullptr);
        ASSERT_TRUE(node->HasLayer());
        auto& layer = node->Layer();
        layer->ResolveEffect(*scene.DefaultEffectMesh(), "effect"_str);
        ASSERT_FALSE(layer->ResolvedEffects().is_empty());
        auto* effect = layer->ResolvedEffects().last().unwrap().get();
        ASSERT_FALSE(effect->Nodes().is_empty());
        auto* material = effect->Nodes().last().unwrap().get()->sceneNode->Mesh()->Material();
        ASSERT_NE(material, nullptr);
        if (name == "linked"_str) {
            EXPECT_TRUE(layer->PublishesOutput());
            ASSERT_FALSE(material->textures.is_empty());
            EXPECT_EQ(material->textures[usize()], "_rt_link_4"_str);
        } else {
            EXPECT_FALSE(layer->PublishesOutput());
            EXPECT_EQ(material->name, "effects/edgedetection"_str);
        }
    }
}

TEST(ImageEffectCamera, PassthroughFollowsActiveProjectionAndTransforms) {
    using namespace rstd::prelude;
    for (bool perspective : { false, true }) {
        auto json = rstd::format(R"JSON({{
            "camera": {{"eye":"0 2 10","center":"0 0 0","up":"0 1 0"}},
            "general": {{"orthogonalprojection":{},"fov":50,"nearz":0.03,"farz":3807}},
            "objects": [
                {{"id":1,"name":"compose","image":"models/util/composelayer.json",
                  "origin":"0 0 0","scale":"0.0015 0.0015 0.002","size":"4500 4500",
                  "copybackground":true,"effects":[{{"file":"effects/edgedetection/effect.json"}}]}},
                {{"id":2,"name":"depth-compose","image":"models/util/composelayer_depthtest.json",
                  "origin":"0 0 0","scale":"0.0015 0.0015 0.002","size":"4500 4500",
                  "copybackground":true,"effects":[{{"file":"effects/edgedetection/effect.json"}}]}},
                {{"id":3,"name":"image","image":"models/util/solidlayer.json",
                  "origin":"0 0 0","size":"64 64",
                  "effects":[{{"file":"effects/edgedetection/effect.json"}}]}},
                {{"id":4,"name":"perspective-compose","image":"models/util/composelayer.json",
                  "origin":"0 0 100","size":"32 8","perspective":true,
                  "angles":"0.08 0 0.5","scale":"1.3 1.25 0.5"}}
            ]
        }})JSON",
                                 perspective ? "null"_str : "{\"width\":1920,\"height\":1080}"_str);
        auto document =
            owe::wpscene::ParseSceneDocumentJson(json.as_str(), owe::wpscene::kSceneVersionUnknown);
        ASSERT_TRUE(document);
        auto assets = owe::fs::make_physical_fs(
            owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
        ASSERT_TRUE(assets);
        owe::fs::VFS vfs;
        ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()));
        auto effect_path = rstd::format("{}/effects/edgedetection",
                                        rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap());
        auto effects     = owe::fs::make_physical_fs(owe::fs::Path(effect_path.as_str()));
        ASSERT_TRUE(effects);
        ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(effects).unwrap()));
        wavsen::audio::SoundManager sound;
        owe::SceneParser            parser;
        auto parsed = parser.Parse("passthrough-camera"_str,
                                   ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                                   mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                                   mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
        ASSERT_TRUE(parsed);
        auto& scene  = *parsed->scene;
        auto  active = scene.ActiveCameraHandle().unwrap();
        EXPECT_EQ(active->IsPerspective(), perspective);
        auto check_cameras = [&] {
            for (auto name : { "compose"_str, "depth-compose"_str, "perspective-compose"_str }) {
                auto* node = scene.RootMut()->FindByName(name);
                ASSERT_NE(node, nullptr);
                ASSERT_TRUE(node->HasLayer());
                auto camera = scene.CameraHandle(node->Camera());
                ASSERT_TRUE(camera);
                auto expected = name == "perspective-compose"_str
                                    ? scene.CameraHandle("global_perspective"_str).unwrap()
                                    : active.clone();
                EXPECT_EQ((*camera)->IsPerspective(), expected->IsPerspective());
                EXPECT_TRUE((*camera)->GetViewProjectionMatrix().isApprox(
                    expected->GetViewProjectionMatrix(), 1e-10));
            }
        };
        check_cameras();
        scene.UpdateCameraFillMode(u32(1280), u32(1024), owe::FillMode::ASPECTCROP);
        check_cameras();
        auto transforms = scene.ActiveCameraTransforms().unwrap();
        transforms.eye += Eigen::Vector3d(1, 2, 3);
        transforms.center += Eigen::Vector3d(1, 2, 3);
        ASSERT_TRUE(scene.SetActiveCameraTransforms(transforms));
        check_cameras();
        auto* image = scene.RootMut()->FindByName("image"_str);
        ASSERT_NE(image, nullptr);
        auto image_camera = scene.CameraHandle(image->Camera());
        ASSERT_TRUE(image_camera);
        EXPECT_FALSE((*image_camera)->IsPerspective());
        EXPECT_FALSE((*image_camera)
                         ->GetViewProjectionMatrix()
                         .isApprox(active->GetViewProjectionMatrix(), 1e-10));
    }
}

TEST(SceneCameraParsing, WrapLoopClosesCameraCurvesAtTheAuthoredEnd) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {"eye":"0 0 5","center":"0 0 0","up":"0 1 0"},
        "general": {"orthogonalprojection":null,"fov":50,"nearz":0.01,"farz":1000},
        "objects": [{"id":1,"camera":"default","path":"orbit.json","queuemode":"sequential"}]
    })JSON"_str,
                                                         24);
    ASSERT_TRUE(document);
    auto temporary = rstd::fs::TempDir::make("owe-camera-path"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    ASSERT_TRUE(rstd::fs::write(root.join("orbit.json"_str).as_path(), R"JSON({
        "paths": [{
            "options":{"fps":10,"length":20,"mode":"single","wraploop":false},
            "eye":{"c0":[{"frame":2,"value":0},{"frame":10,"value":10}]}
        },{
            "options":{"fps":10,"length":20,"mode":"loop","wraploop":true},
            "eye":{
                "c0":[{"frame":2,"value":0,"front":{"x":0.5,"y":4}},
                      {"frame":10,"value":10,"front":{"x":0.5,"y":0}},
                      {"frame":30,"value":100}],
                "c1":[{"frame":0,"value":1,"step":true},{"frame":10,"value":3}],
                "c2":[{"frame":0,"value":5}]
            },
            "fov":[{"frame":0,"value":40},{"frame":10,"value":60},
                   {"frame":20,"value":90,"back":{"x":-1,"y":12}}]
        }]
    })JSON"_bytes)
                    .is_ok());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets);
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()));
    ASSERT_TRUE(vfs.mount("/assets"_str, owe::fs::make_physical_fs(temporary.path()).unwrap()));
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("camera-loop"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed);
    auto& scene  = *parsed->scene;
    auto  camera = scene.CameraHandle("global_perspective"_str).unwrap();
    scene.TickCameraPaths();
    scene.PassFrameTime(1.5);
    scene.TickCameraPaths();
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.x(), 10.0);
    scene.PassFrameTime(2.0);
    scene.TickCameraPaths();
    EXPECT_NEAR(camera->Transforms().eye.x(), 3.5, 1e-5);
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.y(), 3.0);
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.z(), 5.0);
    EXPECT_DOUBLE_EQ(camera->Fov(), 50.0);
    scene.PassFrameTime(0.5);
    scene.TickCameraPaths();
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.x(), 0.0);
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.y(), 1.0);
    EXPECT_DOUBLE_EQ(camera->Fov(), 40.0);
}

TEST(SceneCameraParsing, OrthographicPathSharesViewPlaneMotionWithPerspectiveLayers) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {
            "orthogonalprojection": {"width":3840,"height":2160},
            "perspectiveoverridefov":90
        },
        "objects": [{"id":37,"camera":"default","origin":"-12 95.48364 500","zoom":1}]
    })JSON"_str,
                                                         24);
    ASSERT_TRUE(document);
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets);
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()));
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("mixed-projection-cameras"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed);
    auto& scene        = *parsed->scene;
    auto  orthographic = scene.CameraHandle("global"_str).unwrap();
    auto  perspective  = scene.CameraHandle("global_perspective"_str).unwrap();
    scene.TickCameraPaths();
    auto check_views = [&] {
        const auto eye = orthographic->GetPosition();
        EXPECT_NEAR(perspective->GetPosition().x(), eye.x(), 1e-5);
        EXPECT_NEAR(perspective->GetPosition().y(), eye.y(), 1e-5);
        EXPECT_NEAR(perspective->GetPosition().z(), 1080.0, 1e-5);
        EXPECT_TRUE(perspective->IsPerspective());
        EXPECT_DOUBLE_EQ(perspective->Fov(), 90.0);
        EXPECT_DOUBLE_EQ(perspective->NearClip(), 15000.0);
        EXPECT_DOUBLE_EQ(perspective->FarClip(), 5.0);
    };
    EXPECT_NEAR(orthographic->GetPosition().x(), 1908.0, 1e-5);
    EXPECT_NEAR(orthographic->GetPosition().y(), 1175.48364, 1e-4);
    EXPECT_NEAR(orthographic->GetPosition().z(), 500.0, 1e-5);
    check_views();
    scene.UpdateCameraFillMode(u32(1280), u32(1024), owe::FillMode::ASPECTCROP);
    check_views();
    auto node   = orthographic->GetAttachedNode().unwrap();
    auto parent = node->Parent();
    ASSERT_NE(parent, nullptr);
    parent->SetVisible(false);
    scene.TickCameraPaths();
    EXPECT_NEAR(orthographic->GetPosition().y(), 1080.0, 1e-5);
    EXPECT_NEAR(orthographic->GetPosition().z(), 0.0, 1e-5);
    check_views();
    parent->SetVisible(true);
    scene.TickCameraPaths();
    EXPECT_NEAR(orthographic->GetPosition().y(), 1175.48364, 1e-4);
    EXPECT_NEAR(orthographic->GetPosition().z(), 500.0, 1e-5);
    check_views();
}

TEST(SceneCameraScript, LayerWritesSurviveCameraTickAndFollowThePointer) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {"eye":"0 0 5","center":"0 0 0","up":"0 1 0"},
        "general": {"orthogonalprojection":null,"fov":50,"nearz":0.01,"farz":1000},
        "objects": [{"id":1,"camera":"default","origin":"0 0 5","visible":{
            "value":true,
            "script":"export function update() { const x = input.cursorScreenPosition.x / engine.screenResolution.x; thisLayer.origin = thisLayer.origin.add(new Vec3(x, 0, 0)); thisLayer.angles = thisLayer.angles.add(new Vec3(0, x * 20, 0)); }"
        }}]
    })JSON"_str,
                                                         24);
    ASSERT_TRUE(document);
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets);
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()));
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("scripted-camera-transform"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed);
    auto& scene  = *parsed->scene;
    auto  camera = scene.ActiveCameraHandle().unwrap();
    scene.TickCameraPaths();
    auto node = camera->GetAttachedNode().unwrap();

    owe::script::FrameInputs input;
    input.frametime        = 1.0f / 60.0f;
    input.cursor_in_window = true;
    auto tick              = [&](float cursor) {
        input.cursor_x = cursor;
        input.runtime += input.frametime;
        owe::script::TickSceneScripts(scene, input);
        scene.TickCameraPaths();
    };
    tick(0.25f);
    EXPECT_NEAR(camera->GetPosition().x(), 0.25, 1e-5);
    EXPECT_NEAR(node->Rotation().y(), 5.0 * f64::consts::PI.to_primitive() / 180.0, 1e-5);
    tick(0.75f);
    EXPECT_NEAR(camera->GetPosition().x(), 1.0, 1e-5);
    EXPECT_NEAR(node->Rotation().y(), 20.0 * f64::consts::PI.to_primitive() / 180.0, 1e-5);
}

TEST(SceneCameraScript, SkeletonMouseControlIsContinuousAndSettles) {
    using namespace rstd::prelude;
    auto file = rstd::format("{}/3292370168/scene.pkg",
                             rstd::cppstd::as_str(WAYWALLEN_WORKSHOP_DIR).unwrap());
    auto pkg  = owe::fs::WPPkgFs::open(owe::fs::Path(file.as_str()));
    if (! pkg) GTEST_SKIP() << "workshop 3292370168 is not available";
    auto original = owe::wpscene::LoadSceneDocumentFromPkg(owe::fs::Path(file.as_str()));
    ASSERT_TRUE(original);
    original->objects.retain([](const owe::wpscene::SceneObjectRecord& object) {
        return object.metadata.id == i32(37);
    });
    ASSERT_EQ(original->objects.len(), usize(1));
    owe::fs::VFS vfs;
    auto         assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets);
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()));
    ASSERT_TRUE(vfs.mount("/assets"_str, pkg->mount_handle()));
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("skeleton-mouse"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*original),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed);
    auto& scene = *parsed->scene;
    scene.TickCameraPaths();
    auto                     camera = scene.ActiveCameraHandle().unwrap();
    auto                     node   = camera->GetAttachedNode().unwrap();
    owe::script::FrameInputs input;
    input.frametime        = 1.0f / 60.0f;
    input.cursor_x         = 0.5f;
    input.cursor_in_window = true;
    Vec<Eigen::Vector3f> rotations;
    using Position = rstd::array<float, 2>;
    for (auto position : rstd::array<Position, 7> { Position { 0.5f, 0.5f },
                                                    Position { 0.5f, 0.49f },
                                                    Position { 0.5f, 0.51f },
                                                    Position { 0.5f, 0.5f },
                                                    Position { 0.49f, 0.5f },
                                                    Position { 0.51f, 0.5f },
                                                    Position { 0.5f, 0.5f } }) {
        input.cursor_x = position[usize()];
        input.cursor_y = position[usize(1)];
        for (int frame = 0; frame < 600; ++frame) {
            input.runtime += input.frametime;
            owe::script::TickSceneScripts(scene, input);
            scene.TickCameraPaths();
        }
        EXPECT_LT(std::abs(node->Rotation().x()), 0.05f);
        EXPECT_LT(std::abs(node->Rotation().y()), 0.05f);
        rotations.push(Eigen::Vector3f(node->Rotation()));
    }
    EXPECT_GT(rotations[usize(1)].x() - rotations[usize()].x(), 0.0005f);
    EXPECT_GT(rotations[usize()].x() - rotations[usize(2)].x(), 0.0005f);
    EXPECT_GT(std::abs(rotations[usize(4)].y() - rotations[usize(5)].y()), 0.001f);
    EXPECT_TRUE(rotations[usize()].isApprox(rotations[usize(3)], 1e-4));
    EXPECT_TRUE(rotations[usize()].isApprox(rotations[usize(6)], 1e-4));
}

TEST(SceneVolumetricParsing, BuildsDepthIntegrationBlurAndComposite) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera": {"center": [0,0,0], "eye": [0,0,9], "up": [0,1,0]},
        "general": {"isOrtho": false, "orthogonalprojection": {"width":1920,"height":1080}},
        "objects": [{"id":39,"name":"Volume","light":"lpoint","origin":[9,9,1],
            "radius":50,"density":10,"volumetricsexponent":10,"intensity":20.96,
            "castshadow":false,"castvolumetrics":true,"visible":true}]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document);
    owe::fs::VFS vfs;
    auto         assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets);
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()));
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto parsed = parser.Parse("volume"_str,
                               ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                               mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                               mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed);
    auto& scene = *parsed->scene;
    ASSERT_EQ(scene.Lights().len(), usize(1));
    EXPECT_FLOAT_EQ(scene.Lights()[usize()]->desc().volumetric_density, 10.0f);
    EXPECT_FLOAT_EQ(scene.Lights()[usize()]->desc().volumetric_exponent, 10.0f);
    auto processes = scene.PostProcesses();
    ASSERT_EQ(processes.len(), usize(1));
    EXPECT_EQ(processes[usize()]->name, "__volumetrics"_str);
    auto& steps = processes[usize()]->steps;
    ASSERT_EQ(steps.len(), usize(6));
    auto depth = scene.RenderTarget("_rt_volumetricsSingle"_str).unwrap();
    EXPECT_EQ(depth->kind, owe::SceneRenderTargetKind::DepthSampled);
    EXPECT_FLOAT_EQ(depth->bind.scale, 0.125f);
    EXPECT_TRUE(depth->force_clear);
    EXPECT_TRUE(scene.RenderTarget(owe::SpecTex_Default).unwrap()->sample_depth);
    const auto* back = steps[usize()].as_Pass().value.node->Mesh()->Material();
    EXPECT_TRUE(back->Pipeline().depth_write);
    EXPECT_TRUE(back->Pipeline().depth_test);
    EXPECT_EQ(back->Pipeline().cull_mode, owe::CullMode::Front);
    const auto active_camera = scene.ActiveCameraHandle().unwrap();
    const bool reverse       = active_camera->NearClip() > active_camera->FarClip();
    EXPECT_FLOAT_EQ(depth->depth_clear_value, reverse ? 0.0f : 1.0f);
    if (reverse) EXPECT_EQ(back->Pipeline().depth_compare, owe::CompareOp::Greater);
    const auto* integration = steps[usize(2)].as_Pass().value.node->Mesh()->Material();
    EXPECT_EQ(integration->texture_sources[usize(1)].kind,
              owe::SceneMaterialTextureSourceKind::DepthAttachment);
    EXPECT_EQ(integration->texture_sources[usize(1)].key, owe::SpecTex_Default);
    EXPECT_EQ(integration->textures[usize(3)], "_rt_volumetricsSingle"_str);
    EXPECT_EQ(
        *integration->customShader.variant->Description().input_combos.get("QUALITY"_str).unwrap(),
        "2"_str);
    auto volume_node = steps[usize(2)].as_Pass().value.node.clone();
    auto volume_id   = scene.ResourceIndex().nodeId(*volume_node);
    ASSERT_TRUE(volume_id);
    EXPECT_EQ(scene.NodeSources(*volume_id).len(), usize(2));
    EXPECT_EQ(steps[usize(5)].as_Pass().value.node->Mesh()->Material()->Pipeline().alpha_write,
              Some(false));
}

TEST(SceneShadowParsing, MaterialPassKeepsShadowParticipationOnClone) {
    owe::wpscene::Material material;
    EXPECT_TRUE(material.castshadow);
    EXPECT_FALSE(material.castshadowalphatocoverage);
    auto json = owe::ParseJson(R"({"passes":[{"shader":"model","blending":"translucent",
        "castshadow":false,"castshadowalphatocoverage":true}]})"_str);
    ASSERT_TRUE(json);
    ASSERT_TRUE(material.FromJson(*json));
    auto copy = material.clone();
    EXPECT_FALSE(copy.castshadow);
    EXPECT_TRUE(copy.castshadowalphatocoverage);
}

TEST(SceneShadowParsing, RequiresRendererCapabilityBeforeRegisteringDerivedResources) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {
                "lightconfig": {"directionalshadow": 1},
                "orthogonalprojection": {"width": 1920, "height": 1080}
            },
            "objects": [{
                "id": 1,
                "name": "Directional",
                "light": "ldirectional",
                "penumbra": 0.25,
                "castshadow": true,
                "origin": [0.0, 0.0, 0.0],
                "angles": [0.0, 0.0, 0.0],
                "scale": [1.0, 1.0, 1.0]
            }, {
                "id": 2,
                "name": "Caster",
                "model": "models/editor/camera/camera.mdl",
                "castshadow": true,
                "origin": [0.0, 0.0, 0.0],
                "angles": [0.0, 0.0, 0.0],
                "scale": [1.0, 1.0, 1.0]
            }]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());

    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, std::move(assets).unwrap_unchecked()).is_ok());

    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        unsupported = parser.Parse(
        "shadow-capability-disabled"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(unsupported.is_ok());
    auto unsupported_scene = rstd::move(unsupported).unwrap();
    EXPECT_TRUE(unsupported_scene.scene->ShadowDefinitions().is_empty());
    EXPECT_TRUE(unsupported_scene.scene->RenderTarget("_rt_shadowAtlas"_str).is_none());

    auto supported = parser.Parse(
        "shadow-capability-enabled"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)),
        owe::SceneParseOptions {
            .capabilities = { .directional_shadow = true },
            .shadows      = { .quality = owe::SceneShadowQuality::Ultra, .pcss = true },
        });
    ASSERT_TRUE(supported.is_ok());
    auto supported_scene = rstd::move(supported).unwrap();
    ASSERT_EQ(supported_scene.scene->ShadowDefinitions().len(), rstd::usize(1));
    ASSERT_EQ(supported_scene.scene->Lights().len(), rstd::usize(1));
    EXPECT_FLOAT_EQ(supported_scene.scene->Lights()[rstd::usize()]->desc().penumbra, 0.25f);
    const auto& viewports = supported_scene.scene->ShadowDefinitions()[rstd::usize()].viewports;
    ASSERT_EQ(viewports.len(), rstd::usize(3));
    EXPECT_EQ(viewports[rstd::usize(2)].scissor_x, rstd::i32(2048));
    auto atlas = supported_scene.scene->RenderTarget("_rt_shadowAtlas"_str);
    ASSERT_TRUE(atlas.is_some());
    EXPECT_EQ((**atlas).width, rstd::i32(3072));
    EXPECT_EQ((**atlas).height, rstd::i32(1024));
    EXPECT_EQ((**atlas).kind, owe::SceneRenderTargetKind::DepthSampled);
    EXPECT_FLOAT_EQ((**atlas).depth_clear_value, 0.0f);
    EXPECT_TRUE((**atlas).sample.compare_enable);
    EXPECT_EQ((**atlas).sample.compare_op, owe::CompareOp::Greater);
}

TEST(SceneShadowParsing, SharesSpotAtlasWithDirectionalCascadesAndVolumetrics) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera": {"eye":[0,0,5],"center":[0,0,0],"up":[0,1,0]},
        "general": {"orthogonalprojection":null,
            "lightconfig":{"spot":1,"spotshadow":1,"directional":1,"directionalshadow":1}},
        "objects": [
            {"id":1,"light":"ldirectional","castshadow":true,"cascadedistance0":10},
            {"id":2,"light":"lspot","castshadow":true,"castvolumetrics":true,
                "radius":29,"outercone":80,"innercone":30,"density":3.39},
            {"id":3,"model":"models/editor/camera/camera.mdl","castshadow":true}
        ]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document);
    owe::fs::VFS vfs;
    auto         assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets);
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()));
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("spot-shadow"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                     mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound),
                     owe::SceneParseOptions { .capabilities = { .directional_shadow = true } });
    ASSERT_TRUE(parsed);
    auto& scene = *parsed->scene;
    auto  atlas = scene.RenderTarget("_rt_shadowAtlas"_str);
    ASSERT_TRUE(atlas);
    EXPECT_EQ((**atlas).width, i32(1024));
    EXPECT_EQ((**atlas).height, i32(256));
    ASSERT_EQ(scene.ShadowDefinitions().len(), usize(1));
    EXPECT_EQ(scene.ShadowDefinitions()[usize()].viewports.len(), usize(4));
    ASSERT_EQ(scene.PostProcesses().len(), usize(1));
    const auto& steps = scene.PostProcesses()[usize()]->steps;
    ASSERT_EQ(steps.len(), usize(6));
    const auto* volume = steps[usize(2)].as_Pass().value.node->Mesh()->Material();
    EXPECT_EQ(volume->textures[usize()], "_rt_shadowAtlas"_str);
    EXPECT_EQ(volume->texture_sources[usize(1)].kind,
              owe::SceneMaterialTextureSourceKind::DepthAttachment);
    const auto& combos = volume->customShader.variant->Description().input_combos;
    EXPECT_EQ(*combos.get("POINTLIGHT"_str).unwrap(), "0"_str);
    EXPECT_EQ(*combos.get("SHADOW"_str).unwrap(), "1"_str);
    EXPECT_EQ(*combos.get("REVERSEDEPTH"_str).unwrap(), "0"_str);
    EXPECT_FLOAT_EQ(scene.RenderTarget("_rt_volumetricsSingle"_str).unwrap()->depth_clear_value,
                    1.0f);
}

TEST(SceneShadowParsing, PointAndSpotShareAtlasWithVolumetrics) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera": {"eye":[0,0,5],"center":[0,0,0],"up":[0,1,0]},
        "general": {"orthogonalprojection":null,
            "lightconfig":{"spot":1,"spotshadow":1,"point":2,"pointshadow":1}},
        "objects": [
            {"id":1,"light":"lspot","castshadow":true,"radius":30,"outercone":60},
            {"id":2,"light":"lpoint","castshadow":true,"castvolumetrics":true,
                "radius":30,"density":3.39},
            {"id":3,"light":"point","castshadow":true,"radius":10},
            {"id":4,"model":"models/editor/camera/camera.mdl","castshadow":true}
        ]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document);
    owe::fs::VFS vfs;
    auto         assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets);
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()));
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("point-shadow"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                     mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound),
                     owe::SceneParseOptions {
                         .capabilities = { .directional_shadow = true },
                         .shadows = { .quality = owe::SceneShadowQuality::Ultra, .pcss = true } });
    ASSERT_TRUE(parsed);
    auto& scene = *parsed->scene;
    auto  atlas = scene.RenderTarget("_rt_shadowAtlas"_str);
    ASSERT_TRUE(atlas);
    EXPECT_EQ((**atlas).width, i32(2048));
    const auto definitions = scene.ShadowDefinitions();
    ASSERT_EQ(definitions.len(), usize(2));
    EXPECT_EQ(definitions[usize()].viewports.len(), usize(6));
    EXPECT_EQ(definitions[usize(1)].viewports.len(), usize(1));
    EXPECT_EQ(definitions[usize(1)].viewports[usize()].scissor_x, i32(1024));
    ASSERT_TRUE(definitions[usize()].uniform_source);
    ASSERT_TRUE(definitions[usize(1)].uniform_source);
    EXPECT_NE(definitions[usize()].uniform_source->source,
              definitions[usize(1)].uniform_source->source);
    ASSERT_EQ(scene.PostProcesses().len(), usize(1));
    const auto& steps = scene.PostProcesses()[usize()]->steps;
    ASSERT_EQ(steps.len(), usize(6));
    const auto* volume = steps[usize(2)].as_Pass().value.node->Mesh()->Material();
    EXPECT_EQ(volume->textures[usize()], "_rt_shadowAtlas"_str);
    const auto& combos = volume->customShader.variant->Description().input_combos;
    EXPECT_EQ(*combos.get("POINTLIGHT"_str).unwrap(), "1"_str);
    EXPECT_EQ(*combos.get("SHADOW"_str).unwrap(), "1"_str);
}

TEST(ModelObjectJson, ReadsMaterialSkin) {
    auto parsed = owe::ParseJson(R"({"model":"models/prism.mdl","skin":2,"perspective":true})"_str);
    ASSERT_TRUE(parsed.is_ok());

    owe::fs::VFS              vfs;
    owe::wpscene::ModelObject model;
    ASSERT_TRUE(model.FromJson(parsed.unwrap(), vfs));
    EXPECT_EQ(model.skin, rstd::u32(2));
    EXPECT_TRUE(model.perspective);
}

TEST(SceneCameraParsing, PerspectiveOverridePreservesTheOrthographicReferencePlane) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {
                "nearz": 0.01,
                "farz": 10000.0,
                "perspectiveoverridefov": 21.0,
                "orthogonalprojection": {"width": 7680, "height": 4320}
            },
            "objects": []
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());

    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, std::move(assets).unwrap_unchecked()).is_ok());

    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "perspective-override"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(parsed.is_ok());

    auto scene  = rstd::move(parsed).unwrap();
    auto camera = scene.scene->CameraMut("global_perspective"_str);
    ASSERT_TRUE(camera.is_some());
    EXPECT_DOUBLE_EQ((**camera).Fov(), 21.0);
    scene.scene->UpdateCameraFillMode(rstd::u32(1920), rstd::u32(1080), owe::FillMode::ASPECTCROP);
    EXPECT_DOUBLE_EQ((**camera).Fov(), 21.0);
    const double expected_distance =
        4320.0 / (2.0 * std::tan(21.0 * rstd::f64::consts::PI.to_primitive() / 360.0));
    EXPECT_NEAR((**camera).GetPosition().z(), expected_distance, 1e-3);

    const auto view_projection = (**camera).GetViewProjectionMatrix();
    EXPECT_NEAR(view_projection(0, 0), 3.03497815, 1e-6);
    EXPECT_NEAR(view_projection(1, 1), 5.39551687, 1e-6);
    EXPECT_NEAR(view_projection(2, 2), 0.000333444477, 1e-9);
    EXPECT_NEAR(view_projection(2, 3), 1.11559916, 1e-6);
    EXPECT_NEAR(view_projection(3, 3), expected_distance, 1e-3);
}

TEST(SceneCameraParsing, OrthographicSceneDerivesPerspectiveFovFromViewport) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
            "objects": []
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap_unchecked()).is_ok());
    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "ortho-perspective"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene  = rstd::move(parsed).unwrap();
    auto camera = scene.scene->Camera("global_perspective"_str);
    ASSERT_TRUE(camera.is_some());
    EXPECT_TRUE((**camera).FovPolicy() == owe::SceneCameraFovPolicy::OrthographicProjection);
    scene.scene->UpdateCameraFillMode(rstd::u32(1280), rstd::u32(720), owe::FillMode::ASPECTCROP);
    EXPECT_NEAR((**camera).Fov(), 56.738092586, 0.0001);
}

TEST(BloomParsing, PreservesPassBindingsAndAuthoredConstants) {
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera":{}, "general":{
            "orthogonalprojection":{"width":128,"height":128},
            "bloom":true,"bloomstrength":1.5,"bloomthreshold":0.25,
            "bloomtint":[0.2,0.4,0.6]
        }, "objects":[]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "bloom-material"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    ASSERT_TRUE(parsed.is_ok());
    auto chains = parsed->scene->PostProcesses();
    ASSERT_EQ(chains.len(), rstd::usize(1));
    const auto& steps = chains[rstd::usize()]->steps;
    ASSERT_EQ(steps.len(), rstd::usize(5));
    for (rstd::usize i {}; i < rstd::usize(4); ++i) ASSERT_TRUE(steps[i].is_Pass());
    const auto& first = steps[rstd::usize()].as_Pass().value;
    EXPECT_EQ(first.output, "_rt_bloom_mip1"_str);
    const auto* material = first.node->Mesh()->Material();
    ASSERT_NE(material, nullptr);
    ASSERT_EQ(material->textures.len(), rstd::usize(1));
    EXPECT_EQ(material->textures[rstd::usize()], "_rt_default"_str);
    const auto& values = material->customShader.constValues;
    ASSERT_TRUE(values.contains_key("g_BloomStrength"_str));
    ASSERT_TRUE(values.contains_key("g_BloomThreshold"_str));
    ASSERT_TRUE(values.contains_key("g_BloomTint"_str));
    EXPECT_FLOAT_EQ(values.get("g_BloomStrength"_str).unwrap()->data()[0], 1.5f);
    EXPECT_FLOAT_EQ(values.get("g_BloomThreshold"_str).unwrap()->data()[0], 0.25f);
    auto tint = values.get("g_BloomTint"_str).unwrap();
    ASSERT_EQ(tint->size(), rstd::usize(3));
    EXPECT_FLOAT_EQ(tint->data()[0], 0.2f);
    EXPECT_FLOAT_EQ(tint->data()[1], 0.4f);
    EXPECT_FLOAT_EQ(tint->data()[2], 0.6f);
    const auto* combine = steps[rstd::usize(3)].as_Pass().value.node->Mesh()->Material();
    ASSERT_NE(combine, nullptr);
    ASSERT_EQ(combine->textures.len(), rstd::usize(2));
    EXPECT_EQ(combine->textures[rstd::usize()], "_rt_default"_str);
    EXPECT_EQ(combine->textures[rstd::usize(1)], "_rt_bloom_mip3"_str);
    ASSERT_TRUE(steps[rstd::usize(4)].is_Copy());
    EXPECT_EQ(steps[rstd::usize(4)].as_Copy().value.src, "_rt_bloom_combine"_str);
    EXPECT_EQ(steps[rstd::usize(4)].as_Copy().value.dst, "_rt_default"_str);
}

TEST(BloomParsing, AppliesInitialAndLiveUserBindings) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera":{}, "general":{
            "orthogonalprojection":{"width":128,"height":128},
            "bloom":{"user":"glow","value":false},
            "bloomstrength":{"user":"power","value":4.0},
            "bloomthreshold":{"user":"cutoff","value":0.25},
            "bloomtint":{"user":"tint","value":[1,1,1]}
        }, "objects":[]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto properties = rstd::json::Map::make();
    properties.insert("glow"_Str, owe::ParseJson(R"({"value":true})"_str).unwrap());
    properties.insert("power"_Str, owe::ParseJson(R"({"value":1.5})"_str).unwrap());
    wavsen::audio::SoundManager sound;
    auto                        loaded = owe::LoadScene(
        { .assets_dir = rstd::path::PathBuf::from(WAYWALLEN_ASSETS_DIR ""_str),
          .document =
              Some(rstd::sync::Arc<owe::wpscene::SceneDocument>::make(rstd::move(*document))),
          .user_properties = rstd::move(properties) },
        mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(loaded.is_ok());
    auto& scene  = *loaded->parsed.scene;
    auto  chains = scene.PostProcesses();
    ASSERT_EQ(chains.len(), usize(1));
    const auto& bloom = *chains[usize()];
    EXPECT_TRUE(bloom.enabled);
    ASSERT_EQ(bloom.steps.len(), usize(5));
    const auto* material = bloom.steps[usize()].as_Pass().value.node->Mesh()->Material();
    ASSERT_NE(material, nullptr);
    const auto& values = material->customShader.constValues;
    EXPECT_FLOAT_EQ(values.get("g_BloomStrength"_str).unwrap()->data()[0], 1.5f);
    auto apply = [&](ref<str> key, ref<str> json) {
        return owe::SceneUserPropertyApplier::Apply(scene, key, owe::ParseJson(json).unwrap())
            .graph_changed;
    };
    (void)scene.ConsumeRenderGraphDirty();
    EXPECT_TRUE(apply("glow"_str, R"({"value":false})"_str));
    EXPECT_FALSE(bloom.enabled);
    EXPECT_TRUE(scene.ConsumeRenderGraphDirty());
    EXPECT_FALSE(apply("glow"_str, R"({"value":false})"_str));
    EXPECT_FALSE(apply("power"_str, R"({"value":2.5})"_str));
    EXPECT_FALSE(scene.ConsumeRenderGraphDirty());
    EXPECT_TRUE(apply("glow"_str, R"({"value":true})"_str));
    EXPECT_TRUE(bloom.enabled);
    EXPECT_FALSE(apply("cutoff"_str, R"({"value":0.75})"_str));
    EXPECT_FALSE(apply("tint"_str, R"({"value":"0.1 0.2 0.3"})"_str));
    EXPECT_FLOAT_EQ(values.get("g_BloomStrength"_str).unwrap()->data()[0], 2.5f);
    EXPECT_FLOAT_EQ(values.get("g_BloomThreshold"_str).unwrap()->data()[0], 0.75f);
    auto tint = values.get("g_BloomTint"_str).unwrap();
    ASSERT_EQ(tint->size(), usize(3));
    EXPECT_FLOAT_EQ(tint->data()[0], 0.1f);
    EXPECT_FLOAT_EQ(tint->data()[1], 0.2f);
    EXPECT_FLOAT_EQ(tint->data()[2], 0.3f);
}

TEST(ImageEffectJson, PreservesCopyPositionsAndComposeBindings) {
    auto json = owe::ParseJson(R"({
        "name":"compose-test", "version":1,
        "fbos":[{"name":"scratch","format":"rgba16f","scale":2,
                 "width":64,"height":36,"clear":[0,0,0,0]}],
        "passes":[
            {"command":"copy","source":"previous","target":"scratch"},
            {"material":"materials/util/passthrough.json"},
            {"command":"copy","source":"scratch","target":"previous"},
            {"material":"materials/util/passthrough.json","compose":true}
        ]
    })"_str);
    ASSERT_TRUE(json.is_ok());
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
    owe::wpscene::ImageEffect effect;
    ASSERT_TRUE(effect.FromFileJson(*json, vfs));
    EXPECT_EQ(effect.name, "compose-test"_str);
    ASSERT_EQ(effect.commands.len(), rstd::usize(2));
    EXPECT_EQ(effect.commands[rstd::usize()].afterpos, rstd::i32());
    EXPECT_EQ(effect.commands[rstd::usize(1)].afterpos, rstd::i32(1));
    EXPECT_EQ(effect.commands[rstd::usize()].source, "previous"_str);
    ASSERT_EQ(effect.materials.len(), rstd::usize(2));
    ASSERT_EQ(effect.passes.len(), rstd::usize(2));
    ASSERT_EQ(effect.fbos.len(), rstd::usize(2));
    EXPECT_EQ(effect.fbos[rstd::usize()].name, "scratch"_str);
    EXPECT_EQ(effect.fbos[rstd::usize()].scale, rstd::u32(2));
    EXPECT_EQ(effect.fbos[rstd::usize()].format, "rgba16f"_str);
    EXPECT_EQ(effect.fbos[rstd::usize()].width, rstd::u32(64));
    EXPECT_EQ(effect.fbos[rstd::usize()].height, rstd::u32(36));
    ASSERT_TRUE(effect.fbos[rstd::usize()].clear.is_some());
    EXPECT_FLOAT_EQ((*effect.fbos[rstd::usize()].clear)[rstd::usize(3)], 0.0f);
    EXPECT_EQ(effect.fbos[rstd::usize(1)].name, "_rt_FullCompoBuffer1"_str);
    EXPECT_EQ(effect.passes[rstd::usize()].target, "_rt_FullCompoBuffer1"_str);
    ASSERT_EQ(effect.passes[rstd::usize()].bind.len(), rstd::usize(1));
    ASSERT_EQ(effect.passes[rstd::usize(1)].bind.len(), rstd::usize(1));
    EXPECT_EQ(effect.passes[rstd::usize()].bind[rstd::usize()].name, "previous"_str);
    EXPECT_EQ(effect.passes[rstd::usize(1)].bind[rstd::usize()].name, "_rt_FullCompoBuffer1"_str);
}

TEST(ImageEffectJson, FailedEffectsAreAbsentFromParsedObjects) {
    auto image_json = owe::ParseJson(R"({
        "image": "models/util/fullscreenlayer.json",
        "effects": [
            {"file": "effects/_empty/effect.json", "visible": true},
            {"file": "effects/missing/effect.json", "visible": true}
        ]
    })"_str);
    auto shape_json = owe::ParseJson(R"({
        "shape": "rectangle",
        "origin": [0.0, 0.0, 0.0],
        "angles": [0.0, 0.0, 0.0],
        "scale": [1.0, 1.0, 1.0],
        "effects": [
            {"file": "effects/_empty/effect.json", "visible": true},
            {"file": "effects/missing/effect.json", "visible": true}
        ]
    })"_str);
    ASSERT_TRUE(image_json.is_ok());
    ASSERT_TRUE(shape_json.is_ok());

    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets.is_ok());
    auto effect_assets = owe::fs::make_physical_fs(owe::fs::Path(
        rstd::cppstd::as_str(std::string(WAYWALLEN_ASSETS_DIR) + "/effects/_empty").unwrap()));
    ASSERT_TRUE(effect_assets.is_ok());
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, std::move(assets).unwrap_unchecked()).is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, std::move(effect_assets).unwrap_unchecked()).is_ok());

    owe::wpscene::ImageObject image;
    ASSERT_TRUE(image.FromJson(image_json.unwrap(), vfs));
    ASSERT_EQ(image.effects.len(), rstd::usize(1));
    EXPECT_FALSE(image.effects[rstd::usize()].materials.is_empty());

    owe::wpscene::ShapeObject shape;
    ASSERT_TRUE(shape.FromJson(shape_json.unwrap(), vfs, owe::wpscene::kSceneVersionUnknown));
    ASSERT_EQ(shape.effects.len(), rstd::usize(1));
    EXPECT_FALSE(shape.effects[rstd::usize()].materials.is_empty());
}

namespace
{

const std::vector<owe::testing::WorkshopProbe>& AllWorkshopProbes() {
    static const auto v = owe::testing::EnumerateWorkshopProbes(WAYWALLEN_WORKSHOP_DIR);
    return v;
}

const std::vector<std::string>& ObservedPkgVersionStamps() {
    static const auto v = [] {
        std::set<std::string> uniq;
        for (const auto& p : AllWorkshopProbes())
            if (! p.pkg_stamp.empty()) uniq.insert(p.pkg_stamp);
        return std::vector<std::string>(uniq.begin(), uniq.end());
    }();
    return v;
}

} // namespace

void CheckPkgVersionParse(const std::string& stamp) {
    std::size_t hits = 0;
    for (const auto& p : AllWorkshopProbes()) {
        if (p.pkg_stamp != stamp) continue;
        ++hits;
        SCOPED_TRACE("workshop " + p.id + " " + p.pkg_stamp);

        auto r = owe::testing::ProbeSceneParse(p.dir);
        EXPECT_TRUE(r.ok) << "ProbeSceneParse failed: " << r.error;
        EXPECT_EQ(r.pkg_version, p.pkg_version) << "pkg_version mismatch for " << p.id;
    }
    EXPECT_GT(hits, 0u) << "no workshops for " << stamp;
}

TEST(ScenePkgVersionParseTest, AllWorkshopsParseAtExplicitVersion) {
    for (const auto& stamp : ObservedPkgVersionStamps()) CheckPkgVersionParse(stamp);
}

TEST(SceneParseSmoke, EnumeratesNonEmpty) {
    EXPECT_FALSE(AllWorkshopProbes().empty());
    EXPECT_FALSE(ObservedPkgVersionStamps().empty());
}

TEST(SceneDocumentLoading, VersionStampPreservesStrictUnsignedGrammar) {
    using owe::wpscene::ParsePkgVersionStamp;
    EXPECT_EQ(ParsePkgVersionStamp("PKGV0001"_str), 1);
    EXPECT_EQ(ParsePkgVersionStamp("PKGV65535"_str), 65535);
    EXPECT_EQ(ParsePkgVersionStamp("PKGV00000023"_str), 23);
    for (auto invalid : rstd::array<rstd::ref<rstd::str>, 11> { ""_str,
                                                                "PKGV"_str,
                                                                "pkgv23"_str,
                                                                " PKGV23"_str,
                                                                "PKGV+23"_str,
                                                                "PKGV-1"_str,
                                                                "PKGV23 "_str,
                                                                "PKGV23x"_str,
                                                                "PKGV65536"_str,
                                                                "PKGV999999999999999999999"_str,
                                                                "PKGV23\0tail"_str }) {
        EXPECT_EQ(ParsePkgVersionStamp(invalid), owe::wpscene::kSceneVersionUnknown);
    }
}

TEST(SceneDocumentLoading, NativePathsShareDocumentParsingAndRejectInvalidInputs) {
    auto temporary = rstd::fs::TempDir::make("owe-scene-document"_str).unwrap();
    auto root      = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    auto source    = root.join("scene.JsOn"_str);
    auto content   = R"({"camera":{},"general":{},"objects":[{"id":7,"name":"kept"}]})"_str;
    ASSERT_TRUE(rstd::fs::write(source.as_path(), content->as_bytes()).is_ok());

    auto direct = owe::wpscene::LoadSceneDocumentFromSource(source.as_path());
    ASSERT_TRUE(direct.is_some());
    ASSERT_EQ(direct->objects.len(), rstd::usize(1));
    EXPECT_EQ(direct->objects[rstd::usize()].metadata.name, "kept"_str);
    EXPECT_EQ(direct->metadata.pkg_version, owe::wpscene::kSceneVersionUnknown);

    owe::fs::VFS vfs;
    auto         mount = owe::fs::make_physical_fs(temporary.path());
    ASSERT_TRUE(mount.is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(mount).unwrap()).is_ok());
    auto mounted =
        owe::wpscene::LoadSceneDocumentFromVfs(vfs, owe::fs::Path("/assets/scene.JsOn"_str), 23);
    ASSERT_TRUE(mounted.is_some());
    EXPECT_EQ(mounted->metadata.pkg_version, 23);
    ASSERT_EQ(mounted->objects.len(), rstd::usize(1));
    EXPECT_EQ(mounted->objects[rstd::usize()].metadata.id, rstd::i32(7));

    auto unsupported = root.join("scene.txt"_str);
    ASSERT_TRUE(rstd::fs::write(unsupported.as_path(), content->as_bytes()).is_ok());
    EXPECT_TRUE(owe::wpscene::LoadSceneDocumentFromSource(unsupported.as_path()).is_none());
    EXPECT_TRUE(owe::wpscene::LoadSceneDocumentFromSource(root.join("missing.json"_str).as_path())
                    .is_none());
    ASSERT_TRUE(rstd::fs::write(source.as_path(), "{"_bytes).is_ok());
    EXPECT_TRUE(owe::wpscene::LoadSceneDocumentFromSource(source.as_path()).is_none());
    EXPECT_TRUE(
        owe::wpscene::LoadSceneDocumentFromVfs(vfs, owe::fs::Path("/assets/scene.JsOn"_str), 23)
            .is_none());
}

TEST(SceneAssetPaths, ImageMetadataAndObjectOwnNativeResourceNames) {
    auto temporary     = rstd::fs::TempDir::make("owe-scene-assets"_str).unwrap();
    auto root          = rstd::path::PathBuf::from(temporary.path().as_os_str().to_os_string());
    auto image_path    = root.join("image.json"_str);
    auto material_path = root.join("material.json"_str);
    ASSERT_TRUE(rstd::fs::write(
                    image_path.as_path(),
                    R"({"material":"material.json","puppet":"model.mdl","solidlayer":true})"_bytes)
                    .is_ok());
    ASSERT_TRUE(rstd::fs::write(
                    material_path.as_path(),
                    R"({"passes":[{"shader":"genericimage","textures":["texture-name"]}]})"_bytes)
                    .is_ok());
    owe::fs::VFS vfs;
    auto         mount = owe::fs::make_physical_fs(temporary.path());
    ASSERT_TRUE(mount.is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(mount).unwrap()).is_ok());

    auto info = owe::wpscene::LoadImageAssetInfo(vfs, "image.json"_str);
    ASSERT_TRUE(info.is_some());
    EXPECT_TRUE(info->solid_layer);
    EXPECT_TRUE(info->size.is_none());
    EXPECT_EQ(info->first_texture, "texture-name"_str);

    owe::wpscene::ImageObject image;
    ASSERT_TRUE(image.FromAsset("image.json"_str, { 4.0f, 8.0f }, vfs, 23));
    EXPECT_EQ(image.image, "image.json"_str);
    EXPECT_EQ(image.material_path, "material.json"_str);
    EXPECT_EQ(image.puppet, "model.mdl"_str);

    ASSERT_TRUE(rstd::fs::write(image_path.as_path(),
                                R"({"width":16,"height":32,"material":"missing.json"})"_bytes)
                    .is_ok());
    info = owe::wpscene::LoadImageAssetInfo(vfs, "image.json"_str);
    ASSERT_TRUE(info.is_some());
    ASSERT_TRUE(info->size.is_some());
    EXPECT_FLOAT_EQ((*info->size)[rstd::usize(0)], 16.0f);
    EXPECT_FLOAT_EQ((*info->size)[rstd::usize(1)], 32.0f);
    EXPECT_TRUE(info->first_texture.is_empty());
    EXPECT_EQ(image.material_path, "material.json"_str);
}

TEST(SceneAssetPaths, ModelCameraAndClipRetainTheirReparseSemantics) {
    owe::fs::VFS vfs;
    auto         source =
        rstd::json::from_str(
            R"({"model":"mesh.mdl","camera":"main","path":"motion.json","name":"clip"})"_str)
            .unwrap();
    owe::wpscene::ModelObject    model;
    owe::wpscene::CameraObject   camera;
    owe::wpscene::CameraPathClip clip;
    ASSERT_TRUE(model.FromJson(source, vfs));
    ASSERT_TRUE(camera.FromJson(source, vfs));
    ASSERT_TRUE(clip.FromJson(source));
    source = owe::Json {};
    EXPECT_EQ(model.model, "mesh.mdl"_str);
    EXPECT_EQ(camera.camera, "main"_str);
    EXPECT_EQ(camera.path, "motion.json"_str);
    EXPECT_EQ(clip.name, "clip"_str);

    auto empty = rstd::json::from_str("{}"_str).unwrap();
    ASSERT_TRUE(model.FromJson(empty, vfs));
    ASSERT_TRUE(camera.FromJson(empty, vfs));
    ASSERT_TRUE(clip.FromJson(empty));
    EXPECT_EQ(model.model, "mesh.mdl"_str);
    EXPECT_EQ(camera.path, "motion.json"_str);
    EXPECT_TRUE(clip.name.is_empty());
}
namespace
{

// Parses one image layer carrying the depthshimmer effect (its `u_speed` uniform has the
// generic material key "speed") and returns how many project-property bindings exist for "speed".
rstd::usize CountSpeedPropertyBindings(rstd::ref<rstd::str> effect_constants) {
    using namespace rstd::prelude;
    auto document = owe::wpscene::ParseSceneDocumentJson(rstd::format(R"JSON({{
        "camera": {{}},
        "general": {{"orthogonalprojection": {{"width": 128, "height": 128}}}},
        "objects": [{{
            "id": 1, "name": "image", "image": "models/util/solidlayer.json",
            "origin": "64 64 0", "size": "128 128", "scale": "1 1 1",
            "effects": [{{"file": "effects/depthshimmer/effect.json", "passes": [{{"id": 0, "constantshadervalues": {{{}}}}}]}}]
        }}]
    }})JSON",
                                                                      effect_constants)
                                                             .as_str(),
                                                         owe::wpscene::kSceneVersionUnknown);
    if (document.is_none()) return rstd::usize(9999);
    auto assets_path =
        rstd::path::PathBuf::from(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap());
    if (rstd::fs::metadata(assets_path.as_path()).is_err()) {
        assets_path = rstd::path::PathBuf::from("../assets"_str);
    }
    auto assets  = owe::fs::make_physical_fs(assets_path.as_path());
    auto effects = owe::fs::make_physical_fs(
        assets_path.join(owe::fs::Path("effects/depthshimmer"_str)).as_path());
    if (assets.is_err() || effects.is_err()) return rstd::usize(9999);
    owe::fs::VFS vfs;
    (void)vfs.mount("/assets"_str, rstd::move(assets).unwrap());
    (void)vfs.mount("/assets"_str, rstd::move(effects).unwrap());
    wavsen::audio::SoundManager sound;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "speed-binding"_str,
        rstd::ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        rstd::mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        rstd::mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound)));
    if (parsed.is_err()) return rstd::usize(9999);
    auto scene = rstd::move(parsed).unwrap();
    return scene.scene->ShaderUserBindings("speed"_str).len();
}

struct VolumeProbeState {
    float volume { 1.0f };
};
struct VolumeProbe {
    owe::SceneRef<VolumeProbeState> state;
    void                            Play() const {}
    void                            Stop() const {}
    void                            Pause() const {}
    bool                            IsPlaying() const { return true; }
    void                            SetVolume(float v) const { state->volume = v; }
};
} // namespace

TEST(EffectUserBinding, AuthoredEffectConstantIsNotOverriddenByEqualNamedProperty) {
    // Without an authored constant the effect follows a project property named "speed" ...
    EXPECT_EQ(CountSpeedPropertyBindings(""_str), rstd::usize(1));
    // ... but an effect that authors its own "speed" must keep it (a wallpaper property that
    // happens to share the generic key must not override it).
    EXPECT_EQ(CountSpeedPropertyBindings("\"speed\": 2.0"_str), rstd::usize());
}

TEST(SceneNodeSound, NonFiniteVolumeIsIgnored) {
    using namespace rstd::prelude;
    auto           state = owe::SceneRef<VolumeProbeState>::make();
    owe::SceneNode node;
    node.SetSoundControl(
        rstd::sync::Arc<rstd::dyn<owe::SceneSoundControl>>::make(VolumeProbe { state.clone() }));
    node.SetVolume(0.5f);
    // A NaN volume (script assigns `undefined`) would silence every app sharing the audio sink.
    node.SetVolume(std::nanf(""));
    node.SetVolume(INFINITY);
    EXPECT_FLOAT_EQ(node.Volume(), 0.5f);
    EXPECT_FLOAT_EQ(state->volume, 0.5f);
}

TEST(SceneShaderCompile, CompileSceneShaderVariantAcceptsPreprocessorInsideMixArguments) {
    owe::SceneShaderVariantDesc desc;
    desc.scene_id    = "mix-preprocessor-args-test"_Str;
    desc.shader_name = "mix-preprocessor-args-test"_Str;
    desc.stages.push(owe::SceneShaderVariantStage {
        .stage      = owe::ShaderType::VERTEX,
        .source_key = "/assets/shaders/mix-preprocessor-args-test.vert"_Str,
        .source     = R"(
attribute vec3 a_Position;
varying vec2 v_TexCoord;
void main() {
    v_TexCoord = a_Position.xy;
    gl_Position = vec4(a_Position, 1.0);
}
)"_Str,
    });
    desc.stages.push(owe::SceneShaderVariantStage {
        .stage      = owe::ShaderType::FRAGMENT,
        .source_key = "/assets/shaders/mix-preprocessor-args-test.frag"_Str,
        .source     = R"(
varying vec2 v_TexCoord;
void main() {
    // Workshop shaders put #if blocks inside the arguments of mix().
    vec4 color = mix(vec4(0.0),
#if SPRITESHEET
                     vec4(1.0, 0.0, 0.0, 1.0),
#else
                     vec4(0.0, 1.0, 0.0, 1.0),
#endif
                     v_TexCoord.x);
    gl_FragColor = color;
}
)"_Str,
    });

    owe::fs::VFS vfs;
    const auto   result = owe::ShaderParser::CompileSceneShaderVariant(desc, vfs);

    ASSERT_TRUE(result.ok) << rstd::cppstd::as_string_view(result.error.as_str());
    ASSERT_TRUE(result.shader);
}
