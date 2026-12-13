#include <rstd/test/gtest.hpp>

import rstd;
import rstd.cppstd;
import eigen;
import wescene.types;
import wescene.json;
import wescene.scene;
import wescene.model_data;
import wescene.text;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cppstd::as_str;
using rstd::sync::Arc;

namespace
{

owe::SceneRef<owe::SceneMesh> MakeSingleSubmesh(std::string name) {
    auto mesh = owe::SceneRef<owe::SceneMesh>::make();

    owe::SceneMaterial material;
    material.name = rstd::into(rstd::cppstd::as_str(name).unwrap());
    mesh->AddMaterial(std::move(material));

    owe::SceneMesh::Submesh submesh;
    submesh.material_slot = u32();
    mesh->Submeshes().push(std::move(submesh));
    return mesh;
}

class FakeImageParser {
public:
    auto Retention(ref<str>) const -> owe::ImageRetention { return owe::ImageRetention::Source; }
    auto Describe(ref<str> name) const -> Result<owe::ImageDescription, owe::ImageParseError> {
        auto                  header = ParseHeader(name).unwrap();
        owe::ImageDescription result { .header = rstd::move(header) };
        result.slots.push({ 64, 32, usize(1) });
        return Ok(rstd::move(result));
    }
    bool content {};
    auto Parse(ref<str>) const -> Result<Arc<owe::Image>, owe::ImageParseError> {
        if (content) {
            auto parsed          = Arc<owe::Image>::make();
            auto target          = parsed.get_mut().unwrap();
            target->header.width = 32;
            vrento::Image::Slot parsed_slot;
            parsed_slot.width  = 32;
            parsed_slot.height = 16;
            parsed_slot.mipmaps.push(owe::ImageData { .width = 32, .height = 16 });
            target->content.get_mut().unwrap()->slots.push(rstd::move(parsed_slot));
            return Ok(rstd::move(parsed));
        }
        return Err(owe::ImageParseError {
            .kind    = owe::ImageParseErrorKind::MissingContent,
            .message = String::make("missing fake image"_str),
        });
    }
    auto ParseMany(slice<String> names) const
        -> Vec<Result<Arc<owe::Image>, owe::ImageParseError>> {
        auto images =
            Vec<Result<Arc<owe::Image>, owe::ImageParseError>>::with_capacity(names.len());
        for (usize index {}; index < names.len(); ++index) {
            images.push(Parse(names[index].as_str()));
        }
        return images;
    }
    auto ParseHeader(ref<str>) const -> Result<owe::ImageHeader, owe::ImageParseError> {
        owe::ImageHeader header;
        header.width  = 64;
        header.height = 32;
        return Ok(rstd::move(header));
    }
};

struct FakeSceneExtension {
    int value { 0 };
};

} // namespace

TEST(SceneExtensions, StoresAndReplacesTypedOwners) {
    owe::Scene scene;
    scene.InstallExtension(Box<FakeSceneExtension>::make(FakeSceneExtension { .value = 7 }));

    auto extension = scene.Extension<FakeSceneExtension>();
    ASSERT_TRUE(extension.is_some());
    EXPECT_EQ((**extension).value, 7);

    auto mutable_extension = scene.ExtensionMut<FakeSceneExtension>();
    ASSERT_TRUE(mutable_extension.is_some());
    (**mutable_extension).value = 11;
    EXPECT_EQ((**scene.Extension<FakeSceneExtension>()).value, 11);

    scene.InstallExtension(Box<FakeSceneExtension>::make(FakeSceneExtension { .value = 13 }));
    EXPECT_EQ((**scene.Extension<FakeSceneExtension>()).value, 13);
}

TEST(SceneLights, OwnsRegisteredLightsBehindBorrowedViews) {
    owe::Scene scene;
    auto       light =
        scene.RegisterLight(Box<owe::SceneLight>::make(owe::SceneLight::Desc { .radius = 4.0f }));
    light->setRuntimeVisible(false);

    auto lights = scene.Lights();
    ASSERT_EQ(lights.len(), usize(1));
    EXPECT_FLOAT_EQ(lights[usize()]->radius(), 4.0f);
    EXPECT_FALSE(lights[usize()]->runtimeVisible());
}

TEST(SceneMesh, CloneInstanceSharesGeometryAndOwnsMaterials) {
    auto source = MakeSingleSubmesh("source");
    auto clone  = source->CloneInstance();

    ASSERT_EQ(source->Submeshes().len().to_primitive(), 1u);
    ASSERT_EQ(clone->Submeshes().len().to_primitive(), 1u);
    ASSERT_EQ(source->MaterialSlots().len().to_primitive(), 1u);
    ASSERT_EQ(clone->MaterialSlots().len().to_primitive(), 1u);
    EXPECT_EQ(&source->Submeshes()[usize(0)], &clone->Submeshes()[usize(0)]);
    EXPECT_NE(source->MaterialSlots()[usize()].as_ptr().as_raw_ptr(),
              clone->MaterialSlots()[usize()].as_ptr().as_raw_ptr());

    clone->MaterialSlots()[usize()]->name = "clone"_Str;
    EXPECT_EQ(source->MaterialSlots()[usize()]->name, "source"_str);
    EXPECT_EQ(clone->MaterialSlots()[usize()]->name, "clone"_str);
}

TEST(SceneMesh, CloneKeepsGeometryAfterSourceDestructionAndCanReplaceIt) {
    auto clone = [] {
        auto source = MakeSingleSubmesh("source");
        return source->CloneInstance();
    }();
    ASSERT_EQ(clone->Submeshes().len(), usize(1));
    EXPECT_EQ(clone->Material()->name, "source"_str);

    {
        auto replacement = MakeSingleSubmesh("replacement");
        replacement->Submeshes().emplace_back();
        clone->ChangeMeshDataFrom(*replacement);
        EXPECT_EQ(&clone->Submeshes()[usize()], &replacement->Submeshes()[usize()]);
    }
    EXPECT_EQ(clone->Submeshes().len(), usize(2));
    EXPECT_EQ(clone->Material()->name, "source"_str);
}

TEST(SceneMesh, NodeReleasesReplacedMeshAndOwnsCurrentMesh) {
    auto previous = owe::SceneRef<owe::SceneMesh>::Weak {};
    auto current  = owe::SceneRef<owe::SceneMesh>::Weak {};
    {
        owe::SceneNode node;
        EXPECT_EQ(node.Mesh(), nullptr);
        auto mesh = MakeSingleSubmesh("previous");
        previous  = mesh.downgrade();
        node.AddMesh(rstd::move(mesh));
        EXPECT_TRUE(previous.upgrade());
        auto replacement = MakeSingleSubmesh("current");
        current          = replacement.downgrade();
        node.AddMesh(rstd::move(replacement));
        EXPECT_TRUE(! previous.upgrade());
        ASSERT_NE(node.Mesh(), nullptr);
        EXPECT_EQ(node.Mesh()->Material()->name, "current"_str);
    }
    EXPECT_TRUE(! current.upgrade());
}

TEST(SceneModelData, RejectsInvalidShapeUpdateWithoutPartialWrites) {
    const array<float, 9>     original { 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f };
    const array<float, 9>     changed { 9.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f };
    const array<float, 3>     invalid { 0.0f, 0.0f, 0.0f };
    Vec<owe::SceneModelShape> shapes;
    for (int i = 0; i < 2; ++i) {
        owe::SceneModelShape shape { .vertices         = original.as_slice(),
                                     .material         = "test"_Str,
                                     .dynamic_vertices = true };
        shape.attributes.push({ "a_Position"_Str, owe::VertexType::FLOAT3, false });
        shapes.push(rstd::move(shape));
    }
    auto model  = owe::SceneModelData::Create(rstd::move(shapes)).unwrap();
    auto first  = model->Instantiate();
    auto second = model->Instantiate();
    const array<owe::SceneModelUpdate, 2> rejected {
        owe::SceneModelUpdate { .vertices = Some(changed.as_slice()) },
        owe::SceneModelUpdate { .vertices = Some(invalid.as_slice()) },
    };
    EXPECT_TRUE(model->ApplyData(rejected.as_slice()).is_err());
    EXPECT_FLOAT_EQ(first->Submeshes()[usize()].vertex_arrays[usize()].Data()[0], 0.0f);
    EXPECT_FALSE(first->Dirty().load());
    EXPECT_FALSE(second->Dirty().load());
    const array<owe::SceneModelUpdate, 2> accepted {
        owe::SceneModelUpdate { .vertices = Some(changed.as_slice()) },
        owe::SceneModelUpdate {},
    };
    EXPECT_TRUE(model->ApplyData(accepted.as_slice()).is_ok());
    EXPECT_FLOAT_EQ(first->Submeshes()[usize()].vertex_arrays[usize()].Data()[0], 9.0f);
    EXPECT_FLOAT_EQ(second->Submeshes()[usize()].vertex_arrays[usize()].Data()[0], 9.0f);
    EXPECT_FLOAT_EQ(first->Submeshes()[usize(1)].vertex_arrays[usize()].Data()[0], 0.0f);
    EXPECT_TRUE(first->Dirty().load());
    EXPECT_TRUE(second->Dirty().load());
}

TEST(SceneMesh, ConsumesOnlyRequestedDirtyFlags) {
    owe::SceneMesh mesh;
    mesh.SetDirty(owe::SceneMeshDirtyData | owe::SceneMeshDirtyLayout);
    EXPECT_EQ(mesh.ConsumeDirtyFlags(owe::SceneMeshDirtyData), owe::SceneMeshDirtyData);
    EXPECT_EQ(mesh.DirtyFlags(), owe::SceneMeshDirtyLayout);
    EXPECT_TRUE(mesh.Dirty().load());
    EXPECT_EQ(mesh.ConsumeDirtyFlags(), owe::SceneMeshDirtyLayout);
    EXPECT_EQ(mesh.DirtyFlags(), owe::SceneMeshDirtyNone);
    EXPECT_FALSE(mesh.Dirty().load());
}

TEST(SceneMaterial, CopyKeepsShaderAliveUntilLastOwnerIsDestroyed) {
    auto weak = rstd::sync::Weak<owe::SceneShader>::make();
    {
        owe::SceneMaterial copy;
        {
            owe::SceneMaterial source;
            auto               shader =
                Arc<owe::SceneShader>::make(owe::SceneShaderDesc { .name = "shared"_Str });
            weak                       = shader.downgrade();
            source.customShader.shader = Some(rstd::move(shader));
            copy                       = source;
            ASSERT_TRUE(copy.customShader.shader);
            EXPECT_EQ((*copy.customShader.shader).as_ptr().as_raw_ptr(),
                      (*source.customShader.shader).as_ptr().as_raw_ptr());
        }
        EXPECT_TRUE(weak.upgrade());
        EXPECT_EQ((*copy.customShader.shader)->name.as_str(), "shared"_str);
    }
    EXPECT_TRUE(! weak.upgrade());
}

TEST(SceneResourceIndex, KeepsNamedIdentitiesWhenEarlierNamesAreAdded) {
    owe::Scene scene;
    scene.RegisterTexture(String::make("z/texture"_str),
                          owe::SceneTexture { .url = "z/texture"_Str });
    scene.RegisterRenderTarget(String::make("z/target"_str),
                               owe::SceneRenderTarget { .width = i32(37), .height = i32(19) });
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(37, 19, -1.0, 1.0));
    scene.RegisterCamera(String::make("z/camera"_str), camera.clone());
    scene.RebuildResourceIndex();
    auto texture_id = scene.ResourceIndex().textureId("z/texture"_str).unwrap();
    auto target_id  = scene.ResourceIndex().renderTargetId("z/target"_str).unwrap();
    auto camera_id  = scene.ResourceIndex().cameraId("z/camera"_str).unwrap();
    scene.RegisterTexture(String::make("a/texture"_str),
                          owe::SceneTexture { .url = "a/texture"_Str });
    scene.RegisterRenderTarget(String::make("a/target"_str),
                               owe::SceneRenderTarget { .width = i32(1), .height = i32(1) });
    scene.RegisterCamera(
        String::make("a/camera"_str),
        owe::SceneRef<owe::SceneCamera>::make(owe::SceneCamera::MakeOrthographic(1, 1, -1.0, 1.0)));
    scene.RebuildResourceIndex();
    EXPECT_EQ(scene.ResourceIndex().textureId("z/texture"_str).unwrap(), texture_id);
    EXPECT_EQ(scene.ResourceIndex().renderTargetId("z/target"_str).unwrap(), target_id);
    EXPECT_EQ(scene.ResourceIndex().cameraId("z/camera"_str).unwrap(), camera_id);
    ASSERT_NE(scene.ResourceIndex().texture(texture_id), nullptr);
    EXPECT_EQ(scene.ResourceIndex().texture(texture_id)->url, "z/texture"_str);
    ASSERT_NE(scene.ResourceIndex().renderTarget(target_id), nullptr);
    EXPECT_EQ(scene.ResourceIndex().renderTarget(target_id)->width, i32(37));
    EXPECT_EQ(scene.ResourceIndex().camera(camera_id), camera.as_ptr());
}

TEST(SceneResourceIndex, ResolvesDrawItemsAndNamedResources) {
    owe::Scene scene;
    scene.RootMut()->ID() = rstd::i32(1);
    EXPECT_EQ(scene.Root()->ID(), rstd::i32(1));
    scene.RegisterTexture(String::make("tex/main"_str),
                          owe::SceneTexture { .url = "tex/main"_Str });
    scene.RegisterRenderTarget(String::make("_rt_default"_str),
                               owe::SceneRenderTarget { .width = i32(1920), .height = i32(1080) });
    auto default_camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(1920, 1080, -1.0, 1.0));
    scene.RegisterCamera(String::make("default"_str), default_camera.clone());

    auto child      = owe::SceneRef<owe::SceneNode>::make();
    child->ID()     = rstd::i32(2);
    auto child_mesh = MakeSingleSubmesh("child-material");
    child->AddMesh(child_mesh.clone());
    scene.RootMut()->AppendChild(child.clone());

    auto post_node  = owe::SceneRef<owe::SceneNode>::make();
    post_node->ID() = rstd::i32(3);
    auto post_mesh  = MakeSingleSubmesh("post-material");
    post_node->AddMesh(post_mesh.clone());

    auto post = rstd::boxed::Box<owe::ScenePostProcess>::make();
    post->steps.push(owe::ScenePostProcessStep::Pass(
        owe::ScenePostProcessPass { .node = post_node.clone(), .output = "_rt_post"_Str }));
    (void)scene.RegisterPostProcess(rstd::move(post));
    ASSERT_EQ(scene.PostProcesses().len(), usize(1));

    scene.RebuildResourceIndex();
    const auto& index = scene.ResourceIndex();

    auto child_node_id = index.nodeId(*child.as_ptr());
    ASSERT_TRUE(child_node_id.is_some());
    EXPECT_EQ(index.node(*child_node_id), child.as_ptr());

    auto child_draw_id = index.drawItemFor(*child_node_id, rstd::u32());
    ASSERT_TRUE(child_draw_id.is_some());

    auto child_draw = index.resolve(*child_draw_id);
    ASSERT_TRUE(child_draw.is_some());
    EXPECT_EQ(child_draw->node, child.as_ptr());
    EXPECT_EQ(child_draw->mesh, child_mesh.as_ptr().as_raw_ptr());
    EXPECT_EQ(child_draw->material, child_mesh->MaterialSlots()[usize()].as_ptr().as_raw_ptr());
    EXPECT_EQ(child_draw->submesh, &child_mesh->Submeshes()[usize(0)]);

    auto post_node_id = index.nodeId(*post_node.as_ptr());
    ASSERT_TRUE(post_node_id.is_some());
    auto post_draw_id = index.drawItemFor(*post_node_id, rstd::u32());
    ASSERT_TRUE(post_draw_id.is_some());
    EXPECT_EQ(index.resolve(*post_draw_id)->material,
              post_mesh->MaterialSlots()[usize()].as_ptr().as_raw_ptr());

    auto texture_id = index.textureId("tex/main"_str);
    ASSERT_TRUE(texture_id.is_some());
    EXPECT_EQ(index.texture(*texture_id)->url, "tex/main"_str);

    auto rt_id = index.renderTargetId("_rt_default"_str);
    ASSERT_TRUE(rt_id.is_some());
    EXPECT_EQ(index.renderTarget(*rt_id)->width, i32(1920));
    EXPECT_EQ(index.mutableRenderTarget(*rt_id)->height, i32(1080));

    auto camera_id = index.cameraId("default"_str);
    ASSERT_TRUE(camera_id.is_some());
    EXPECT_EQ(index.camera(*camera_id), default_camera.as_ptr());

    owe::Scene other_scene;
    other_scene.RebuildResourceIndex();
    EXPECT_EQ(other_scene.ResourceIndex().node(*child_node_id), nullptr);
    EXPECT_TRUE(other_scene.ResourceIndex().resolve(*child_draw_id).is_none());
}

TEST(SceneResourceIndex, RebuildPicksUpNewRenderTargets) {
    owe::Scene scene;
    EXPECT_TRUE(scene.RefreshResourceIndex());
    EXPECT_TRUE(scene.ResourceIndex().renderTargetId("_rt_link_7"_str).is_none());

    scene.RegisterRenderTarget(String::make("_rt_link_7"_str),
                               owe::SceneRenderTarget { .width = i32(64), .height = i32(32) });
    EXPECT_TRUE(scene.RefreshResourceIndex());

    auto id = scene.ResourceIndex().renderTargetId("_rt_link_7"_str);
    ASSERT_TRUE(id.is_some());
    ASSERT_NE(scene.ResourceIndex().mutableRenderTarget(*id), nullptr);
    EXPECT_EQ(scene.ResourceIndex().mutableRenderTarget(*id)->width, i32(64));
    EXPECT_EQ(scene.ResourceIndex().renderTarget(*id)->height, i32(32));
    EXPECT_FALSE(scene.RefreshResourceIndex());
}

TEST(SceneResourceIndex, VisibilityKeepsDrawIndexAndTreeEditsRefreshIt) {
    owe::Scene scene;
    auto       node = owe::SceneRef<owe::SceneNode>::make();
    node->AddMesh(MakeSingleSubmesh("first"));
    scene.RootMut()->AppendChild(node.clone());
    EXPECT_TRUE(scene.RefreshResourceIndex());
    auto id   = scene.ResourceIndex().nodeId(*node).unwrap();
    auto draw = scene.ResourceIndex().drawItemFor(id, u32()).unwrap();

    EXPECT_TRUE(scene.SetNodeVisible(*node, false));
    auto snapshot = owe::ExtractRenderSceneSnapshot(scene);
    EXPECT_TRUE(snapshot.renderItemFor(draw));
    EXPECT_FALSE(scene.RefreshResourceIndex());

    auto second = owe::SceneRef<owe::SceneNode>::make();
    second->AddMesh(MakeSingleSubmesh("second"));
    scene.RootMut()->AppendChild(second.clone());
    EXPECT_TRUE(scene.RefreshResourceIndex());
    auto second_id = scene.ResourceIndex().nodeId(*second).unwrap();
    EXPECT_TRUE(scene.RootMut()->RemoveChild(*node));
    EXPECT_TRUE(scene.RefreshResourceIndex());
    EXPECT_TRUE(scene.ResourceIndex().resolve(draw).is_none());
    EXPECT_EQ(scene.ResourceIndex().node(second_id), second.as_ptr());
    EXPECT_FALSE(scene.RefreshResourceIndex());
}

TEST(SceneResourceIndex, RefreshesEffectDrawWhenResolutionChangesItsSubmeshes) {
    owe::Scene scene;
    auto       root = scene.RootMut();
    auto       layer =
        owe::SceneRef<owe::SceneNodeLayer>::make(root.as_raw_ptr(), 16.0f, 16.0f, "_rt_effect"_str);
    auto node = owe::SceneRef<owe::SceneNode>::make();
    auto mesh = MakeSingleSubmesh("effect");
    mesh->Submeshes().clear();
    node->AddMesh(mesh.clone());
    auto effect = owe::SceneRef<owe::SceneImageEffect>::make();
    effect->AddNode(owe::SceneImageEffectNode { .sceneNode = node.clone() });
    layer->AddEffect(effect);
    root->AttachLayer(layer.clone());
    EXPECT_TRUE(scene.RefreshResourceIndex());
    auto id = scene.ResourceIndex().nodeId(*node).unwrap();
    EXPECT_FALSE(scene.ResourceIndex().drawItemFor(id, u32()));

    auto geometry = MakeSingleSubmesh("effect-geometry");
    layer->ResolveEffect(*geometry, ""_str);
    EXPECT_TRUE(scene.RefreshResourceIndex());
    auto draw = scene.ResourceIndex().drawItemFor(id, u32()).unwrap();
    EXPECT_EQ(scene.ResourceIndex().resolve(draw)->node, node.as_ptr());
    layer->ResolveEffect(*geometry, ""_str);
    EXPECT_FALSE(scene.RefreshResourceIndex());
}

TEST(SceneResourceIndex, DrawLookupKeepsSubmeshHolesAndStableIds) {
    owe::Scene scene;
    auto       node                          = owe::SceneRef<owe::SceneNode>::make();
    auto       mesh                          = MakeSingleSubmesh("sparse");
    mesh->Submeshes()[usize()].material_slot = u32(1);
    mesh->Submeshes().push(owe::SceneMesh::Submesh {});
    node->AddMesh(mesh.clone());
    scene.AttachRuntimeNode(*scene.RootMut(), node.clone());
    auto node_id = scene.ResourceIndex().nodeId(*node).unwrap();
    EXPECT_TRUE(scene.ResourceIndex().drawItemFor(node_id, u32()).is_none());
    auto draw = scene.ResourceIndex().drawItemFor(node_id, u32(1)).unwrap();
    EXPECT_TRUE(scene.ResourceIndex().drawItemFor(node_id, u32(2)).is_none());

    auto replacement = MakeSingleSubmesh("replacement");
    replacement->Submeshes().push(owe::SceneMesh::Submesh {});
    node->AddMesh(replacement.clone());
    EXPECT_TRUE(scene.RefreshResourceIndex());
    EXPECT_TRUE(scene.ResourceIndex().drawItemFor(node_id, u32()));
    EXPECT_EQ(scene.ResourceIndex().drawItemFor(node_id, u32(1)).unwrap(), draw);
    EXPECT_EQ(scene.ResourceIndex().resolve(draw)->mesh, replacement.as_ptr().as_raw_ptr());
}

TEST(SceneResourceIndex, RuntimeAppendMatchesRebuildForSubtreeAndEffects) {
    owe::Scene scene;
    scene.RebuildResourceIndex();
    scene.RegisterTexture(String::make("runtime/texture"_str),
                          owe::SceneTexture { .url = "runtime/texture"_Str });
    scene.RegisterRenderTarget(String::make("runtime/target"_str),
                               owe::SceneRenderTarget { .width = i32(64), .height = i32(32) });
    scene.RegisterCamera(String::make("runtime/camera"_str),
                         owe::SceneRef<owe::SceneCamera>::make(
                             owe::SceneCamera::MakeOrthographic(64, 32, -1.0, 1.0)));

    auto root = owe::SceneRef<owe::SceneNode>::make();
    auto mesh = MakeSingleSubmesh("runtime-root");
    root->AddMesh(mesh.clone());
    auto child = owe::SceneRef<owe::SceneNode>::make();
    child->AddMesh(mesh.clone());
    root->AppendChild(child.clone());
    auto layer =
        owe::SceneRef<owe::SceneNodeLayer>::make(root.as_ptr(), 64.0f, 32.0f, "runtime/target"_str);
    auto prefill = owe::SceneRef<owe::SceneNode>::make();
    prefill->AddMesh(MakeSingleSubmesh("runtime-prefill"));
    layer->AddPrefillNode(owe::SceneImageEffectNode { .sceneNode = prefill.clone() });
    auto effect_node = owe::SceneRef<owe::SceneNode>::make();
    effect_node->AddMesh(MakeSingleSubmesh("runtime-effect"));
    auto effect = owe::SceneRef<owe::SceneImageEffect>::make();
    effect->AddNode(owe::SceneImageEffectNode { .sceneNode = effect_node.clone() });
    layer->AddEffect(effect);
    root->AttachLayer(layer.clone());
    scene.AttachRuntimeNode(*scene.RootMut(), root.clone());

    auto texture_id = scene.ResourceIndex().textureId("runtime/texture"_str);
    auto target_id  = scene.ResourceIndex().renderTargetId("runtime/target"_str);
    auto camera_id  = scene.ResourceIndex().cameraId("runtime/camera"_str);
    ASSERT_TRUE(texture_id.is_some());
    ASSERT_TRUE(target_id.is_some());
    ASSERT_TRUE(camera_id.is_some());
    auto root_id    = scene.ResourceIndex().nodeId(*root);
    auto child_id   = scene.ResourceIndex().nodeId(*child);
    auto prefill_id = scene.ResourceIndex().nodeId(*prefill);
    auto effect_id  = scene.ResourceIndex().nodeId(*effect_node);
    ASSERT_TRUE(root_id.is_some());
    ASSERT_TRUE(child_id.is_some());
    ASSERT_TRUE(prefill_id.is_some());
    ASSERT_TRUE(effect_id.is_some());
    auto root_draw    = scene.ResourceIndex().drawItemFor(*root_id, u32());
    auto child_draw   = scene.ResourceIndex().drawItemFor(*child_id, u32());
    auto prefill_draw = scene.ResourceIndex().drawItemFor(*prefill_id, u32());
    auto effect_draw  = scene.ResourceIndex().drawItemFor(*effect_id, u32());
    ASSERT_TRUE(root_draw.is_some());
    ASSERT_TRUE(child_draw.is_some());
    ASSERT_TRUE(prefill_draw.is_some());
    ASSERT_TRUE(effect_draw.is_some());
    EXPECT_EQ(scene.ResourceIndex().resolve(*root_draw)->mesh,
              scene.ResourceIndex().resolve(*child_draw)->mesh);

    scene.RebuildResourceIndex();
    EXPECT_EQ(scene.ResourceIndex().drawItemFor(*root_id, u32()), root_draw);
    EXPECT_EQ(scene.ResourceIndex().drawItemFor(*child_id, u32()), child_draw);
    EXPECT_EQ(scene.ResourceIndex().drawItemFor(*prefill_id, u32()), prefill_draw);
    EXPECT_EQ(scene.ResourceIndex().drawItemFor(*effect_id, u32()), effect_draw);
    EXPECT_EQ(scene.ResourceIndex().textureId("runtime/texture"_str), texture_id);
    EXPECT_EQ(scene.ResourceIndex().renderTargetId("runtime/target"_str), target_id);
    EXPECT_EQ(scene.ResourceIndex().cameraId("runtime/camera"_str), camera_id);
}

TEST(SceneIdentity, RemovesEffectsByOwnerWithoutRevivingOldHandles) {
    owe::Scene scene;
    auto       first     = owe::SceneRef<owe::SceneNode>::make();
    auto       second    = owe::SceneRef<owe::SceneNode>::make();
    auto       first_id  = scene.RegisterNode(*first);
    auto       second_id = scene.RegisterNode(*second);
    auto       first_layer =
        owe::SceneRef<owe::SceneNodeLayer>::make(first.as_ptr(), 64.0f, 32.0f, "first"_str);
    auto second_layer =
        owe::SceneRef<owe::SceneNodeLayer>::make(second.as_ptr(), 64.0f, 32.0f, "second"_str);
    auto first_effect   = owe::SceneRef<owe::SceneImageEffect>::make();
    auto second_effect  = owe::SceneRef<owe::SceneImageEffect>::make();
    first_effect->name  = "first"_Str;
    second_effect->name = "second"_Str;
    auto old_id         = scene.RegisterEffect(first_id, *first_layer, first_effect.clone());
    EXPECT_EQ(scene.RegisterEffect(first_id, *first_layer, first_effect.clone()), old_id);
    auto second_effect_id = scene.RegisterEffect(second_id, *second_layer, second_effect.clone());
    EXPECT_EQ(scene.RemoveNodeImageEffects(first_id), usize(1));
    EXPECT_TRUE(scene.ImageEffectName(owe::SceneImageEffectRef { .id = old_id }).is_empty());
    EXPECT_EQ(scene.ImageEffectName(owe::SceneImageEffectRef { .id = second_effect_id }),
              "second"_str);
    auto new_id = scene.RegisterEffect(first_id, *first_layer, first_effect.clone());
    EXPECT_NE(new_id, old_id);
    EXPECT_TRUE(scene.ImageEffectName(owe::SceneImageEffectRef { .id = old_id }).is_empty());
    EXPECT_EQ(scene.RegisterEffect(second_id, *second_layer, first_effect.clone()), new_id);
    EXPECT_EQ(scene.RemoveNodeImageEffects(first_id), usize());
    EXPECT_EQ(scene.RemoveNodeImageEffects(second_id), usize(2));
    EXPECT_TRUE(scene.ImageEffectName(owe::SceneImageEffectRef { .id = new_id }).is_empty());
    EXPECT_TRUE(
        scene.ImageEffectName(owe::SceneImageEffectRef { .id = second_effect_id }).is_empty());
}

TEST(SceneIdentity, DefersLayerDeletionAndRetainsNodesUntilGraphRetirement) {
    owe::Scene scene;
    scene.RebuildResourceIndex();
    auto layer     = owe::SceneRef<owe::SceneNode>::make();
    auto child     = owe::SceneRef<owe::SceneNode>::make();
    auto companion = owe::SceneRef<owe::SceneNode>::make();
    layer->AppendChild(child.clone());
    scene.AttachRuntimeNode(*scene.RootMut(), companion.clone());
    scene.AttachRuntimeNode(*scene.RootMut(), layer.clone());
    array<owe::SceneRef<owe::SceneNode>, 1> companions { companion.clone() };
    scene.RegisterLayerCompanions(*layer, companions.as_slice());
    auto layer_id     = scene.ResourceIndex().nodeId(*layer);
    auto child_id     = scene.ResourceIndex().nodeId(*child);
    auto companion_id = scene.ResourceIndex().nodeId(*companion);
    ASSERT_TRUE(layer_id.is_some());
    ASSERT_TRUE(child_id.is_some());
    ASSERT_TRUE(companion_id.is_some());
    usize removed {};
    scene.SetLayerRemovalObserver(
        Box<dyn<FnMut<void(owe::SceneNode&)>>>::make([&removed](owe::SceneNode&) {
            ++removed;
        }));
    EXPECT_TRUE(scene.RequestLayerDeletion(*layer));
    EXPECT_FALSE(scene.RequestLayerDeletion(*layer));
    EXPECT_EQ(layer->Parent(), scene.RootMut().as_raw_ptr());
    EXPECT_TRUE(scene.ResourceIndex().nodeId(*layer).is_some());
    scene.ProcessLayerDeletions();
    EXPECT_EQ(removed, usize(3));
    EXPECT_EQ(layer->Parent(), nullptr);
    EXPECT_EQ(companion->Parent(), nullptr);
    EXPECT_TRUE(scene.ResourceIndex().nodeId(*layer).is_none());
    EXPECT_TRUE(scene.ResourceIndex().nodeId(*child).is_none());
    EXPECT_TRUE(scene.ResourceIndex().nodeId(*companion).is_none());
    EXPECT_EQ(scene.ResourceIndex().node(*layer_id), nullptr);
    EXPECT_EQ(scene.ResourceIndex().node(*child_id), nullptr);
    EXPECT_EQ(scene.ResourceIndex().node(*companion_id), nullptr);
    auto weak = layer.downgrade();
    layer     = owe::SceneRef<owe::SceneNode>::make();
    EXPECT_TRUE(weak.upgrade());
    scene.ReleaseRetiredLayers();
    EXPECT_FALSE(weak.upgrade());
}

TEST(SceneIdentity, RemovesLightAndCameraPathOwnedByDeletedLayer) {
    owe::Scene scene;
    auto       layer = owe::SceneRef<owe::SceneNode>::make();
    scene.AttachRuntimeNode(*scene.RootMut(), layer.clone());
    auto light = Box<owe::SceneLight>::make(owe::SceneLight::Desc {});
    light->setNode(layer.as_ptr());
    (void)scene.RegisterLight(rstd::move(light));

    auto path         = owe::SceneRef<owe::SceneCameraPath>::make();
    path->node        = layer.as_ptr();
    path->camera_name = "test"_Str;
    auto weak_path    = path.downgrade();
    scene.RegisterCameraPath(path.clone());
    scene.RegisterCameraPathUserBinding("camera"_Str, path.clone());
    path = owe::SceneRef<owe::SceneCameraPath>::make();

    ASSERT_TRUE(scene.RequestLayerDeletion(*layer));
    scene.ProcessLayerDeletions();
    EXPECT_TRUE(scene.Lights().is_empty());
    EXPECT_FALSE(weak_path.upgrade());
    scene.TickCameraPaths();
}

TEST(SceneIdentity, RemovesDetachedNodeRegistrationsWithoutTouchingLiveNodes) {
    owe::Scene scene;
    auto       parent = owe::SceneRef<owe::SceneNode>::make();
    auto       child  = owe::SceneRef<owe::SceneNode>::make();
    auto       live   = owe::SceneRef<owe::SceneNode>::make();
    ASSERT_TRUE(parent->AppendChild(child.clone()));
    ASSERT_TRUE(scene.RootMut()->AppendChild(live.clone()));
    auto layer_id  = owe::WallpaperLayerId { .value = i32(42) };
    auto parent_id = scene.RegisterNode(*parent, Some(layer_id));
    auto child_id  = scene.RegisterNode(*child);
    auto live_id   = scene.RegisterNode(*live);
    auto material  = owe::SceneRef<owe::SceneMaterial>::make();
    scene.RegisterShaderUserBinding("value"_Str, material.clone(), "u_Value"_Str, parent_id);
    scene.RegisterShaderUserBinding("value"_Str, material.clone(), "u_Value"_Str, live_id);
    auto source = scene.Register(
        Box<dyn<owe::UniformSource>>::make(owe::text::TextOpacityUniformSource(None())));
    ASSERT_TRUE(scene.AttachNode(parent_id, source));
    ASSERT_TRUE(scene.AttachNode(live_id, source));
    scene.MarkLayerVisibilityElidable(layer_id);
    scene.RegisterLayerLinkSource(layer_id, *child);
    auto effect_layer =
        owe::SceneRef<owe::SceneNodeLayer>::make(parent.as_ptr(), 8.0f, 8.0f, "test"_str);
    auto effect    = owe::SceneRef<owe::SceneImageEffect>::make();
    effect->name   = "effect"_Str;
    auto effect_id = scene.RegisterEffect(parent_id, *effect_layer, effect.clone());
    ASSERT_TRUE(scene.RegisterNodeRenderTarget(
        parent_id,
        "private-target"_Str,
        owe::SceneRenderTarget { .width = i32(8), .height = i32(8) }));
    scene.RegisterRenderTarget("shared-target"_Str,
                               owe::SceneRenderTarget { .width = i32(8), .height = i32(8) });
    auto camera =
        owe::SceneRef<owe::SceneCamera>::make(owe::SceneCamera::MakeOrthographic(8, 8, -1.0, 1.0));
    ASSERT_TRUE(scene.RegisterNodeCamera(parent_id, "private-camera"_Str, camera.clone()));
    scene.RegisterCamera("shared-camera"_Str, camera.clone());

    Vec<owe::SceneRef<owe::SceneNode>> nodes;
    nodes.push(parent.clone());
    nodes.push(child.clone());
    nodes.push(live.clone());
    EXPECT_FALSE(scene.RemoveDetachedNodeRegistrations(nodes.as_slice()));
    EXPECT_TRUE(scene.RenderTarget("private-target"_str).is_some());
    EXPECT_EQ(parent->Identity(), parent_id);
    (void)nodes.pop();
    owe::Scene other_scene;
    auto       other_node = owe::SceneRef<owe::SceneNode>::make();
    other_scene.RegisterNode(*other_node);
    nodes.push(other_node.clone());
    EXPECT_FALSE(scene.RemoveDetachedNodeRegistrations(nodes.as_slice()));
    EXPECT_EQ(parent->Identity(), parent_id);
    (void)nodes.pop();
    nodes.push(child.clone());
    ASSERT_TRUE(scene.RemoveDetachedNodeRegistrations(nodes.as_slice()));

    EXPECT_FALSE(parent->Identity().Valid());
    EXPECT_FALSE(child->Identity().Valid());
    EXPECT_EQ(live->Identity(), live_id);
    EXPECT_TRUE(scene.RenderTarget("private-target"_str).is_none());
    EXPECT_TRUE(scene.RenderTarget("shared-target"_str).is_some());
    EXPECT_TRUE(scene.Camera("private-camera"_str).is_none());
    EXPECT_TRUE(scene.Camera("shared-camera"_str).is_some());
    EXPECT_TRUE(scene.ImageEffectName(owe::SceneImageEffectRef { .id = effect_id }).is_empty());
    EXPECT_EQ(scene.ShaderUserBindings("value"_str).len(), usize(1));
    EXPECT_TRUE(scene.NodeSources(parent_id).is_empty());
    EXPECT_EQ(scene.NodeSources(live_id).len(), usize(1));
    EXPECT_TRUE(scene.Resolve(source).is_some());
    EXPECT_TRUE(scene.RegisteredLayerLinkSourceId(layer_id).is_none());
    EXPECT_FALSE(scene.IsLayerVisibilityElidable(layer_id));
    EXPECT_NE(scene.RegisterNode(*parent, Some(layer_id)), parent_id);
    EXPECT_NE(scene.RegisterNode(*child), child_id);
}

TEST(SceneIdentity, RegistersStableNodeAndEffectOwners) {
    owe::Scene scene;
    auto       first  = owe::SceneRef<owe::SceneNode>::make();
    auto       second = owe::SceneRef<owe::SceneNode>::make();
    auto       first_id =
        scene.RegisterNode(*first, Some(owe::WallpaperLayerId { .value = rstd::i32(7) }));
    auto second_id = scene.RegisterNode(*second);

    EXPECT_TRUE(first_id.Valid());
    EXPECT_TRUE(second_id.Valid());
    EXPECT_NE(first_id.index, second_id.index);
    EXPECT_EQ(scene.RegisterNode(*first), first_id);
    EXPECT_EQ(first->WallpaperIdentity()->value, rstd::i32(7));
    auto duplicate = owe::SceneRef<owe::SceneNode>::make();
    auto duplicate_id =
        scene.RegisterNode(*duplicate, Some(owe::WallpaperLayerId { .value = rstd::i32(7) }));
    EXPECT_NE(duplicate_id, first_id);
    EXPECT_TRUE(duplicate->WallpaperIdentity().is_none());

    auto layer =
        owe::SceneRef<owe::SceneNodeLayer>::make(first.as_ptr(), 64.0f, 32.0f, "_rt_composite"_str);
    auto effect_a    = owe::SceneRef<owe::SceneImageEffect>::make();
    auto effect_b    = owe::SceneRef<owe::SceneImageEffect>::make();
    effect_a->name   = "duplicate"_Str;
    effect_b->name   = "duplicate"_Str;
    auto effect_a_id = scene.RegisterEffect(first_id, *layer, effect_a.clone());
    auto effect_b_id = scene.RegisterEffect(first_id, *layer, effect_b.clone());
    EXPECT_TRUE(effect_a_id.Valid());
    EXPECT_TRUE(effect_b_id.Valid());
    EXPECT_NE(effect_a_id.index, effect_b_id.index);
    layer->SetPublishedEffect(owe::SceneRef<owe::SceneImageEffect>::make());
    layer->SetVisibleResolveEffect(owe::SceneRef<owe::SceneImageEffect>::make());
    first->AttachLayer(layer.clone());
    first->SetBaseColor({ 1.0f, 1.0f, 1.0f }, 0.5f);
    EXPECT_TRUE(layer->VisibleOutputEnabled());
    EXPECT_TRUE(scene.SetNodeVisible(*first, false));
    EXPECT_FALSE(layer->VisibleOutputEnabled());
    EXPECT_FLOAT_EQ(first->EffectiveAlpha(), 0.5f);
    EXPECT_TRUE(scene.SetNodeVisible(*first, true));
    EXPECT_TRUE(layer->VisibleOutputEnabled());

    auto node_key = scene.NodeResourceKey(first_id, "layer_pingpong_a"_str);
    auto fbo_a    = scene.EffectResourceKey(effect_a_id, "half"_str);
    auto fbo_b    = scene.EffectResourceKey(effect_b_id, "half"_str);
    EXPECT_EQ(rstd::cppstd::as_string_view(node_key), "_rt_node_1_layer_pingpong_a");
    EXPECT_NE(fbo_a, fbo_b);

    scene.RegisterLayerLinkSource(owe::WallpaperLayerId { .value = rstd::i32(7) }, *first);
    scene.RegisterRenderTarget(String::make("_rt_default"_str), owe::SceneRenderTarget {});
    scene.RegisterRenderTarget(node_key.clone(), owe::SceneRenderTarget {});
    owe::SceneMaterial material;
    material.textures.push("_rt_link_7"_Str);
    material.textures.push(fbo_a.clone());
    material.textures.push("_rt_default"_Str);
    material.textures.push("asset/image"_Str);
    material.textures.push("_rt_imageLayerComposite_7_b"_Str);
    material.textures.push(node_key.clone());
    material.textures.push("_rt_unknown"_Str);
    scene.ResolveMaterialTextureSources(material);
    ASSERT_EQ(material.texture_sources.len(), usize(7));
    EXPECT_EQ(material.texture_sources[usize()].kind,
              owe::SceneMaterialTextureSourceKind::LayerOutput);
    ASSERT_TRUE(material.texture_sources[usize()].layer.is_some());
    EXPECT_EQ(*material.texture_sources[usize()].layer, first_id);
    EXPECT_EQ(material.texture_sources[usize(1)].kind,
              owe::SceneMaterialTextureSourceKind::EffectLocal);
    ASSERT_TRUE(material.texture_sources[usize(1)].effect.is_some());
    EXPECT_EQ(*material.texture_sources[usize(1)].effect, effect_a_id);
    EXPECT_EQ(material.texture_sources[usize(2)].kind,
              owe::SceneMaterialTextureSourceKind::SceneSurface);
    EXPECT_EQ(material.texture_sources[usize(3)].kind,
              owe::SceneMaterialTextureSourceKind::Imported);
    EXPECT_EQ(material.texture_sources[usize(4)].kind,
              owe::SceneMaterialTextureSourceKind::LayerOutput);
    EXPECT_EQ(material.texture_sources[usize(4)].key, "_rt_link_7"_str);
    ASSERT_TRUE(material.texture_sources[usize(4)].layer.is_some());
    EXPECT_EQ(*material.texture_sources[usize(4)].layer, first_id);
    EXPECT_EQ(material.texture_sources[usize(5)].kind,
              owe::SceneMaterialTextureSourceKind::LayerStage);
    ASSERT_TRUE(material.texture_sources[usize(5)].layer.is_some());
    EXPECT_EQ(*material.texture_sources[usize(5)].layer, first_id);
    EXPECT_EQ(material.texture_sources[usize(6)].kind,
              owe::SceneMaterialTextureSourceKind::UnsupportedSpecial);

    scene.RootMut()->AppendChild(first.clone());
    scene.RootMut()->AppendChild(second.clone());
    scene.RebuildResourceIndex();
    auto rebuilt_id = scene.ResourceIndex().nodeId(*scene.ResourceIndex().node(first_id));
    ASSERT_TRUE(rebuilt_id.is_some());
    EXPECT_EQ(*rebuilt_id, first_id);
    scene.RebuildResourceIndex();
    rebuilt_id = scene.ResourceIndex().nodeId(*scene.ResourceIndex().node(first_id));
    ASSERT_TRUE(rebuilt_id.is_some());
    EXPECT_EQ(*rebuilt_id, first_id);
}

TEST(SceneResourceIndex, IncludesAllNodeLayerEffectDrawItems) {
    owe::Scene scene;
    auto       camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(1920, 1080, -1.0, 1.0));
    auto layer = owe::SceneRef<owe::SceneNodeLayer>::make(
        scene.RootMut().as_raw_ptr(), 1920.0f, 1080.0f, "_rt_composite"_str);

    auto prefill = owe::SceneRef<owe::SceneNode>::make();
    prefill->AddMesh(MakeSingleSubmesh("prefill"));
    layer->AddPrefillNode(owe::SceneImageEffectNode { .sceneNode = prefill.clone() });

    auto effect_node = owe::SceneRef<owe::SceneNode>::make();
    effect_node->AddMesh(MakeSingleSubmesh("effect"));
    auto effect = owe::SceneRef<owe::SceneImageEffect>::make();
    effect->AddNode(owe::SceneImageEffectNode { .sceneNode = effect_node.clone() });
    layer->AddEffect(effect);

    auto final_node = owe::SceneRef<owe::SceneNode>::make();
    final_node->AddMesh(MakeSingleSubmesh("final"));
    auto final_effect = owe::SceneRef<owe::SceneImageEffect>::make();
    final_effect->AddNode(owe::SceneImageEffectNode { .sceneNode = final_node.clone() });
    layer->SetFinalResolveEffect(final_effect.clone());

    scene.RootMut()->AttachLayer(layer.clone());
    scene.RegisterCamera(String::make("effect"_str), rstd::move(camera));
    scene.RebuildResourceIndex();

    for (auto node : { prefill.as_ptr(), effect_node.as_ptr(), final_node.as_ptr() }) {
        auto node_id = scene.ResourceIndex().nodeId(*node);
        ASSERT_TRUE(node_id.is_some());
        EXPECT_TRUE(scene.ResourceIndex().drawItemFor(*node_id, rstd::u32()).is_some());
    }
}

TEST(SceneNodeLayer, SourceGeometryTracksDrawModeAndUpdates) {
    auto node = owe::SceneRef<owe::SceneNode>::make();
    auto mesh = MakeSingleSubmesh("source");
    node->AddMesh(mesh.clone());
    node->SetCamera("local"_str);
    auto layer =
        owe::SceneRef<owe::SceneNodeLayer>::make(node.as_ptr(), 296.0f, 118.0f, "_rt_source"_str);
    Eigen::Matrix4d intermediate = Eigen::Matrix4d::Identity();
    Eigen::Matrix4d direct       = Eigen::Matrix4d::Identity();
    intermediate(0, 3)           = 7.0;
    direct(1, 3)                 = 59.0;
    layer->SetSourceGeometryTransforms(intermediate, direct);
    for (bool local : { false, true, false, true }) {
        layer->ConfigureSourceDraw(local);
        EXPECT_TRUE(mesh->GeometryTransform().isApprox(local ? intermediate : direct));
        EXPECT_EQ(node->Camera(), local ? "local"_str : ""_str);
        direct(1, 3) += 10.0;
        intermediate(0, 3) += 1.0;
        layer->SetSourceGeometryTransforms(intermediate, direct);
        EXPECT_TRUE(mesh->GeometryTransform().isApprox(local ? intermediate : direct));
    }
    EXPECT_TRUE(node->GeometryTransform().isIdentity());
    EXPECT_TRUE(node->Translate().isZero());
}

TEST(SceneNodeLayer, FinalResolveTargetsFinalOutputBeforePublish) {
    owe::Scene scene;
    auto       layer = owe::SceneRef<owe::SceneNodeLayer>::make(
        scene.RootMut().as_raw_ptr(), 1920.0f, 1080.0f, "_rt_composite"_str);
    layer->SetFinalTarget("_rt_final"_str);

    auto final_node = owe::SceneRef<owe::SceneNode>::make();
    final_node->AddMesh(MakeSingleSubmesh("final"));
    auto final_effect = owe::SceneRef<owe::SceneImageEffect>::make();
    final_effect->AddNode(owe::SceneImageEffectNode {
        .output    = owe::SceneEffectTarget::LayerNext(),
        .sceneNode = final_node.clone(),
    });
    layer->SetFinalResolveEffect(final_effect.clone());

    auto publish_node = owe::SceneRef<owe::SceneNode>::make();
    publish_node->AddMesh(MakeSingleSubmesh("publish"));
    auto publish_effect = owe::SceneRef<owe::SceneImageEffect>::make();
    publish_effect->AddNode(owe::SceneImageEffectNode {
        .output    = owe::SceneEffectTarget::Named("_rt_link"_str),
        .sceneNode = publish_node.clone(),
    });
    layer->SetPublishedEffect(publish_effect.clone());

    layer->ResolveEffect(*scene.DefaultEffectMesh(), "effect"_str);

    auto final_target = layer->ResolvedTarget(*final_effect->Nodes().last().unwrap().get());
    EXPECT_EQ(final_target.kind, owe::SceneEffectTargetKind::Named);
    EXPECT_EQ(final_target.key, "_rt_final"_str);

    auto publish_target = layer->ResolvedTarget(*publish_effect->Nodes().last().unwrap().get());
    EXPECT_EQ(publish_target.kind, owe::SceneEffectTargetKind::Named);
    EXPECT_EQ(publish_target.key, "_rt_link"_str);
}

TEST(SceneNodeLayer, EffectReturnsToLocalSpaceWhenAnotherEffectTakesFinalOutput) {
    owe::Scene scene;
    auto       owner = scene.RootMut();
    owner->SetTranslate({ 1920.0f, 1080.0f, 0.0f });
    owner->SetPerspective(true);
    owner->SetUserAlpha(0.5f);
    auto layer = owe::SceneRef<owe::SceneNodeLayer>::make(
        owner.as_raw_ptr(), 16.0f, 16.0f, "_rt_composite"_str);

    auto first  = owe::SceneRef<owe::SceneImageEffect>::make();
    auto second = owe::SceneRef<owe::SceneImageEffect>::make();
    auto pass   = owe::SceneRef<owe::SceneNode>::make();
    pass->AddMesh(MakeSingleSubmesh("first"));
    first->AddNode({ .output = owe::SceneEffectTarget::LayerNext(), .sceneNode = pass.clone() });
    auto next = owe::SceneRef<owe::SceneNode>::make();
    next->AddMesh(MakeSingleSubmesh("second"));
    second->AddNode({ .output = owe::SceneEffectTarget::LayerNext(), .sceneNode = next.clone() });
    second->runtime_visible = false;
    layer->AddEffect(first);
    layer->AddEffect(second);

    auto check_pass = [&](owe::SceneNode& node, bool final) {
        node.UpdateTrans();
        EXPECT_TRUE(
            node.ModelTrans().isApprox(final ? owner->ModelTrans() : Eigen::Matrix4d::Identity()));
        EXPECT_EQ(node.Camera(), final ? "global_perspective"_str : "effect"_str);
        EXPECT_EQ(node.Perspective(), final);
        EXPECT_FLOAT_EQ(node.EffectiveAlpha(), final ? 0.5f : 1.0f);
    };
    owner->UpdateTrans();
    layer->ResolveEffect(*scene.DefaultEffectMesh(), "effect"_str);
    check_pass(*pass, true);
    for (bool enabled : { true, false, true }) {
        ASSERT_TRUE(layer->SetEffectRuntimeVisible(*second, enabled));
        layer->ResolveEffect(*scene.DefaultEffectMesh(), "effect"_str);
        check_pass(*pass, ! enabled);
        if (enabled) check_pass(*next, true);
    }
}

TEST(SceneResourceIndex, PreservesTypedLayerPreviousSourceAcrossResolution) {
    owe::Scene         scene;
    owe::SceneMaterial material;
    material.textures.push("_rt_composite"_Str);
    auto layer = owe::SceneNodeId { .index = rstd::u32(4), .generation = rstd::u32(2) };

    ASSERT_TRUE(
        scene.SetMaterialLayerPreviousSource(material, rstd::u32(), layer, "_rt_composite"_str));
    scene.ResolveMaterialTextureSources(material);

    ASSERT_EQ(material.texture_sources.len(), rstd::usize(1));
    EXPECT_EQ(material.texture_sources[rstd::usize()].kind,
              owe::SceneMaterialTextureSourceKind::LayerPrevious);
    EXPECT_EQ(material.texture_sources[rstd::usize()].key, "_rt_composite"_str);
    ASSERT_TRUE(material.texture_sources[rstd::usize()].layer.is_some());
    EXPECT_EQ(*material.texture_sources[rstd::usize()].layer, layer);
}

TEST(SceneResourceIndex, RebuildPreservesNodeAndDrawIdsAfterLayerBindingChanges) {
    owe::Scene scene;
    auto       camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(1920, 1080, -1.0, 1.0));
    auto layer = owe::SceneRef<owe::SceneNodeLayer>::make(
        scene.RootMut().as_raw_ptr(), 1920.0f, 1080.0f, "_rt_composite"_str);

    auto effect_node = owe::SceneRef<owe::SceneNode>::make();
    effect_node->AddMesh(MakeSingleSubmesh("effect"));
    auto effect = owe::SceneRef<owe::SceneImageEffect>::make();
    effect->AddNode(owe::SceneImageEffectNode { .sceneNode = effect_node.clone() });
    layer->AddEffect(effect);
    scene.RootMut()->AttachLayer(layer.clone());
    scene.RegisterCamera(String::make("effect"_str), rstd::move(camera));

    auto source_node = owe::SceneRef<owe::SceneNode>::make();
    source_node->AddMesh(MakeSingleSubmesh("source"));
    scene.RootMut()->AppendChild(source_node.clone());

    auto sibling_node = owe::SceneRef<owe::SceneNode>::make();
    sibling_node->AddMesh(MakeSingleSubmesh("sibling"));
    scene.RootMut()->AppendChild(sibling_node.clone());

    scene.RebuildResourceIndex();
    auto sibling_id = scene.ResourceIndex().nodeId(*sibling_node.as_ptr());
    auto effect_id  = scene.ResourceIndex().nodeId(*effect_node.as_ptr());
    ASSERT_TRUE(sibling_id.is_some());
    ASSERT_TRUE(effect_id.is_some());
    auto sibling_draw = scene.ResourceIndex().drawItemFor(*sibling_id, rstd::u32());
    auto effect_draw  = scene.ResourceIndex().drawItemFor(*effect_id, rstd::u32());
    ASSERT_TRUE(sibling_draw.is_some());
    ASSERT_TRUE(effect_draw.is_some());

    source_node->SetCamera("effect"_str);
    scene.RebuildResourceIndex();

    auto rebuilt_sibling_id = scene.ResourceIndex().nodeId(*sibling_node.as_ptr());
    auto rebuilt_effect_id  = scene.ResourceIndex().nodeId(*effect_node.as_ptr());
    ASSERT_TRUE(rebuilt_sibling_id.is_some());
    ASSERT_TRUE(rebuilt_effect_id.is_some());
    EXPECT_EQ(rebuilt_sibling_id->index, sibling_id->index);
    EXPECT_EQ(rebuilt_effect_id->index, effect_id->index);

    auto rebuilt_sibling_draw = scene.ResourceIndex().drawItemFor(*rebuilt_sibling_id, rstd::u32());
    auto rebuilt_effect_draw  = scene.ResourceIndex().drawItemFor(*rebuilt_effect_id, rstd::u32());
    ASSERT_TRUE(rebuilt_sibling_draw.is_some());
    ASSERT_TRUE(rebuilt_effect_draw.is_some());
    EXPECT_EQ(rebuilt_sibling_draw->index, sibling_draw->index);
    EXPECT_EQ(rebuilt_effect_draw->index, effect_draw->index);
    EXPECT_EQ(scene.ResourceIndex().resolve(*sibling_draw)->node, sibling_node.as_ptr());
    EXPECT_EQ(scene.ResourceIndex().resolve(*effect_draw)->node, effect_node.as_ptr());
}

TEST(SceneResourceIndex, RebuildAppendsNewDrawsWithoutRenumberingExistingDraws) {
    owe::Scene scene;

    auto existing_node = owe::SceneRef<owe::SceneNode>::make();
    existing_node->AddMesh(MakeSingleSubmesh("existing"));
    scene.RootMut()->AppendChild(existing_node.clone());

    auto pending_node = owe::SceneRef<owe::SceneNode>::make();
    auto pending_mesh = MakeSingleSubmesh("pending");
    pending_mesh->Submeshes().clear();
    pending_node->AddMesh(pending_mesh.clone());
    scene.RootMut()->AppendChild(pending_node.clone());

    scene.RebuildResourceIndex();
    auto existing_node_id = scene.ResourceIndex().nodeId(*existing_node.as_ptr());
    auto pending_node_id  = scene.ResourceIndex().nodeId(*pending_node.as_ptr());
    ASSERT_TRUE(existing_node_id.is_some());
    ASSERT_TRUE(pending_node_id.is_some());
    auto existing_draw = scene.ResourceIndex().drawItemFor(*existing_node_id, rstd::u32());
    ASSERT_TRUE(existing_draw.is_some());
    EXPECT_TRUE(scene.ResourceIndex().drawItemFor(*pending_node_id, rstd::u32()).is_none());
    auto existing_mesh_id = scene.ResourceIndex().meshId(*existing_node->Mesh());
    auto existing_material_id =
        scene.ResourceIndex().materialId(*existing_node->Mesh()->MaterialSlots()[usize()]);
    ASSERT_TRUE(existing_mesh_id.is_some());
    ASSERT_TRUE(existing_material_id.is_some());

    auto resolved_mesh = MakeSingleSubmesh("resolved");
    pending_mesh->ChangeMeshDataFrom(*resolved_mesh);
    scene.RebuildResourceIndex();

    auto rebuilt_existing_draw = scene.ResourceIndex().drawItemFor(*existing_node_id, rstd::u32());
    auto appended_draw         = scene.ResourceIndex().drawItemFor(*pending_node_id, rstd::u32());
    ASSERT_TRUE(rebuilt_existing_draw.is_some());
    ASSERT_TRUE(appended_draw.is_some());
    EXPECT_EQ(rebuilt_existing_draw->index, existing_draw->index);
    EXPECT_GT(appended_draw->index, existing_draw->index);
    auto rebuilt_existing_mesh_id = scene.ResourceIndex().meshId(*existing_node->Mesh());
    auto rebuilt_existing_material_id =
        scene.ResourceIndex().materialId(*existing_node->Mesh()->MaterialSlots()[usize()]);
    ASSERT_TRUE(rebuilt_existing_mesh_id.is_some());
    ASSERT_TRUE(rebuilt_existing_material_id.is_some());
    EXPECT_EQ(rebuilt_existing_mesh_id->index, existing_mesh_id->index);
    EXPECT_EQ(rebuilt_existing_material_id->index, existing_material_id->index);
    EXPECT_EQ(scene.ResourceIndex().resolve(*existing_draw)->node, existing_node.as_ptr());
    EXPECT_EQ(scene.ResourceIndex().resolve(*appended_draw)->node, pending_node.as_ptr());
}

TEST(SceneResourceIndex, RebuildInvalidatesRemovedNodesWithoutRenumberingRemainingDraws) {
    owe::Scene scene;

    auto removed_node = owe::SceneRef<owe::SceneNode>::make();
    removed_node->AddMesh(MakeSingleSubmesh("removed"));
    scene.RootMut()->AppendChild(removed_node.clone());

    auto remaining_node = owe::SceneRef<owe::SceneNode>::make();
    remaining_node->AddMesh(MakeSingleSubmesh("remaining"));
    scene.RootMut()->AppendChild(remaining_node.clone());

    scene.RebuildResourceIndex();
    auto removed_node_id   = scene.ResourceIndex().nodeId(*removed_node.as_ptr());
    auto remaining_node_id = scene.ResourceIndex().nodeId(*remaining_node.as_ptr());
    ASSERT_TRUE(removed_node_id.is_some());
    ASSERT_TRUE(remaining_node_id.is_some());
    auto removed_draw   = scene.ResourceIndex().drawItemFor(*removed_node_id, rstd::u32());
    auto remaining_draw = scene.ResourceIndex().drawItemFor(*remaining_node_id, rstd::u32());
    ASSERT_TRUE(removed_draw.is_some());
    ASSERT_TRUE(remaining_draw.is_some());
    auto removed_mesh_id = scene.ResourceIndex().meshId(*removed_node->Mesh());
    auto removed_material_id =
        scene.ResourceIndex().materialId(*removed_node->Mesh()->MaterialSlots()[usize()]);
    auto remaining_mesh_id = scene.ResourceIndex().meshId(*remaining_node->Mesh());
    auto remaining_material_id =
        scene.ResourceIndex().materialId(*remaining_node->Mesh()->MaterialSlots()[usize()]);
    ASSERT_TRUE(removed_mesh_id.is_some());
    ASSERT_TRUE(removed_material_id.is_some());
    ASSERT_TRUE(remaining_mesh_id.is_some());
    ASSERT_TRUE(remaining_material_id.is_some());

    scene.RootMut()->ClearChildren();
    scene.RootMut()->AppendChild(remaining_node.clone());
    scene.RebuildResourceIndex();

    EXPECT_TRUE(scene.ResourceIndex().nodeId(*removed_node.as_ptr()).is_none());
    EXPECT_EQ(scene.ResourceIndex().node(*removed_node_id), nullptr);
    EXPECT_TRUE(scene.ResourceIndex().resolve(*removed_draw).is_none());
    EXPECT_EQ(scene.ResourceIndex().mesh(*removed_mesh_id), nullptr);
    EXPECT_EQ(scene.ResourceIndex().material(*removed_material_id), nullptr);

    auto rebuilt_remaining_node_id = scene.ResourceIndex().nodeId(*remaining_node.as_ptr());
    ASSERT_TRUE(rebuilt_remaining_node_id.is_some());
    EXPECT_EQ(rebuilt_remaining_node_id->index, remaining_node_id->index);
    auto rebuilt_remaining_draw =
        scene.ResourceIndex().drawItemFor(*rebuilt_remaining_node_id, rstd::u32());
    ASSERT_TRUE(rebuilt_remaining_draw.is_some());
    EXPECT_EQ(rebuilt_remaining_draw->index, remaining_draw->index);
    auto rebuilt_remaining_mesh_id = scene.ResourceIndex().meshId(*remaining_node->Mesh());
    auto rebuilt_remaining_material_id =
        scene.ResourceIndex().materialId(*remaining_node->Mesh()->MaterialSlots()[usize()]);
    ASSERT_TRUE(rebuilt_remaining_mesh_id.is_some());
    ASSERT_TRUE(rebuilt_remaining_material_id.is_some());
    EXPECT_EQ(rebuilt_remaining_mesh_id->index, remaining_mesh_id->index);
    EXPECT_EQ(rebuilt_remaining_material_id->index, remaining_material_id->index);
    EXPECT_EQ(scene.ResourceIndex().resolve(*remaining_draw)->node, remaining_node.as_ptr());
}

TEST(SceneTextureAnimation, AdvancesOncePerRuntimeFrame) {
    owe::Scene scene;
    auto       node = owe::SceneRef<owe::SceneNode>::make();
    auto       mesh = MakeSingleSubmesh("sprite-a");
    mesh->MaterialSlots()[usize()]->textures.push("tex/sprite"_Str);
    node->AddMesh(mesh.clone());
    scene.RootMut()->AppendChild(node.clone());
    auto second_node = owe::SceneRef<owe::SceneNode>::make();
    auto second_mesh = MakeSingleSubmesh("sprite-b");
    second_mesh->MaterialSlots()[usize()]->textures.push("tex/sprite"_Str);
    second_node->AddMesh(second_mesh.clone());
    scene.RootMut()->AppendChild(second_node.clone());

    owe::SceneTexture texture { .url = "tex/sprite"_Str, .isSprite = true };
    texture.spriteAnim.AppendFrame(owe::SpriteFrame { .imageId = 0, .frametime = 0.1f, .x = 0.0f });
    texture.spriteAnim.AppendFrame(owe::SpriteFrame { .imageId = 1, .frametime = 0.1f, .x = 0.5f });
    scene.RegisterTexture(String::make("tex/sprite"_str), rstd::move(texture));
    scene.RebuildResourceIndex();

    auto node_id = scene.ResourceIndex().nodeId(*node.as_ptr());
    ASSERT_TRUE(node_id.is_some());
    auto draw_id = scene.ResourceIndex().drawItemFor(*node_id, rstd::u32());
    ASSERT_TRUE(draw_id.is_some());
    auto second_node_id = scene.ResourceIndex().nodeId(*second_node.as_ptr());
    ASSERT_TRUE(second_node_id.is_some());
    auto second_draw_id = scene.ResourceIndex().drawItemFor(*second_node_id, rstd::u32());
    ASSERT_TRUE(second_draw_id.is_some());

    auto initial = scene.TextureFrame(*draw_id, rstd::usize());
    ASSERT_TRUE(initial.is_some());
    EXPECT_FLOAT_EQ(initial->translation[rstd::usize()], 0.0f);
    EXPECT_EQ(initial->image_slot, rstd::usize());

    scene.Runtime().Advance(rstd::f64(0.01));
    auto first_query  = scene.TextureFrame(*draw_id, rstd::usize());
    auto second_query = scene.TextureFrame(*draw_id, rstd::usize());
    auto shared_query = scene.TextureFrame(*second_draw_id, rstd::usize());
    ASSERT_TRUE(first_query.is_some());
    ASSERT_TRUE(second_query.is_some());
    ASSERT_TRUE(shared_query.is_some());
    EXPECT_FLOAT_EQ(first_query->translation[rstd::usize()], 0.5f);
    EXPECT_EQ(first_query->image_slot, rstd::usize(1));
    EXPECT_EQ(first_query->translation, second_query->translation);
    EXPECT_EQ(first_query->translation, shared_query->translation);
    EXPECT_EQ(first_query->revision, shared_query->revision);

    scene.RebuildResourceIndex();
    auto rebuilt_node_id = scene.ResourceIndex().nodeId(*node.as_ptr());
    ASSERT_TRUE(rebuilt_node_id.is_some());
    auto rebuilt_draw_id = scene.ResourceIndex().drawItemFor(*rebuilt_node_id, rstd::u32());
    ASSERT_TRUE(rebuilt_draw_id.is_some());
    auto rebuilt_second_node_id = scene.ResourceIndex().nodeId(*second_node.as_ptr());
    ASSERT_TRUE(rebuilt_second_node_id.is_some());
    auto rebuilt_second_draw_id =
        scene.ResourceIndex().drawItemFor(*rebuilt_second_node_id, rstd::u32());
    ASSERT_TRUE(rebuilt_second_draw_id.is_some());
    auto rebuilt = scene.TextureFrame(*rebuilt_draw_id, rstd::usize());
    ASSERT_TRUE(rebuilt.is_some());
    EXPECT_FLOAT_EQ(rebuilt->translation[rstd::usize()], 0.5f);
    EXPECT_EQ(rebuilt->revision, first_query->revision);

    node->TexAnim().playing = false;
    scene.Runtime().Advance(rstd::f64(0.11));
    auto paused  = scene.TextureFrame(*rebuilt_draw_id, rstd::usize());
    auto playing = scene.TextureFrame(*rebuilt_second_draw_id, rstd::usize());
    ASSERT_TRUE(paused.is_some());
    ASSERT_TRUE(playing.is_some());
    EXPECT_FLOAT_EQ(paused->translation[rstd::usize()], 0.5f);
    EXPECT_FLOAT_EQ(playing->translation[rstd::usize()], 0.0f);

    auto added = owe::SceneRef<owe::SceneNode>::make();
    scene.AttachRuntimeNode(*scene.RootMut(), added.clone());
    auto paused_after_attach = scene.TextureFrame(*rebuilt_draw_id, rstd::usize());
    ASSERT_TRUE(paused_after_attach.is_some());
    EXPECT_FLOAT_EQ(paused_after_attach->translation[rstd::usize()], 0.5f);
    auto third_node = owe::SceneRef<owe::SceneNode>::make();
    auto third_mesh = MakeSingleSubmesh("sprite-c");
    third_mesh->MaterialSlots()[usize()]->textures.push("tex/sprite"_Str);
    third_node->AddMesh(third_mesh.clone());
    scene.AttachRuntimeNode(*scene.RootMut(), third_node.clone());
    auto third_id = scene.ResourceIndex().nodeId(*third_node);
    ASSERT_TRUE(third_id.is_some());
    auto third_draw = scene.ResourceIndex().drawItemFor(*third_id, u32());
    ASSERT_TRUE(third_draw.is_some());
    auto third_frame = scene.TextureFrame(*third_draw, usize());
    ASSERT_TRUE(third_frame.is_some());
    EXPECT_FLOAT_EQ(third_frame->translation[usize()], 0.0f);
    scene.Runtime().Advance(rstd::f64(0.11));
    auto paused_after_tick = scene.TextureFrame(*rebuilt_draw_id, rstd::usize());
    ASSERT_TRUE(paused_after_tick.is_some());
    EXPECT_FLOAT_EQ(paused_after_tick->translation[rstd::usize()], 0.5f);
}

TEST(SceneTextures, EnsureTextureDescriptorRegistersImportedTexture) {
    owe::Scene scene;
    EXPECT_FALSE(scene.EnsureTextureDescriptor("tex/runtime"_str));

    scene.SetImageParser(rstd::sync::Arc<dyn<owe::IImageParser>>::make(FakeImageParser {}));
    EXPECT_TRUE(scene.EnsureTextureDescriptor("tex/runtime"_str));
    auto texture = scene.Texture("tex/runtime"_str);
    ASSERT_TRUE(texture.is_some());
    EXPECT_EQ((**texture).url, "tex/runtime"_str);
    EXPECT_TRUE(scene.EnsureTextureDescriptor("_rt_default"_str));
    EXPECT_TRUE(scene.Texture("_rt_default"_str).is_none());
}

TEST(SceneTextures, RegisteredReplacementKeepsOneName) {
    owe::Scene scene;
    scene.RegisterTexture(String::make("slot"_str), owe::SceneTexture { .url = "first"_Str });
    scene.RegisterTexture(String::make("slot"_str), owe::SceneTexture { .url = "second"_Str });

    auto texture = scene.Texture("slot"_str);
    ASSERT_TRUE(texture.is_some());
    EXPECT_EQ((**texture).url, "second"_str);
    EXPECT_EQ(scene.TextureNames().len(), usize(1));
}

TEST(SceneTextures, SnapshotSeparatesLocatorGenerationFromContentRevision) {
    owe::Scene scene;
    scene.RegisterTexture(String::make("video"_str),
                          owe::SceneTexture {
                              .url     = "video-a"_Str,
                              .isVideo = true,
                          });
    auto first_control = scene.VideoControl("video"_str);
    ASSERT_TRUE(first_control.is_some());

    auto first  = owe::ExtractRenderSceneSnapshot(scene);
    auto second = owe::ExtractRenderSceneSnapshot(scene);
    ASSERT_EQ(first.TextureDescs().len(), usize(1));
    ASSERT_EQ(second.TextureDescs().len(), usize(1));
    EXPECT_NE(first.TextureDescs()[usize()].id.generation,
              second.TextureDescs()[usize()].id.generation);
    EXPECT_EQ(first.TextureDescs()[usize()].content_revision, u64(1));
    EXPECT_EQ(second.TextureDescs()[usize()].content_revision, u64(1));
    ASSERT_TRUE(second.TextureDescs()[usize()].video_control.is_some());
    EXPECT_TRUE(Arc<owe::VideoPlaybackState>::ptr_eq(
        *first_control, *second.TextureDescs()[usize()].video_control));

    scene.RegisterTexture(String::make("video"_str),
                          owe::SceneTexture {
                              .url     = "video-b"_Str,
                              .isVideo = true,
                          });
    auto replaced = owe::ExtractRenderSceneSnapshot(scene);
    ASSERT_EQ(replaced.TextureDescs().len(), usize(1));
    EXPECT_EQ(replaced.TextureDescs()[usize()].content_revision, u64(2));
    ASSERT_TRUE(replaced.TextureDescs()[usize()].video_control.is_some());
    EXPECT_FALSE(Arc<owe::VideoPlaybackState>::ptr_eq(
        *first_control, *replaced.TextureDescs()[usize()].video_control));
}

TEST(SceneTextures, RuntimeImageOverridesParserContent) {
    owe::Scene scene;
    scene.SetImageParser(rstd::sync::Arc<dyn<owe::IImageParser>>::make(FakeImageParser {}));
    auto image                              = Arc<owe::Image>::make();
    image.get_mut().unwrap()->header.width  = 128;
    image.get_mut().unwrap()->header.height = 64;
    scene.RegisterRuntimeImage(String::make("runtime/atlas"_str), image.clone());

    auto parsed = scene.ParseImage("runtime/atlas"_str);
    ASSERT_TRUE(parsed.is_ok());
    EXPECT_TRUE(Arc<owe::Image>::ptr_eq(*parsed, image));

    auto header = scene.ParseImageHeader("runtime/atlas"_str);
    ASSERT_TRUE(header.is_ok());
    EXPECT_EQ(header->width, 128);
    EXPECT_EQ(header->height, 64);
}

TEST(SceneUserPropertyDiagnostics, StoresAndClearsByKey) {
    owe::Scene scene;
    scene.AddUserPropertyDiagnostic(owe::SceneUserPropertyDiagnostic {
        .key      = String::make("combo_a"_str),
        .code     = owe::SceneUserPropertyDiagnosticCode::UnsupportedShaderComboValue,
        .material = String::make("mat_a"_str),
        .combo    = String::make("USE_A"_str),
        .message  = String::make("bad value"_str),
    });
    scene.AddUserPropertyDiagnostic(owe::SceneUserPropertyDiagnostic {
        .key      = String::make("combo_b"_str),
        .code     = owe::SceneUserPropertyDiagnosticCode::ShaderComboCompileFailed,
        .material = String::make("mat_b"_str),
        .combo    = String::make("USE_B"_str),
        .message  = String::make("compile failed"_str),
    });

    auto diagnostics = scene.UserPropertyDiagnostics();
    ASSERT_EQ(diagnostics.len(), usize(2));
    EXPECT_EQ(diagnostics[usize()].key, "combo_a"_str);
    EXPECT_EQ(diagnostics[usize()].code,
              owe::SceneUserPropertyDiagnosticCode::UnsupportedShaderComboValue);

    scene.ClearUserPropertyDiagnostics("combo_a"_str);
    diagnostics = scene.UserPropertyDiagnostics();
    ASSERT_EQ(diagnostics.len(), usize(1));
    EXPECT_EQ(diagnostics[usize()].key, "combo_b"_str);

    scene.ClearUserPropertyDiagnostics(""_str);
    EXPECT_TRUE(scene.UserPropertyDiagnostics().is_empty());
}

TEST(SceneMaterialRuntimeMutation, UpdatesShaderValuesAndTextureSlotsThroughSceneOwner) {
    owe::Scene scene;
    scene.RootMut()->ID() = rstd::i32(1);
    scene.SetImageParser(rstd::sync::Arc<dyn<owe::IImageParser>>::make(FakeImageParser {}));

    auto node  = owe::SceneRef<owe::SceneNode>::make();
    node->ID() = rstd::i32(2);
    auto mesh  = MakeSingleSubmesh("material");
    node->AddMesh(mesh.clone());
    scene.RootMut()->AppendChild(node.clone());

    auto* material = mesh->MaterialSlots()[usize()].as_ptr().as_raw_ptr();
    ASSERT_NE(material, nullptr);

    auto              shader = Arc<owe::SceneShader>::make();
    owe::ShaderValues defaults;
    (void)defaults.insert(
        "u_Color"_Str,
        owe::ShaderValue(owe::ShaderValue(std::array<float, 4> { 0.0f, 0.0f, 0.0f, 0.0f })));
    shader.get_mut().unwrap()->default_uniforms =
        owe::SceneShaderDefaults::from(rstd::move(defaults));
    material->customShader.shader = Some(rstd::move(shader));

    const auto value_version = material->customShader.value_version;
    EXPECT_TRUE(scene.SetMaterialShaderValue(*material, "u_Color"_str, owe::ShaderValue(0.5f)));
    auto color_it = material->customShader.constValues.get("u_Color"_str);
    ASSERT_TRUE(color_it.is_some());
    ASSERT_EQ((**color_it).size(), rstd::usize(4));
    EXPECT_FLOAT_EQ((**color_it)[rstd::usize()], 0.5f);
    EXPECT_FLOAT_EQ((**color_it)[rstd::usize(3)], 0.5f);
    EXPECT_GT(material->customShader.value_version, value_version);

    const auto updated_version = material->customShader.value_version;
    EXPECT_FALSE(scene.SetMaterialShaderValue(*material, ""_str, owe::ShaderValue(1.0f)));
    EXPECT_EQ(material->customShader.value_version, updated_version);

    auto mutation = scene.SetMaterialTextureSlot(*material, rstd::u32(), "tex/runtime"_str);
    EXPECT_TRUE(mutation.changed);
    ASSERT_TRUE(mutation.material.is_some());
    ASSERT_TRUE(scene.Texture("tex/runtime"_str).is_some());
    EXPECT_EQ(material->textures[rstd::usize(0)].as_str(), "tex/runtime"_str);

    auto unchanged = scene.SetMaterialTextureSlot(*material, rstd::u32(), "tex/runtime"_str);
    EXPECT_FALSE(unchanged.changed);
    EXPECT_TRUE(unchanged.material.is_none());

    auto spec = scene.SetMaterialTextureSlot(*material, rstd::u32(1), "_rt_default"_str);
    EXPECT_TRUE(spec.changed);
    EXPECT_TRUE(scene.Texture("_rt_default"_str).is_none());
    ASSERT_GE(material->textures.len().to_primitive(), 2u);
    EXPECT_EQ(material->textures[rstd::usize(1)].as_str(), "_rt_default"_str);
    EXPECT_EQ(material->DirtyFlags(), owe::SceneMaterialDirtyTextureBindings);
    auto texture_events = scene.ConsumePreparedMaterialDirtyEvents();
    ASSERT_EQ(texture_events.len(), usize(1));
    EXPECT_EQ(texture_events[usize()].flags, owe::SceneMaterialDirtyTextureBindings);
}

TEST(SceneMaterialRuntimeMutation, ZeroFillsShortShaderVectorsToDeclaredShape) {
    owe::SceneMaterial material;
    auto               shader = Arc<owe::SceneShader>::make();
    owe::ShaderValues  defaults;
    (void)defaults.insert(
        "g_CloudSpeeds"_Str,
        owe::ShaderValue(owe::ShaderValue(rstd::array<float, 4> { 0.01f, 0.01f, -0.02f, -0.02f })));
    shader.get_mut().unwrap()->default_uniforms =
        owe::SceneShaderDefaults::from(rstd::move(defaults));
    material.customShader.shader = Some(rstd::move(shader));

    ASSERT_TRUE(material.SetShaderValue("g_CloudSpeeds"_str,
                                        owe::ShaderValue(rstd::array<float, 2> { 0.01f, -0.02f })));

    const auto& value = (**material.customShader.constValues.get("g_CloudSpeeds"_str));
    ASSERT_EQ(value.size(), rstd::usize(4));
    EXPECT_FLOAT_EQ(value[rstd::usize(0)], 0.01f);
    EXPECT_FLOAT_EQ(value[rstd::usize(1)], -0.02f);
    EXPECT_FLOAT_EQ(value[rstd::usize(2)], 0.0f);
    EXPECT_FLOAT_EQ(value[rstd::usize(3)], 0.0f);
}

TEST(SceneMaterialRuntimeMutation, MirrorsShaderValuesToShadowVariant) {
    auto                        shadow = owe::SceneRef<owe::SceneMaterial>::make();
    owe::SceneShaderVariantDesc shadow_variant;
    shadow_variant.shader_name = "shadowcaster"_Str;
    shadow_variant.stages.push(owe::SceneShaderVariantStage {});
    (void)shadow_variant.stages[usize()].uniforms.insert("g_StrengthBase"_Str, "float"_Str);
    shadow->customShader.variant = Some(owe::SceneShaderVariant::from(rstd::move(shadow_variant)));

    owe::SceneMaterial material;
    auto               shader = Arc<owe::SceneShader>::make();
    owe::ShaderValues  defaults;
    (void)defaults.insert("g_StrengthBase"_Str, owe::ShaderValue(0.04f));
    shader.get_mut().unwrap()->default_uniforms =
        owe::SceneShaderDefaults::from(rstd::move(defaults));
    material.customShader.shader = Some(rstd::move(shader));
    material.SetShadowVariant(shadow.clone());

    auto value = shadow->customShader.constValues.get("g_StrengthBase"_str);
    ASSERT_TRUE(value.is_some());
    EXPECT_FLOAT_EQ((**value)[usize()], 0.04f);

    ASSERT_TRUE(material.SetShaderValue("g_StrengthBase"_str, owe::ShaderValue(0.08f)));

    value = shadow->customShader.constValues.get("g_StrengthBase"_str);
    ASSERT_TRUE(value.is_some());
    EXPECT_FLOAT_EQ((**value)[usize()], 0.08f);
}

TEST(SceneMaterialShaderVariant, CarriesCompileDescriptorThroughMaterialMove) {
    owe::SceneMaterial material;
    material.name = "variant"_Str;

    owe::SceneShaderVariantDesc variant;
    variant.scene_id    = "scene"_Str;
    variant.shader_name = "genericimage"_Str;
    (void)variant.input_combos.insert("BLENDMODE"_Str, "1"_Str);
    (void)variant.resolved_combos.insert("BLENDMODE"_Str, "1"_Str);
    (void)variant.resolved_combos.insert("TEX0FORMAT"_Str, "FORMAT_R8"_Str);
    (void)variant.uniform_aliases.insert("brightness"_Str, "u_Brightness"_Str);
    variant.default_textures.push(
        owe::SceneShaderDefaultTexture { .slot = i32(), .texture = "tex/default"_Str });
    variant.sampler_bindings.push(
        owe::SceneSamplerBinding { .texture_slot = 0, .shader_member = "u_Albedo"_Str });
    variant.texture_infos.push(owe::SceneShaderTextureCompileInfo {
        .enabled    = true,
        .components = { true, false, true, false },
    });
    variant.stages.push(owe::SceneShaderVariantStage {
        .stage      = owe::ShaderType::VERTEX,
        .source_key = "/assets/shaders/genericimage.vert"_Str,
        .source     = "vertex source"_Str,
    });
    material.customShader.variant = Some(owe::SceneShaderVariant::from(rstd::move(variant)));

    auto mesh = owe::SceneRef<owe::SceneMesh>::make();
    mesh->AddMaterial(std::move(material));
    auto* moved = mesh->MaterialSlots()[usize()].as_ptr().as_raw_ptr();
    ASSERT_NE(moved, nullptr);
    ASSERT_TRUE(moved->customShader.variant.is_some());

    const auto& stored = moved->customShader.variant->Description();
    EXPECT_TRUE(stored.Valid());
    EXPECT_EQ(stored.scene_id, "scene"_str);
    EXPECT_EQ(stored.shader_name, "genericimage"_str);
    ASSERT_TRUE(stored.resolved_combos.contains_key("TEX0FORMAT"_str));
    EXPECT_EQ((**stored.resolved_combos.get("TEX0FORMAT"_str)).as_str(), "FORMAT_R8"_str);
    ASSERT_EQ(stored.default_textures.len().to_primitive(), 1u);
    EXPECT_EQ(stored.default_textures[usize(0)].texture, "tex/default"_str);
    ASSERT_EQ(stored.sampler_bindings.len().to_primitive(), 1u);
    EXPECT_EQ(stored.sampler_bindings[usize()].shader_member, "u_Albedo"_str);
    ASSERT_EQ(stored.texture_infos.len().to_primitive(), 1u);
    EXPECT_TRUE(stored.texture_infos[usize(0)].components[rstd::usize(2)]);
    ASSERT_EQ(stored.stages.len().to_primitive(), 1u);
    EXPECT_EQ(stored.stages[usize(0)].source_key, "/assets/shaders/genericimage.vert"_str);
}

TEST(SceneMaterial, PreservesOwnedStateAcrossCopyAndMove) {
    owe::SceneMaterial material;
    material.textures.clear();
    material.textures.push("masks/padded"_Str);
    material.texture_metadata.push(owe::SceneMaterialTextureMetadata {
        .has_extent    = true,
        .source_extent = { 1024.0f, 1024.0f },
        .sample_extent = { 960.0f, 540.0f },
    });
    auto curve = Arc<owe::SceneAnimationCurve>::make();
    curve.get_mut().unwrap()->c0.push({ .frame = i32(), .value = 0.25f });
    auto clip = Arc<owe::SceneAnimationClip>::make(
        owe::SceneAnimationClipSpec { .name = String::make("shared"_str) });
    auto playback = owe::SceneRef<owe::SceneAnimationPlayback>::make(rstd::move(clip));
    auto track    = Arc<owe::SceneAnimationTrack>::make(
        owe::SceneAnimationTrack { .curve = curve.clone(), .playback = playback.clone() });
    (void)material.customShader.valueAnimations.insert(String::make("u_Alpha"_str),
                                                       owe::SceneShaderValueAnimation {
                                                           .base  = owe::ShaderValue(1.0f),
                                                           .track = Some(track.clone()),
                                                       });
    (void)material.customShader.valueAnimations.insert(
        String::make("u_Color"_str),
        owe::SceneShaderValueAnimation {
            .base  = owe::ShaderValue(0.5f),
            .track = Some(Arc<owe::SceneAnimationTrack>::make(track->Share())),
        });

    owe::SceneMaterial copied = material;
    ASSERT_EQ(copied.texture_metadata.len().to_primitive(), 1u);
    EXPECT_TRUE(copied.texture_metadata[rstd::usize(0)].has_extent);
    EXPECT_EQ(copied.texture_metadata[rstd::usize(0)].source_extent,
              (rstd::array<float, 2> { 1024.0f, 1024.0f }));
    EXPECT_EQ(copied.texture_metadata[rstd::usize(0)].sample_extent,
              (rstd::array<float, 2> { 960.0f, 540.0f }));
    auto original_animation = material.customShader.valueAnimations.get("u_Alpha"_str);
    auto copied_animation   = copied.customShader.valueAnimations.get("u_Alpha"_str);
    auto copied_peer        = copied.customShader.valueAnimations.get("u_Color"_str);
    ASSERT_TRUE(original_animation.is_some());
    ASSERT_TRUE(copied_animation.is_some());
    ASSERT_TRUE(copied_peer.is_some());
    ASSERT_TRUE((**original_animation).track.is_some());
    ASSERT_TRUE((**copied_animation).track.is_some());
    ASSERT_TRUE((**copied_peer).track.is_some());
    EXPECT_EQ((**(**original_animation).track).curve.as_ptr().as_raw_ptr(),
              (**(**copied_animation).track).curve.as_ptr().as_raw_ptr());
    EXPECT_NE((**(**original_animation).track).playback.as_ptr().as_raw_ptr(),
              (**(**copied_animation).track).playback.as_ptr().as_raw_ptr());
    EXPECT_EQ((**(**copied_animation).track).playback.as_ptr().as_raw_ptr(),
              (**(**copied_peer).track).playback.as_ptr().as_raw_ptr());
    owe::SceneNode copied_owner;
    copied.RegisterAnimations(copied_owner);
    auto copied_named = copied_owner.NamedAnimation("shared"_str);
    ASSERT_TRUE(copied_named.is_some());
    EXPECT_EQ((*copied_named).as_ptr().as_raw_ptr(),
              (**(**copied_animation).track).playback.as_ptr().as_raw_ptr());

    auto mesh = owe::SceneRef<owe::SceneMesh>::make();
    mesh->AddMaterial(std::move(material));
    const auto* moved = mesh->MaterialSlots()[usize()].as_ptr().as_raw_ptr();
    ASSERT_NE(moved, nullptr);
    ASSERT_EQ(moved->texture_metadata.len().to_primitive(), 1u);
    EXPECT_EQ(moved->texture_metadata[rstd::usize(0)].sample_extent,
              (rstd::array<float, 2> { 960.0f, 540.0f }));
    auto moved_animation = moved->customShader.valueAnimations.get("u_Alpha"_str);
    ASSERT_TRUE(moved_animation.is_some());
    ASSERT_TRUE((**moved_animation).track.is_some());
    EXPECT_EQ((*(**moved_animation).track).as_ptr().as_raw_ptr(), track.as_ptr().as_raw_ptr());
}

TEST(SceneMaterialShaderVariant, SharesPublishedDescriptionAndKeepsInstancesIndependent) {
    owe::SceneMaterial          original;
    owe::SceneShaderVariantDesc variant;
    variant.shader_name = "clone-test"_Str;
    variant.scene_id    = "owned-scene"_Str;
    (void)variant.uniform_aliases.insert("brightness"_Str, "u_Brightness"_Str);
    variant.stages.push(owe::SceneShaderVariantStage {
        .stage      = owe::ShaderType::FRAGMENT,
        .source_key = "/owned/shader.frag"_Str,
        .source     = "source"_Str,
    });
    (void)variant.stages[usize()].uniforms.insert("u_Color"_Str, "float4"_Str);
    variant.default_textures.push({ .slot = i32(3), .texture = "owned/default-texture"_Str });
    variant.texture_infos.push({ .enabled = true });
    variant.sampler_bindings.push({ .texture_slot = 3, .shader_member = "u_SourceImage"_Str });
    variant.uniform_blocks.push(
        { .name = "uniform_block_with_owned_name"_Str, .identity = u64(41) });
    owe::SceneShaderDescriptorSetInterface set { .set = u32(2), .identity = u64(42) };
    set.bindings.push({ .name = "descriptor_binding_with_owned_name"_Str, .binding = u32(3) });
    variant.descriptor_sets.push(rstd::move(set));
    owe::ShaderValues defaults;
    (void)defaults.insert("u_Color"_Str, owe::ShaderValue(0.25f));
    variant.default_uniforms      = owe::SceneShaderDefaults::from(rstd::move(defaults));
    const auto* stages            = variant.stages.as_slice().as_raw_ptr();
    original.customShader.variant = Some(owe::SceneShaderVariant::from(rstd::move(variant)));
    original.textures.push("instance/texture"_Str);
    (void)original.customShader.constValues.insert("u_Color"_Str, owe::ShaderValue(0.5f));
    auto        copied = original;
    const auto& target = copied.customShader.variant->Description();
    static_assert(rstd::mtp::same_as<decltype(copied.customShader.variant->Description()),
                                     const owe::SceneShaderVariantDesc&>);
    EXPECT_EQ(&original.customShader.variant->Description(), &target);
    EXPECT_EQ(target.stages.as_slice().as_raw_ptr(), stages);
    auto source = target.clone();
    source.stages[usize()].source.push_str(" changed"_str);
    EXPECT_EQ(owe::ClassifySceneShaderVariantMutation(source, target),
              owe::SceneMaterialDirtyPipeline);
    (void)source.stages[usize()].uniforms.insert("u_Color"_Str, "float2"_Str);
    ASSERT_TRUE(target.stages[usize()].uniforms.contains_key("u_Color"_str));
    EXPECT_EQ((**target.stages[usize()].uniforms.get("u_Color"_str)).as_str(), "float4"_str);
    source.stages[usize()].source_key.clear();
    source.default_textures[usize()].texture.clear();
    source.texture_infos[usize()].enabled = false;
    source.scene_id.clear();
    source.shader_name.clear();
    (void)source.uniform_aliases.insert("brightness"_Str, "changed"_Str);
    ASSERT_TRUE(target.uniform_aliases.contains_key("brightness"_str));
    EXPECT_EQ((**target.uniform_aliases.get("brightness"_str)).as_str(), "u_Brightness"_str);
    EXPECT_EQ(target.scene_id.as_str(), "owned-scene"_str);
    EXPECT_EQ(target.shader_name.as_str(), "clone-test"_str);
    EXPECT_EQ(target.stages[usize()].source.as_str(), "source"_str);
    EXPECT_EQ(target.stages[usize()].source_key.as_str(), "/owned/shader.frag"_str);
    EXPECT_EQ(target.default_textures[usize()].texture.as_str(), "owned/default-texture"_str);
    EXPECT_TRUE(target.texture_infos[usize()].enabled);
    source.sampler_bindings[usize()].shader_member = "changed"_Str;
    source.uniform_blocks[usize()].name.clear();
    source.descriptor_sets[usize()].bindings[usize()].name.clear();
    EXPECT_EQ(target.sampler_bindings[usize()].shader_member.as_str(), "u_SourceImage"_str);
    EXPECT_EQ(target.uniform_blocks[usize()].name.as_str(), "uniform_block_with_owned_name"_str);
    EXPECT_EQ(target.descriptor_sets[usize()].bindings[usize()].name.as_str(),
              "descriptor_binding_with_owned_name"_str);
    EXPECT_EQ(target.uniform_blocks[usize()].identity, u64(41));
    EXPECT_EQ(target.descriptor_sets[usize()].identity, u64(42));
    original.customShader.variant = Some(owe::SceneShaderVariant::from(rstd::move(source)));
    EXPECT_NE(&original.customShader.variant->Description(), &target);
    (void)original.SetShaderValue("u_Color"_str, owe::ShaderValue(0.75f));
    original.textures[usize()] = "instance/changed"_Str;
    EXPECT_FLOAT_EQ((**copied.customShader.constValues.get("u_Color"_str))[usize()], 0.5f);
    EXPECT_FLOAT_EQ((**target.default_uniforms.get("u_Color"_str))[usize()], 0.25f);
    EXPECT_EQ(copied.textures[usize()], "instance/texture"_str);
    auto cloned = copied.customShader.variant->clone();
    cloned.clone_from(cloned);
    EXPECT_EQ(&cloned.Description(), &target);
    copied.customShader.variant   = None();
    original.customShader.variant = None();
    EXPECT_EQ(cloned.Description().stages[usize()].source, "source"_str);
    EXPECT_EQ(cloned.Description().descriptor_sets[usize()].identity, u64(42));
}

TEST(SceneMaterialShaderVariant, MovesPublishedDescriptionWithoutLeavingBorrowedState) {
    owe::SceneShaderVariant empty;
    EXPECT_FALSE(empty.Valid());
    EXPECT_FALSE(empty.clone().Valid());
    EXPECT_TRUE(empty.Description().stages.is_empty());
    owe::SceneShaderVariantDesc desc;
    desc.shader_name = "move"_Str;
    desc.stages.push({ .source = "source"_Str });
    auto        original  = owe::SceneShaderVariant::from(rstd::move(desc));
    auto        retained  = original.clone();
    const auto* published = &original.Description();
    auto        moved     = rstd::move(original);
    EXPECT_FALSE(original.Valid());
    EXPECT_TRUE(original.Description().stages.is_empty());
    EXPECT_EQ(&moved.Description(), published);
    empty = rstd::move(moved);
    EXPECT_FALSE(moved.Valid());
    EXPECT_EQ(&empty.Description(), published);
    EXPECT_EQ(&retained.Description(), published);
    auto& alias = empty;
    empty       = rstd::move(alias);
    EXPECT_TRUE(empty.Valid());
}

TEST(SceneShader, ResolvesLoaderDefinedSamplerMember) {
    owe::SceneShaderDesc desc;
    desc.sampler_bindings.push(
        owe::SceneSamplerBinding { .texture_slot = 3, .shader_member = "u_SourceImage"_Str });
    owe::SceneShader shader(rstd::move(desc));

    EXPECT_EQ(shader.SamplerMember(3), "u_SourceImage"_str);
    EXPECT_TRUE(shader.SamplerMember(0).is_empty());
}

TEST(SceneShaderDefaults, SharesPublishedValuesAndRetainsReplacedVersions) {
    owe::ShaderValues values;
    Vec<float>        large;
    large.resize(usize(32), 0.25f);
    (void)values.insert("array"_Str, owe::ShaderValue(large.as_slice()));
    auto original = owe::SceneShaderDefaults::from(rstd::move(values));
    auto retained = original.clone();
    static_assert(rstd::mtp::same_as<decltype(original.Values()), const owe::ShaderValues&>);
    EXPECT_EQ(&original.Values(), &retained.Values());
    EXPECT_EQ((**original.get("array"_str)).data(), (**retained.get("array"_str)).data());
    auto moved = rstd::move(original);
    EXPECT_TRUE(original.is_empty());
    EXPECT_EQ(&moved.Values(), &retained.Values());
    moved.clone_from(moved);
    EXPECT_EQ(&moved.Values(), &retained.Values());
    owe::ShaderValues replacement;
    (void)replacement.insert("array"_Str, owe::ShaderValue(0.75f));
    moved = owe::SceneShaderDefaults::from(rstd::move(replacement));
    EXPECT_NE(&moved.Values(), &retained.Values());
    EXPECT_FLOAT_EQ((**retained.get("array"_str))[usize(31)], 0.25f);
    original = rstd::move(moved);
    EXPECT_TRUE(moved.is_empty());
    EXPECT_FLOAT_EQ((**original.get("array"_str))[usize()], 0.75f);
}

TEST(SceneShaderDefaults, ComparesFloatBitsAndLayoutInsteadOfOwnerIdentity) {
    auto publish = [](float value, bool zero_fill) {
        owe::ShaderValues     values;
        owe::UniformValueView view { .data = &value, .size = usize(1) };
        view.layout.zero_fill_tail = zero_fill;
        (void)values.insert("value"_Str, owe::ShaderValue(view));
        return owe::SceneShaderDefaults::from(rstd::move(values));
    };
    EXPECT_TRUE(publish(0.25f, false) == publish(0.25f, false));
    EXPECT_FALSE(publish(0.0f, false) == publish(-0.0f, false));
    EXPECT_FALSE(publish(0.25f, false) == publish(0.25f, true));
    const auto nan = rstd::bit_cast<float>(rstd::uint32_t(0x7fc00001));
    EXPECT_TRUE(publish(nan, false) == publish(nan, false));
}

TEST(SceneMaterialShaderVariant, RefreshesDefaultValuesWithoutRebuildingPipeline) {
    auto publish = [](float value) {
        owe::ShaderValues values;
        (void)values.insert("value"_Str, owe::ShaderValue(value));
        return owe::SceneShaderDefaults::from(rstd::move(values));
    };
    owe::SceneShaderVariantDesc current;
    current.shader_name = "defaults"_Str;
    current.stages.push({ .source = "source"_Str, .code_hash = usize(42) });
    current.default_uniforms = publish(0.25f);
    auto equal               = current.clone();
    equal.default_uniforms   = publish(0.25f);
    EXPECT_EQ(owe::ClassifySceneShaderVariantMutation(current, equal), owe::SceneMaterialDirtyNone);
    auto next             = current.clone();
    next.default_uniforms = publish(0.75f);
    EXPECT_EQ(owe::ClassifySceneShaderVariantMutation(current, next),
              owe::SceneMaterialDirtyResources);
    auto changed_source                   = next.clone();
    changed_source.stages[usize()].source = "changed"_Str;
    EXPECT_EQ(owe::ClassifySceneShaderVariantMutation(current, changed_source),
              owe::SceneMaterialDirtyResources | owe::SceneMaterialDirtyPipeline);

    owe::SceneMaterial material;
    material.customShader.variant = Some(owe::SceneShaderVariant::from(rstd::move(current)));
    auto shader                   = Arc<owe::SceneShader>::make();
    shader.get_mut().unwrap()->default_uniforms = next.default_uniforms.clone();
    EXPECT_TRUE(material.SetShaderVariant(Some(shader.clone()),
                                          owe::SceneShaderVariant::from(rstd::move(next))));
    EXPECT_EQ(material.ConsumeDirtyFlags(), owe::SceneMaterialDirtyResources);
    EXPECT_FLOAT_EQ((**(*material.customShader.shader)->default_uniforms.get("value"_str))[usize()],
                    0.75f);
    EXPECT_FALSE(
        material.SetShaderVariant(Some(shader.clone()), material.customShader.variant->clone()));
}

TEST(SceneMaterialShaderVariant, AppliesCompiledVariantThroughSceneOwner) {
    owe::Scene scene;
    scene.RootMut()->ID() = rstd::i32(1);

    auto node  = owe::SceneRef<owe::SceneNode>::make();
    node->ID() = rstd::i32(2);
    auto mesh  = MakeSingleSubmesh("variant");
    node->AddMesh(mesh.clone());
    scene.RootMut()->AppendChild(node.clone());

    auto* material = mesh->MaterialSlots()[usize()].as_ptr().as_raw_ptr();
    ASSERT_NE(material, nullptr);

    EXPECT_FALSE(scene.SetMaterialShaderVariant(*material, {}).changed);
    EXPECT_EQ(material->DirtyFlags(), owe::SceneMaterialDirtyNone);

    owe::SceneShaderDesc shader_desc { .name = "variant-next"_Str };
    shader_desc.codes.push(
        owe::ShaderCode::from(rstd::array<rstd::uint32_t, 3> { 1u, 2u, 3u }.as_slice()));
    auto shader = Arc<owe::SceneShader>::make(rstd::move(shader_desc));

    owe::SceneShaderVariantDesc variant;
    variant.scene_id    = "scene"_Str;
    variant.shader_name = "variant-next"_Str;
    (void)variant.resolved_combos.insert("USE_COLOR"_Str, "1"_Str);
    variant.stages.push(owe::SceneShaderVariantStage {
        .stage      = owe::ShaderType::VERTEX,
        .source_key = "/assets/shaders/variant-next.vert"_Str,
        .source     = "source"_Str,
    });

    auto mutation = scene.SetMaterialShaderVariant(
        *material,
        owe::SceneShaderVariantMutation {
            .shader  = Some(shader.clone()),
            .variant = owe::SceneShaderVariant::from(variant.clone()),
        });

    EXPECT_TRUE(mutation.changed);
    ASSERT_TRUE(mutation.material.is_some());
    ASSERT_TRUE(material->customShader.shader);
    EXPECT_EQ((*material->customShader.shader).as_ptr().as_raw_ptr(), shader.as_ptr().as_raw_ptr());
    ASSERT_TRUE(material->customShader.variant.is_some());
    ASSERT_TRUE(material->customShader.variant->Description().resolved_combos.contains_key(
        "USE_COLOR"_str));
    EXPECT_EQ((**material->customShader.variant->Description().resolved_combos.get("USE_COLOR"_str))
                  .as_str(),
              "1"_str);
    EXPECT_EQ(material->DirtyFlags(), owe::SceneMaterialDirtyGraph);

    auto events = scene.ConsumePreparedMaterialDirtyEvents();
    ASSERT_EQ(events.len(), usize(1));
    EXPECT_EQ(events[usize()].material.index, mutation.material->index);
    EXPECT_EQ(events[usize()].flags, owe::SceneMaterialDirtyGraph);
    EXPECT_EQ(material->DirtyFlags(), owe::SceneMaterialDirtyNone);
}

TEST(SceneMaterialShaderVariant, ClassifiesVariantImpactAndAppliesActiveTextureSlots) {
    owe::Scene scene;
    scene.RootMut()->ID() = rstd::i32(1);

    auto node  = owe::SceneRef<owe::SceneNode>::make();
    node->ID() = rstd::i32(2);
    auto mesh  = MakeSingleSubmesh("variant");
    node->AddMesh(mesh.clone());
    scene.RootMut()->AppendChild(node.clone());

    auto* material = mesh->MaterialSlots()[usize()].as_ptr().as_raw_ptr();
    ASSERT_NE(material, nullptr);
    material->textures.clear();
    material->textures.push("tex/a"_Str);
    material->textures.push(""_Str);
    material->customShader.shader = Some(Arc<owe::SceneShader>::make());

    owe::SceneShaderVariantDesc current;
    current.scene_id    = "scene"_Str;
    current.shader_name = "variant"_Str;
    current.texture_slots.clear();
    current.texture_slots.push("tex/a"_Str);
    current.texture_slots.push("tex/b"_Str);
    (void)current.resolved_combos.insert("USE_B"_Str, "0"_Str);
    current.descriptor_layout_hash = usize(1000);
    current.stages.push(owe::SceneShaderVariantStage {
        .stage      = owe::ShaderType::FRAGMENT,
        .source_key = "/assets/shaders/variant.frag"_Str,
        .source     = "source"_Str,
        .code_hash  = rstd::usize(100),
    });
    (void)current.stages[usize()].active_texture_slots.insert(u32());
    (void)current.stages[usize()].uniforms.insert("u_Color"_Str, "float4"_Str);
    material->customShader.variant = Some(owe::SceneShaderVariant::from(current.clone()));

    auto hash_only                       = current.clone();
    hash_only.stages[usize(0)].code_hash = rstd::usize(101);
    owe::SceneShaderDesc hash_desc { .name = "variant"_Str };
    hash_desc.codes.push(owe::ShaderCode::from(rstd::array<rstd::uint32_t, 1> { 101u }.as_slice()));
    auto hash_shader = Arc<owe::SceneShader>::make(rstd::move(hash_desc));
    auto hash_rt     = scene.SetMaterialShaderVariant(
        *material,
        owe::SceneShaderVariantMutation {
            .shader  = Some(hash_shader.clone()),
            .variant = owe::SceneShaderVariant::from(hash_only.clone()),
        });

    EXPECT_TRUE(hash_rt.changed);
    EXPECT_EQ(material->DirtyFlags(), owe::SceneMaterialDirtyPipeline);

    auto hash_events = scene.ConsumePreparedMaterialDirtyEvents();
    ASSERT_EQ(hash_events.len(), usize(1));
    EXPECT_EQ(hash_events[usize()].flags, owe::SceneMaterialDirtyPipeline);

    auto layout_only                   = hash_only.clone();
    layout_only.descriptor_layout_hash = usize(2000);
    owe::SceneShaderDesc layout_desc { .name = "variant"_Str };
    layout_desc.codes.push(
        owe::ShaderCode::from(rstd::array<rstd::uint32_t, 1> { 102u }.as_slice()));
    auto layout_shader = Arc<owe::SceneShader>::make(rstd::move(layout_desc));
    auto layout_rt     = scene.SetMaterialShaderVariant(
        *material,
        owe::SceneShaderVariantMutation {
            .shader  = Some(layout_shader.clone()),
            .variant = owe::SceneShaderVariant::from(layout_only.clone()),
        });

    EXPECT_TRUE(layout_rt.changed);
    EXPECT_EQ(material->DirtyFlags(),
              owe::SceneMaterialDirtyResources | owe::SceneMaterialDirtyPipeline);

    auto layout_events = scene.ConsumePreparedMaterialDirtyEvents();
    ASSERT_EQ(layout_events.len(), usize(1));
    EXPECT_EQ(layout_events[usize()].flags,
              owe::SceneMaterialDirtyResources | owe::SceneMaterialDirtyPipeline);

    auto same_slots = layout_only.clone();
    (void)same_slots.resolved_combos.insert("USE_B"_Str, "2"_Str);
    same_slots.stages[usize(0)].code_hash = rstd::usize(103);
    owe::SceneShaderDesc shader_desc { .name = "variant"_Str };
    shader_desc.codes.push(owe::ShaderCode::from(rstd::array<rstd::uint32_t, 1> { 1u }.as_slice()));
    auto shader      = Arc<owe::SceneShader>::make(rstd::move(shader_desc));
    auto pipeline_rt = scene.SetMaterialShaderVariant(
        *material,
        owe::SceneShaderVariantMutation {
            .shader  = Some(shader.clone()),
            .variant = owe::SceneShaderVariant::from(same_slots.clone()),
        });

    EXPECT_TRUE(pipeline_rt.changed);
    EXPECT_EQ(material->DirtyFlags(),
              owe::SceneMaterialDirtyResources | owe::SceneMaterialDirtyPipeline);
    ASSERT_EQ(material->textures.len().to_primitive(), 2u);
    EXPECT_EQ(material->textures[rstd::usize(0)].as_str(), "tex/a"_str);
    EXPECT_TRUE(material->textures[rstd::usize(1)].is_empty());

    auto events = scene.ConsumePreparedMaterialDirtyEvents();
    ASSERT_EQ(events.len(), usize(1));
    EXPECT_EQ(events[usize()].flags,
              owe::SceneMaterialDirtyResources | owe::SceneMaterialDirtyPipeline);

    auto graph_slots = same_slots.clone();
    (void)graph_slots.resolved_combos.insert("USE_B"_Str, "1"_Str);
    graph_slots.stages[usize(0)].active_texture_slots.clear();
    (void)graph_slots.stages[usize(0)].active_texture_slots.insert(u32(1));
    owe::SceneShaderDesc graph_desc { .name = "variant"_Str };
    graph_desc.codes.push(owe::ShaderCode::from(rstd::array<rstd::uint32_t, 1> { 2u }.as_slice()));
    auto graph_shader = Arc<owe::SceneShader>::make(rstd::move(graph_desc));
    auto graph_rt     = scene.SetMaterialShaderVariant(
        *material,
        owe::SceneShaderVariantMutation {
            .shader  = Some(graph_shader.clone()),
            .variant = owe::SceneShaderVariant::from(graph_slots.clone()),
        });

    EXPECT_TRUE(graph_rt.changed);
    EXPECT_EQ(material->DirtyFlags(), owe::SceneMaterialDirtyGraph);
    ASSERT_EQ(material->textures.len().to_primitive(), 2u);
    EXPECT_TRUE(material->textures[rstd::usize(0)].is_empty());
    EXPECT_EQ(material->textures[rstd::usize(1)].as_str(), "tex/b"_str);
}

TEST(SceneVisibility, VisibleRuntimeChangeClearsOnlyVisibilityElideReason) {
    owe::Scene scene;
    auto       node = owe::SceneRef<owe::SceneNode>::make();
    node->ID()      = rstd::i32(7);
    node->SetVisible(false);
    scene.RegisterNode(*node, Some(owe::WallpaperLayerId { .value = rstd::i32(7) }));
    scene.RootMut()->AppendChild(node.clone());

    scene.MarkLayerVisibilityElidable(owe::WallpaperLayerId { .value = rstd::i32(7) });
    ASSERT_TRUE(scene.IsLayerElidable(owe::WallpaperLayerId { .value = i32(7) }));

    EXPECT_TRUE(scene.SetNodeVisible(*node.as_ptr(), true));
    EXPECT_TRUE(node->Visible());
    EXPECT_FALSE(scene.IsLayerVisibilityElidable(owe::WallpaperLayerId { .value = i32(7) }));
    EXPECT_FALSE(scene.IsLayerElidable(owe::WallpaperLayerId { .value = i32(7) }));

    scene.MarkLayerStaticElidable(owe::WallpaperLayerId { .value = rstd::i32(7) });
    scene.MarkLayerVisibilityElidable(owe::WallpaperLayerId { .value = rstd::i32(7) });
    EXPECT_FALSE(scene.SetNodeVisible(*node.as_ptr(), true));
    EXPECT_FALSE(scene.IsLayerVisibilityElidable(owe::WallpaperLayerId { .value = i32(7) }));
    EXPECT_TRUE(scene.IsLayerStaticElidable(owe::WallpaperLayerId { .value = i32(7) }));
    EXPECT_TRUE(scene.IsLayerElidable(owe::WallpaperLayerId { .value = i32(7) }));
}

TEST(SceneVisibility, UserBindingVisibilityChangesRequireGraphRebuild) {
    owe::Scene scene;
    auto       node = owe::SceneRef<owe::SceneNode>::make();
    node->ID()      = rstd::i32(7);
    node->SetVisible(false);
    scene.RegisterNode(*node, Some(owe::WallpaperLayerId { .value = rstd::i32(7) }));
    scene.RootMut()->AppendChild(node.clone());

    scene.MarkLayerVisibilityElidable(owe::WallpaperLayerId { .value = rstd::i32(7) });
    node->SetVisibleUserBinding(owe::SceneUserVisibilityBinding {
        .key = rstd::string::String::make("variant"_str),
    });
    EXPECT_TRUE(scene.IsLayerVisibilityElidable(owe::WallpaperLayerId { .value = i32(7) }));
    EXPECT_TRUE(scene.IsLayerElidable(owe::WallpaperLayerId { .value = i32(7) }));
    EXPECT_TRUE(scene.ApplyUserNodeVisibilityBindings("variant"_str, rstd::into<owe::Json>(true)));
    EXPECT_TRUE(node->Visible());
    EXPECT_FALSE(scene.IsLayerElidable(owe::WallpaperLayerId { .value = i32(7) }));
    EXPECT_FALSE(scene.ApplyUserNodeVisibilityBindings("variant"_str, rstd::into<owe::Json>(true)));
    EXPECT_TRUE(scene.ApplyUserNodeVisibilityBindings("variant"_str, rstd::into<owe::Json>(false)));
    EXPECT_FALSE(node->Visible());
    EXPECT_TRUE(scene.IsLayerElidable(owe::WallpaperLayerId { .value = i32(7) }));
}

TEST(SceneVisibility, TransientWritesDoNotDirtyTheFinalGraphState) {
    owe::Scene scene;
    auto       node = owe::SceneRef<owe::SceneNode>::make();
    node->ID()      = rstd::i32(7);
    scene.RegisterNode(*node, Some(owe::WallpaperLayerId { .value = rstd::i32(7) }));
    scene.RootMut()->AppendChild(node.clone());

    EXPECT_FALSE(scene.ConsumeRenderGraphDirty());
    EXPECT_TRUE(scene.SetNodeVisible(*node.as_ptr(), false));
    EXPECT_TRUE(scene.SetNodeVisible(*node.as_ptr(), true));
    EXPECT_FALSE(scene.ConsumeRenderGraphDirty());

    EXPECT_TRUE(scene.SetNodeVisible(*node.as_ptr(), false));
    EXPECT_TRUE(scene.ConsumeRenderGraphDirty());
    EXPECT_FALSE(scene.ConsumeRenderGraphDirty());
}

TEST(SceneRenderTargets, EnsureLinkRenderTargetCreatesOwnedDescriptor) {
    owe::Scene scene;
    scene.SetOrtho({ i32(1920), i32(1080) });

    owe::SceneNode sized;
    sized.SetSize({ 64.0f, 32.0f });
    auto key = scene.EnsureLinkRenderTarget(owe::WallpaperLayerId { .value = rstd::i32(7) }, sized);
    EXPECT_EQ(key, "_rt_link_7"_str);
    auto target = scene.RenderTarget(key.as_str());
    ASSERT_TRUE(target.is_some());
    EXPECT_EQ((**target).width, i32(64));
    EXPECT_EQ((**target).height, i32(32));
    EXPECT_TRUE((**target).initialize_transparent);

    owe::SceneNode fallback;
    auto           fallback_key =
        scene.EnsureLinkRenderTarget(owe::WallpaperLayerId { .value = rstd::i32(8) }, fallback);
    auto fallback_target = scene.RenderTarget(fallback_key.as_str());
    ASSERT_TRUE(fallback_target.is_some());
    EXPECT_EQ((**fallback_target).width, i32(1920));
    EXPECT_EQ((**fallback_target).height, i32(1080));
}

TEST(SceneRenderTargets, ResizeLayerLinkSourceKeepsIdentityAndEmitsExtentChanges) {
    owe::Scene     scene;
    owe::SceneNode source;
    auto           layer = owe::WallpaperLayerId { .value = i32(7) };
    scene.RegisterLayerLinkSource(layer, source, { i32(64), i32(32) });
    auto identity = source.Identity();
    auto key      = scene.EnsureLinkRenderTarget(layer, source);
    EXPECT_TRUE(scene.ResizeLayerLinkSource(layer, { i32(96), i32(48) }));
    EXPECT_TRUE(scene.ResizeLayerLinkSource(layer, { i32(128), i32(64) }));
    EXPECT_FALSE(scene.ResizeLayerLinkSource(layer, { i32(128), i32(64) }));
    EXPECT_EQ(source.Identity(), identity);
    EXPECT_EQ(scene.RegisteredLayerLinkSource(layer), &source);
    EXPECT_EQ(scene.EnsureLinkRenderTarget(layer, source), key);
    auto target = scene.RenderTarget(key.as_str()).unwrap();
    EXPECT_EQ(target->width, i32(128));
    EXPECT_EQ(target->height, i32(64));
    auto events = scene.ConsumePreparedRenderTargetDirtyEvents();
    ASSERT_EQ(events.len(), usize(1));
    EXPECT_EQ(events[usize()].name, key);
    EXPECT_EQ(events[usize()].old_width, i32(64));
    EXPECT_EQ(events[usize()].width, i32(128));
    EXPECT_EQ(events[usize()].height, i32(64));
    EXPECT_TRUE(scene.ResizeLayerLinkSource(layer, { i32(), i32(-1) }));
    EXPECT_EQ(scene.RenderTarget(key.as_str()).unwrap()->width, i32(1));
    EXPECT_FALSE(scene.ResizeLayerLinkSource({ .value = i32(8) }, { i32(16), i32(16) }));
    EXPECT_TRUE(scene.RenderTarget("_rt_link_8"_str).is_none());
}

TEST(SceneRenderTargets, RemovesNodeTargetsWithoutRemovingSharedTargets) {
    owe::Scene scene;
    auto       first      = owe::SceneRef<owe::SceneNode>::make();
    auto       second     = owe::SceneRef<owe::SceneNode>::make();
    auto       first_id   = scene.RegisterNode(*first);
    auto       second_id  = scene.RegisterNode(*second);
    auto       first_key  = scene.NodeResourceKey(first_id, "composite"_str);
    auto       second_key = scene.NodeResourceKey(second_id, "composite"_str);
    scene.RegisterRenderTarget("shared"_Str,
                               owe::SceneRenderTarget { .width = i32(8), .height = i32(8) });
    EXPECT_FALSE(scene.RegisterNodeRenderTarget(first_id, "shared"_Str, {}));
    EXPECT_TRUE(scene.RegisterNodeRenderTarget(
        first_id,
        first_key.clone(),
        owe::SceneRenderTarget { .width = i32(16), .height = i32(16) }));
    EXPECT_TRUE(scene.RegisterNodeRenderTarget(
        second_id,
        second_key.clone(),
        owe::SceneRenderTarget { .width = i32(32), .height = i32(32) }));
    EXPECT_FALSE(scene.RegisterNodeRenderTarget(second_id, first_key.clone(), {}));
    scene.RegisterRenderTarget(first_key.clone(), owe::SceneRenderTarget { .width = i32(99) });
    ASSERT_TRUE(scene.RenderTarget(first_key.as_str()).is_some());
    EXPECT_EQ((**scene.RenderTarget(first_key.as_str())).width, i32(16));
    EXPECT_TRUE(scene.RegisterNodeRenderTarget(
        first_id,
        first_key.clone(),
        owe::SceneRenderTarget { .width = i32(24), .height = i32(24) }));
    auto retained = scene.TargetResource(first_key.as_str());
    ASSERT_TRUE(retained.is_some());
    auto old_id = retained->id();
    EXPECT_TRUE(scene.ResizeRenderTarget(first_key.as_str(), i32(48), i32(48)));
    rstd::array<owe::SceneNodeId, 2> owners { first_id, first_id };
    EXPECT_EQ(scene.RemoveNodeRenderTargets(owners.as_slice()), usize(1));
    EXPECT_TRUE(scene.RenderTarget(first_key.as_str()).is_none());
    EXPECT_TRUE(scene.RenderTarget(second_key.as_str()).is_some());
    EXPECT_TRUE(scene.RenderTarget("shared"_str).is_some());
    EXPECT_TRUE(scene.ConsumePreparedRenderTargetDirtyEvents().is_empty());
    EXPECT_TRUE(retained->valid());
    EXPECT_TRUE(scene.RegisterNodeRenderTarget(first_id, first_key.clone(), {}));
    auto replacement = scene.TargetResource(first_key.as_str());
    ASSERT_TRUE(replacement.is_some());
    EXPECT_NE(replacement->id(), old_id);
    EXPECT_TRUE(scene.RemoveRenderTarget(first_key.as_str()));
    EXPECT_EQ(scene.RemoveNodeRenderTargets(owners.as_slice()), usize());
    EXPECT_TRUE(scene.RegisterNodeRenderTarget(first_id, first_key.clone(), {}));
    rstd::array<owe::SceneNodeId, 2> both { first_id, second_id };
    EXPECT_EQ(scene.RemoveNodeRenderTargets(both.as_slice()), usize(2));
    EXPECT_TRUE(scene.RenderTarget("shared"_str).is_some());
}

TEST(SceneRenderTargets, ReplacesDescriptorBehindStableName) {
    owe::Scene scene;
    scene.RegisterRenderTarget(String::make("_rt_clock"_str),
                               owe::SceneRenderTarget { .width = i32(64), .height = i32(32) });
    scene.RegisterRenderTarget(String::make("_rt_clock"_str),
                               owe::SceneRenderTarget { .width = i32(128), .height = i32(64) });

    auto target = scene.RenderTarget("_rt_clock"_str);
    ASSERT_TRUE(target.is_some());
    EXPECT_EQ((**target).width, i32(128));
    EXPECT_EQ((**target).height, i32(64));
    ASSERT_EQ(scene.RenderTargetNames().len(), usize(1));
    EXPECT_EQ(scene.RenderTargetNames()[usize()], "_rt_clock"_str);
}

TEST(SceneRenderTargets, CoalescesRuntimeExtentChanges) {
    owe::Scene scene;
    scene.RegisterRenderTarget(String::make("_rt_clock"_str),
                               owe::SceneRenderTarget { .width = i32(64), .height = i32(32) });

    EXPECT_TRUE(scene.ResizeRenderTarget("_rt_clock"_str, i32(96), i32(48)));
    EXPECT_TRUE(scene.ResizeRenderTarget("_rt_clock"_str, i32(128), i32(64)));
    EXPECT_FALSE(scene.ResizeRenderTarget("_rt_clock"_str, i32(128), i32(64)));

    auto events = scene.ConsumePreparedRenderTargetDirtyEvents();
    ASSERT_EQ(events.len(), usize(1));
    EXPECT_EQ(events[usize()].name, "_rt_clock"_str);
    EXPECT_EQ(events[usize()].old_width, i32(64));
    EXPECT_EQ(events[usize()].old_height, i32(32));
    EXPECT_EQ(events[usize()].width, i32(128));
    EXPECT_EQ(events[usize()].height, i32(64));
    EXPECT_TRUE(scene.ConsumePreparedRenderTargetDirtyEvents().is_empty());
    EXPECT_TRUE(scene.ConsumePreparedMeshDirtyEvents().is_empty());
}

TEST(SceneMaterialTextureDependency, ClassifiesPreparedRefreshCompatibility) {
    EXPECT_EQ(owe::ClassifySceneMaterialTexture(""_str),
              owe::SceneMaterialTextureDependency::Empty);
    EXPECT_EQ(owe::ClassifySceneMaterialTexture("tex/main"_str),
              owe::SceneMaterialTextureDependency::Imported);
    EXPECT_EQ(owe::ClassifySceneMaterialTexture("_rt_default"_str),
              owe::SceneMaterialTextureDependency::RenderTarget);
    EXPECT_EQ(owe::ClassifySceneMaterialTexture("_rt_link_7"_str),
              owe::SceneMaterialTextureDependency::LinkRenderTarget);
    EXPECT_EQ(owe::ClassifySceneMaterialTexture("_rt_MipMappedFrameBuffer"_str),
              owe::SceneMaterialTextureDependency::MipMappedFramebuffer);

    EXPECT_TRUE(owe::CanRefreshSceneMaterialTextureBinding(""_str, "tex/main"_str));
    EXPECT_TRUE(owe::CanRefreshSceneMaterialTextureBinding("tex/a"_str, "tex/b"_str));
    EXPECT_TRUE(owe::CanRefreshSceneMaterialTextureBinding("tex/a"_str, ""_str));
    EXPECT_TRUE(owe::CanRefreshSceneMaterialTextureBinding("_rt_link_7"_str, "_rt_link_7"_str));
    EXPECT_TRUE(owe::CanRefreshSceneMaterialTextureBinding("_rt_default"_str, "_rt_default"_str));
    EXPECT_FALSE(owe::CanRefreshSceneMaterialTextureBinding("tex/a"_str, "_rt_default"_str));
    EXPECT_FALSE(owe::CanRefreshSceneMaterialTextureBinding("_rt_link_7"_str, "tex/a"_str));
    EXPECT_FALSE(owe::CanRefreshSceneMaterialTextureBinding("tex/a"_str, "_rt_link_7"_str));
    EXPECT_FALSE(
        owe::CanRefreshSceneMaterialTextureBinding("tex/a"_str, "_rt_MipMappedFrameBuffer"_str));
    EXPECT_FALSE(owe::CanRefreshSceneMaterialTextureBinding("_rt_default"_str, "tex/a"_str));
    EXPECT_FALSE(owe::CanRefreshSceneMaterialTextureBinding(
        "tex/a"_str, "_rt_default"_str, "_rt_default"_str));
}

TEST(RenderSceneSnapshot, ExtractsDescriptorsAndRenderItems) {
    owe::Scene scene;
    scene.RootMut()->ID() = rstd::i32(1);
    scene.RegisterTexture(String::make("tex/main"_str),
                          owe::SceneTexture { .url = "tex/main"_Str });
    scene.RegisterRenderTarget(String::make("_rt_default"_str),
                               owe::SceneRenderTarget { .width = i32(1920), .height = i32(1080) });
    scene.RegisterRenderTarget(String::make("_rt_mask"_str),
                               owe::SceneRenderTarget { .width = i32(256), .height = i32(256) });

    auto child                                  = owe::SceneRef<owe::SceneNode>::make();
    child->ID()                                 = rstd::i32(42);
    auto mesh                                   = MakeSingleSubmesh("child-material");
    mesh->Submeshes()[usize(0)].output_override = "_rt_mask"_Str;
    mesh->MaterialSlots()[usize()]->textures.push("_rt_link_7"_Str);
    child->AddMesh(mesh.clone());
    scene.RegisterNode(*child, Some(owe::WallpaperLayerId { .value = rstd::i32(42) }));
    scene.RootMut()->AppendChild(child.clone());

    auto snapshot = owe::ExtractRenderSceneSnapshot(scene);
    EXPECT_GT(snapshot.Version().value, rstd::u64());
    ASSERT_EQ(snapshot.RenderItems().len(), rstd::usize(1));
    ASSERT_EQ(snapshot.TextureDescs().len(), rstd::usize(1));
    ASSERT_EQ(snapshot.RenderTargetDescs().len(), rstd::usize(2));

    auto node_id = scene.ResourceIndex().nodeId(*child.as_ptr());
    ASSERT_TRUE(node_id.is_some());
    auto draw_id = scene.ResourceIndex().drawItemFor(*node_id, rstd::u32());
    ASSERT_TRUE(draw_id.is_some());

    auto render_item_id = snapshot.renderItemFor(*draw_id);
    ASSERT_TRUE(render_item_id.is_some());
    const auto* render_item = snapshot.renderItem(*render_item_id);
    ASSERT_NE(render_item, nullptr);
    EXPECT_EQ(render_item->scene_draw_item.index, draw_id->index);
    EXPECT_EQ(render_item->scene_node.index, node_id->index);
    EXPECT_EQ(render_item->source_layer.value, rstd::i32(42));
    ASSERT_TRUE(render_item->output_override.is_some());

    const auto* mask_desc = snapshot.renderTargetDesc(*render_item->output_override);
    ASSERT_NE(mask_desc, nullptr);
    EXPECT_EQ(mask_desc->key, "_rt_mask"_str);
    EXPECT_EQ(mask_desc->desc.width, i32(256));
    EXPECT_EQ(mask_desc->desc.height, i32(256));

    auto tex_desc_id = snapshot.textureDescId("tex/main"_str);
    ASSERT_TRUE(tex_desc_id.is_some());
    const auto* tex_desc = snapshot.textureDesc(*tex_desc_id);
    ASSERT_NE(tex_desc, nullptr);
    EXPECT_EQ(tex_desc->key, "tex/main"_str);
    EXPECT_EQ(tex_desc->desc.url, "tex/main"_str);

    auto layer_items = snapshot.renderItemsFor(owe::WallpaperLayerId { .value = rstd::i32(42) });
    ASSERT_EQ(layer_items.len(), rstd::usize(1));
    EXPECT_EQ(layer_items[rstd::usize()].index, render_item_id->index);
    EXPECT_EQ(layer_items[rstd::usize()].generation, render_item_id->generation);

    auto material_items = snapshot.renderItemsFor(render_item->scene_material);
    ASSERT_EQ(material_items.len(), rstd::usize(1));
    EXPECT_EQ(material_items[rstd::usize()].index, render_item_id->index);
    EXPECT_EQ(material_items[rstd::usize()].generation, render_item_id->generation);

    auto mesh_items = snapshot.renderItemsFor(render_item->scene_mesh);
    ASSERT_EQ(mesh_items.len(), rstd::usize(1));
    EXPECT_EQ(mesh_items[rstd::usize()].index, render_item_id->index);
    EXPECT_EQ(mesh_items[rstd::usize()].generation, render_item_id->generation);

    EXPECT_TRUE(snapshot.HasLinkConsumer(owe::WallpaperLayerId { .value = rstd::i32(7) }));
    EXPECT_FALSE(snapshot.HasLinkConsumer(owe::WallpaperLayerId { .value = rstd::i32(42) }));
    EXPECT_TRUE(snapshot.LinkedLayerIds().contains(rstd::i32(7)));

    auto rebuilt = owe::ExtractRenderSceneSnapshot(scene);
    EXPECT_GT(rebuilt.Version().value, snapshot.Version().value);
    EXPECT_EQ(rebuilt.renderItem(*render_item_id), nullptr);
}

TEST(RenderSceneSnapshot, PlansLinkRenderTargetForElidableLinkedSource) {
    owe::Scene scene;
    scene.SetOrtho({ i32(1920), i32(1080) });
    scene.RegisterRenderTarget(String::make("_rt_default"_str),
                               owe::SceneRenderTarget { .width = i32(1920), .height = i32(1080) });
    scene.RootMut()->ID() = rstd::i32(1);
    scene.MarkLayerStaticElidable(owe::WallpaperLayerId { .value = i32(7) });

    auto source  = owe::SceneRef<owe::SceneNode>::make();
    source->ID() = rstd::i32(7);
    source->SetSize({ 64.0f, 32.0f });
    source->AddMesh(MakeSingleSubmesh("source-material"));
    scene.RootMut()->AppendChild(source.clone());
    scene.RegisterLayerLinkSource(owe::WallpaperLayerId { .value = rstd::i32(7) }, *source);

    auto consumer      = owe::SceneRef<owe::SceneNode>::make();
    consumer->ID()     = rstd::i32(42);
    auto consumer_mesh = MakeSingleSubmesh("consumer-material");
    consumer_mesh->MaterialSlots()[usize()]->textures.push("_rt_link_7"_Str);
    consumer->AddMesh(consumer_mesh.clone());
    scene.RootMut()->AppendChild(consumer.clone());

    auto snapshot = owe::ExtractRenderSceneSnapshot(scene);

    auto link_target = scene.RenderTarget("_rt_link_7"_str);
    ASSERT_TRUE(link_target.is_some());
    EXPECT_EQ((**link_target).width, i32(64));
    EXPECT_EQ((**link_target).height, i32(32));

    auto* link_source = snapshot.linkSource(owe::WallpaperLayerId { .value = rstd::i32(7) });
    ASSERT_NE(link_source, nullptr);
    EXPECT_EQ(link_source->render_target_key, "_rt_link_7"_str);

    const auto* link_desc = snapshot.renderTargetDesc(link_source->render_target);
    ASSERT_NE(link_desc, nullptr);
    EXPECT_EQ(link_desc->key, "_rt_link_7"_str);
    EXPECT_EQ(link_desc->desc.width, i32(64));
    EXPECT_EQ(link_desc->desc.height, i32(32));
}

TEST(RenderSceneSnapshot, UsesRegisteredLayerLinkSource) {
    owe::Scene scene;
    scene.SetOrtho({ i32(1920), i32(1080) });
    scene.RegisterRenderTarget(String::make("_rt_default"_str),
                               owe::SceneRenderTarget { .width = i32(1920), .height = i32(1080) });
    scene.RootMut()->ID() = rstd::i32(1);
    scene.MarkLayerVisibilityElidable(owe::WallpaperLayerId { .value = rstd::i32(7) });

    auto producer = owe::SceneRef<owe::SceneNode>::make();
    producer->SetSize({ 64.0f, 32.0f });
    producer->AddMesh(MakeSingleSubmesh("producer-material"));
    scene.RootMut()->AppendChild(producer.clone());

    auto public_node  = owe::SceneRef<owe::SceneNode>::make();
    public_node->ID() = rstd::i32(7);
    public_node->SetSize({ 320.0f, 180.0f });
    public_node->AddMesh(MakeSingleSubmesh("public-material"));
    scene.RegisterNode(*public_node, Some(owe::WallpaperLayerId { .value = rstd::i32(7) }));
    scene.RootMut()->AppendChild(public_node.clone());
    scene.RegisterLayerLinkSource(owe::WallpaperLayerId { .value = rstd::i32(7) },
                                  *producer.as_ptr());

    auto consumer      = owe::SceneRef<owe::SceneNode>::make();
    consumer->ID()     = rstd::i32(42);
    auto consumer_mesh = MakeSingleSubmesh("consumer-material");
    consumer_mesh->MaterialSlots()[usize()]->textures.push("_rt_link_7"_Str);
    consumer->AddMesh(consumer_mesh.clone());
    scene.RootMut()->AppendChild(consumer.clone());

    auto snapshot = owe::ExtractRenderSceneSnapshot(scene);

    EXPECT_EQ(scene.RegisteredLayerLinkSource(owe::WallpaperLayerId { .value = rstd::i32(7) }),
              producer.as_ptr());
    ASSERT_TRUE(scene.ResolveLayerLinkSource(*producer.as_ptr()).is_some());
    EXPECT_EQ(scene.ResolveLayerLinkSource(*producer.as_ptr())->value, rstd::i32(7));
    EXPECT_TRUE(scene.ResolveLayerLinkSource(*public_node.as_ptr()).is_none());
    auto link_target = scene.RenderTarget("_rt_link_7"_str);
    ASSERT_TRUE(link_target.is_some());
    EXPECT_EQ((**link_target).width, i32(64));
    EXPECT_EQ((**link_target).height, i32(32));
    const auto* link_source = snapshot.linkSource(owe::WallpaperLayerId { .value = rstd::i32(7) });
    ASSERT_NE(link_source, nullptr);
    EXPECT_EQ(link_source->scene_node, producer->Identity());
}

TEST(SceneRenderGroups, ReplacesCameraByLayerId) {
    owe::Scene scene;
    auto       layer = owe::WallpaperLayerId { .value = i32(7) };

    scene.RegisterRenderGroup(layer, String::make("first"_str));
    scene.RegisterRenderGroup(layer, String::make("second"_str));

    auto camera = scene.RenderGroupCamera(layer);
    ASSERT_TRUE(camera.is_some());
    EXPECT_EQ(*camera, "second"_str);
}

TEST(SceneLinkedCameras, UpdatesRegisteredTargets) {
    owe::Scene scene;
    scene.RegisterCamera(String::make("source"_str),
                         owe::SceneRef<owe::SceneCamera>::make(
                             owe::SceneCamera::MakeOrthographic(100.0, 50.0, -1.0, 1.0)));
    scene.RegisterCamera(String::make("linked"_str),
                         owe::SceneRef<owe::SceneCamera>::make(
                             owe::SceneCamera::MakeOrthographic(1.0, 1.0, -1.0, 1.0)));
    scene.RegisterLinkedCamera(String::make("source"_str), String::make("linked"_str));

    scene.UpdateLinkedCamera("source"_str);

    auto linked = scene.Camera("linked"_str);
    ASSERT_TRUE(linked.is_some());
    EXPECT_DOUBLE_EQ((**linked).Width(), 100.0);
    EXPECT_DOUBLE_EQ((**linked).Height(), 50.0);
}

TEST(SceneCameras, ActiveCameraTracksRegisteredReplacement) {
    owe::Scene scene;
    scene.RegisterCamera(String::make("main"_str),
                         owe::SceneRef<owe::SceneCamera>::make(
                             owe::SceneCamera::MakeOrthographic(100.0, 50.0, -1.0, 1.0)));
    ASSERT_TRUE(scene.SetActiveCamera("main"_str));
    scene.RegisterCamera(String::make("main"_str),
                         owe::SceneRef<owe::SceneCamera>::make(
                             owe::SceneCamera::MakeOrthographic(200.0, 80.0, -1.0, 1.0)));

    auto active = scene.ActiveCamera();
    ASSERT_TRUE(active.is_some());
    EXPECT_DOUBLE_EQ((**active).Width(), 200.0);
    EXPECT_EQ(scene.CameraNames().len(), usize(1));
}

TEST(SceneLinkedCameras, ViewDeltaKeepsRelativeFrameAndPropagatesToClones) {
    owe::Scene scene;
    auto       source = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(3840, 2160, 2000, -2000));
    auto node = owe::SceneRef<owe::SceneNode>::make();
    node->SetTranslate({ 1920, 1080, 0 });
    source->AttachOwnedNode(node.clone());
    auto target = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(16.0 / 9.0, 15000, 5, 90));
    target->SetLookAt({ 1920, 1080, 1080 }, { 1920, 1080, 0 }, Eigen::Vector3d::UnitY());
    auto clone = owe::SceneRef<owe::SceneCamera>::make(*target);
    scene.RegisterCamera("source"_Str, source.clone());
    scene.RegisterCamera("target"_Str, target.clone());
    scene.RegisterCamera("clone"_Str, clone.clone());
    scene.RegisterLinkedCamera("source"_Str, "target"_Str, owe::SceneCameraLinkMode::ViewDelta);
    scene.RegisterLinkedCamera("target"_Str, "clone"_Str);
    const Eigen::Matrix4d source_frame = source->GetViewMatrix().inverse();
    const auto            target_base  = target->CameraSnapshot();
    node->SetTranslate({ 1940, 1175.48364f, 0 });
    node->SetRotation({ 0.0f, 0.0f, 0.2f });
    node->SetScale({ 0.9f, 1.1f, 1.0f });
    source->SetViewOffset({ 2, 3, 0 });
    source->SetWidth(1920);
    source->SetHeight(1080);
    scene.UpdateLinkedCamera("source"_str);
    const Eigen::Matrix4d expected = target_base.view * source_frame * source->GetViewMatrix();
    EXPECT_TRUE(target->GetViewMatrix().isApprox(expected));
    EXPECT_TRUE(target->CameraSnapshot().projection.isApprox(target_base.projection));
    EXPECT_TRUE(target->IsPerspective());
    EXPECT_DOUBLE_EQ(target->Fov(), 90);
    EXPECT_DOUBLE_EQ(target->NearClip(), 15000);
    EXPECT_DOUBLE_EQ(target->FarClip(), 5);
    EXPECT_TRUE(clone->GetViewMatrix().isApprox(expected));
    EXPECT_TRUE(clone->GetPosition().isApprox(target->GetPosition()));
    EXPECT_TRUE(clone->CameraSnapshot().projection.isApprox(target_base.projection));
    const auto revision = target->CameraSnapshot().revision;
    scene.UpdateLinkedCamera("source"_str);
    EXPECT_EQ(target->CameraSnapshot().revision, revision);
    node->SetTranslate({ 1920, 1080, 0 });
    node->SetRotation(Eigen::Vector3f::Zero());
    node->SetScale(Eigen::Vector3f::Ones());
    source->SetViewOffset(Eigen::Vector3d::Zero());
    scene.UpdateLinkedCamera("source"_str);
    EXPECT_TRUE(target->GetViewMatrix().isApprox(target_base.view));
    EXPECT_TRUE(clone->GetViewMatrix().isApprox(target_base.view));
    scene.RegisterLinkedCamera("clone"_Str, "source"_Str);
    scene.UpdateLinkedCamera("source"_str);
    EXPECT_FALSE(source->IsPerspective());
}

TEST(SceneCameras, ActiveTransformsUpdateLinkedCamera) {
    owe::Scene scene;
    auto       source = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(1.0, 0.01, 1000.0, 53.0));
    source->SetLookAt({ 0.0, 0.0, 10.0 }, Eigen::Vector3d::Zero(), Eigen::Vector3d::UnitY());
    auto linked = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(1.0, 0.01, 1000.0, 53.0));
    scene.RegisterCamera(String::make("main"_str), rstd::move(source));
    scene.RegisterCamera(String::make("linked"_str), rstd::move(linked));
    scene.RegisterLinkedCamera(String::make("main"_str), String::make("linked"_str));
    ASSERT_TRUE(scene.SetActiveCamera("main"_str));

    const owe::SceneCameraTransforms transforms {
        .eye    = { 3.0, 4.0, 5.0 },
        .center = { 0.0, 1.0, 0.0 },
        .up     = { 0.0, 1.0, 0.0 },
    };
    ASSERT_TRUE(scene.SetActiveCameraTransforms(transforms));

    auto current = scene.ActiveCameraTransforms();
    auto copy    = scene.Camera("linked"_str);
    ASSERT_TRUE(current.is_some());
    ASSERT_TRUE(copy.is_some());
    EXPECT_TRUE(current->eye.isApprox(transforms.eye));
    EXPECT_TRUE((**copy).Transforms().eye.isApprox(transforms.eye));
    EXPECT_TRUE((**copy).Transforms().center.isApprox(transforms.center));
}

TEST(SceneGeometryDataGeneration, IncrementsWhenGeometryDataChanges) {
    rstd::initializer_list<owe::SceneVertexArray::SceneVertexAttribute> attrs {
        { .name = "a_Position"_Str, .type = owe::VertexType::FLOAT3 },
    };
    owe::SceneVertexArray vertices(attrs, rstd::usize(2));
    auto                  vertex_generation = vertices.DataGeneration();

    std::array<float, 6> positions { 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f };
    ASSERT_TRUE(vertices.SetVertex(
        "a_Position"_str,
        rstd::slice<float>::from_raw_parts(positions.data(), rstd::usize(positions.size()))));
    EXPECT_GT(vertices.DataGeneration(), vertex_generation);

    vertex_generation = vertices.DataGeneration();
    vertices.ResetSize();
    EXPECT_GT(vertices.DataGeneration(), vertex_generation);

    owe::SceneIndexArray    indices(rstd::usize(6));
    auto                    index_generation = indices.DataGeneration();
    std::array<uint32_t, 3> tri { 0, 1, 2 };
    indices.Assign(
        rstd::usize(),
        rstd::slice<rstd::uint32_t>::from_raw_parts(tri.data(), rstd::usize(tri.size())));
    EXPECT_GT(indices.DataGeneration(), index_generation);
}

TEST(SceneVertexArray, RewritePublishesSizeAndGenerationOnce) {
    rstd::initializer_list<owe::SceneVertexArray::SceneVertexAttribute> attrs {
        { .name = "a_Position"_Str, .type = owe::VertexType::FLOAT3 },
    };
    owe::SceneVertexArray vertices(attrs, rstd::usize(3));
    auto                  generation = vertices.DataGeneration();

    auto first = vertices.RewriteVertices([&](owe::SceneVertexWriter& writer) {
        EXPECT_EQ(writer.Stride(), rstd::usize(4));
        EXPECT_EQ(writer.Capacity(), rstd::usize(3));
        for (rstd::usize index {}; index < rstd::usize(3); ++index) {
            auto vertex = writer.AppendZeroedVertex();
            ASSERT_TRUE(vertex.is_some());
            (*vertex)[rstd::usize()]  = static_cast<float>(index.to_primitive() + 1);
            (*vertex)[rstd::usize(1)] = static_cast<float>(index.to_primitive() + 2);
            (*vertex)[rstd::usize(2)] = static_cast<float>(index.to_primitive() + 3);
        }
        EXPECT_EQ(writer.Written(), rstd::usize(3));
        EXPECT_EQ(vertices.DataGeneration(), generation);
    });

    EXPECT_FALSE(first.overflowed);
    EXPECT_EQ(first.vertex_count, rstd::usize(3));
    EXPECT_EQ(first.capacity, rstd::usize(3));
    EXPECT_EQ(vertices.DataGeneration(), generation + rstd::u64(1));
    EXPECT_EQ(vertices.VertexCount(), rstd::usize(3));
    EXPECT_EQ(vertices.DataSize(), rstd::usize(12));
    EXPECT_FLOAT_EQ(vertices.Data()[3], 0.0f);
    EXPECT_FLOAT_EQ(vertices.Data()[7], 0.0f);
    EXPECT_FLOAT_EQ(vertices.Data()[11], 0.0f);

    generation  = vertices.DataGeneration();
    auto shrunk = vertices.RewriteVertices([&](owe::SceneVertexWriter& writer) {
        auto vertex = writer.AppendZeroedVertex();
        ASSERT_TRUE(vertex.is_some());
        (*vertex)[rstd::usize()] = 9.0f;
    });
    EXPECT_FALSE(shrunk.overflowed);
    EXPECT_EQ(shrunk.vertex_count, rstd::usize(1));
    EXPECT_EQ(vertices.DataGeneration(), generation + rstd::u64(1));
    EXPECT_EQ(vertices.VertexCount(), rstd::usize(1));
    EXPECT_FLOAT_EQ(vertices.Data()[1], 0.0f);
    EXPECT_FLOAT_EQ(vertices.Data()[2], 0.0f);
    EXPECT_FLOAT_EQ(vertices.Data()[3], 0.0f);

    generation = vertices.DataGeneration();
    auto empty = vertices.RewriteVertices([](owe::SceneVertexWriter&) {
    });
    EXPECT_FALSE(empty.overflowed);
    EXPECT_EQ(empty.vertex_count, rstd::usize());
    EXPECT_EQ(vertices.DataGeneration(), generation + rstd::u64(1));
    EXPECT_EQ(vertices.VertexCount(), rstd::usize());
    EXPECT_EQ(vertices.DataSizeOf(), rstd::usize());
}

TEST(SceneVertexArray, RewriteStopsAtCapacityAndCommitsPrefix) {
    rstd::initializer_list<owe::SceneVertexArray::SceneVertexAttribute> attrs {
        { .name = "a_Position"_Str, .type = owe::VertexType::FLOAT3 },
    };
    owe::SceneVertexArray vertices(attrs, rstd::usize(1));
    auto                  generation = vertices.DataGeneration();

    auto result = vertices.RewriteVertices([](owe::SceneVertexWriter& writer) {
        auto first = writer.AppendZeroedVertex();
        ASSERT_TRUE(first.is_some());
        (*first)[rstd::usize()] = 4.0f;
        EXPECT_TRUE(writer.AppendZeroedVertex().is_none());
        EXPECT_TRUE(writer.Overflowed());
    });

    EXPECT_TRUE(result.overflowed);
    EXPECT_EQ(result.vertex_count, rstd::usize(1));
    EXPECT_EQ(result.capacity, rstd::usize(1));
    EXPECT_EQ(vertices.DataGeneration(), generation + rstd::u64(1));
    EXPECT_EQ(vertices.VertexCount(), rstd::usize(1));
    EXPECT_FLOAT_EQ(vertices.Data()[0], 4.0f);
}

TEST(SceneVertexArray, RewriteRejectsZeroStride) {
    rstd::initializer_list<owe::SceneVertexArray::SceneVertexAttribute> attrs;
    owe::SceneVertexArray vertices(attrs, rstd::usize(1));
    auto                  generation = vertices.DataGeneration();

    auto result = vertices.RewriteVertices([](owe::SceneVertexWriter& writer) {
        EXPECT_EQ(writer.Stride(), rstd::usize());
        EXPECT_EQ(writer.Capacity(), rstd::usize());
        EXPECT_TRUE(writer.AppendZeroedVertex().is_none());
    });

    EXPECT_TRUE(result.overflowed);
    EXPECT_EQ(result.vertex_count, rstd::usize());
    EXPECT_EQ(result.capacity, rstd::usize());
    EXPECT_EQ(vertices.DataGeneration(), generation + rstd::u64(1));
    EXPECT_EQ(vertices.VertexCount(), rstd::usize());
}

TEST(SceneVertexArray, AddVertexAppendsAndMoveKeepsOwnedState) {
    rstd::initializer_list<owe::SceneVertexArray::SceneVertexAttribute> attrs {
        { .name = "a_Position"_Str, .type = owe::VertexType::FLOAT3 },
        { .name = "a_TexCoord"_Str, .type = owe::VertexType::FLOAT2 },
    };
    owe::SceneVertexArray vertices(attrs, rstd::usize(2));
    vertices.SetOption("dynamic"_str, true);

    std::array<float, 5> a { 1.0f, 2.0f, 3.0f, 0.25f, 0.5f };
    std::array<float, 5> b { 4.0f, 5.0f, 6.0f, 0.75f, 1.0f };
    ASSERT_TRUE(vertices.AddVertex(a.data()));
    ASSERT_TRUE(vertices.AddVertex(b.data()));

    owe::SceneVertexArray moved(std::move(vertices));
    EXPECT_TRUE(moved.GetOption("dynamic"_str));
    ASSERT_EQ(moved.VertexCount(), rstd::usize(2));

    const auto pos_offset =
        (moved.AttributeOffset("a_Position"_str).unwrap() / rstd::usize(sizeof(float)))
            .to_primitive();
    const auto uv_offset =
        (moved.AttributeOffset("a_TexCoord"_str).unwrap() / rstd::usize(sizeof(float)))
            .to_primitive();
    EXPECT_FLOAT_EQ(moved.Data()[pos_offset], 1.0f);
    EXPECT_FLOAT_EQ(moved.Data()[pos_offset + moved.OneSize().to_primitive()], 4.0f);
    EXPECT_FLOAT_EQ(moved.Data()[uv_offset], 0.25f);
    EXPECT_FLOAT_EQ(moved.Data()[uv_offset + moved.OneSize().to_primitive()], 0.75f);

    owe::SceneVertexArray assigned(attrs, rstd::usize(1));
    assigned = std::move(moved);
    EXPECT_TRUE(assigned.GetOption("dynamic"_str));
    ASSERT_EQ(assigned.VertexCount(), rstd::usize(2));
    EXPECT_FLOAT_EQ(assigned.Data()[pos_offset + assigned.OneSize().to_primitive() + 1], 5.0f);
}

TEST(SceneNodeFieldAnimation, AlphaAnimationTicksThroughScene) {
    owe::Scene scene;
    auto       node = owe::SceneRef<owe::SceneNode>::make();
    node->SetBaseColor({ 1.0f, 1.0f, 1.0f }, 0.3f);

    auto curve = Arc<owe::SceneAnimationCurve>::make();
    curve.get_mut().unwrap()->c0.push({ .frame = i32(), .value = 0.0f });
    curve.get_mut().unwrap()->c0.push({ .frame = i32(60), .value = 0.5f });
    curve.get_mut().unwrap()->c0.push({ .frame = i32(100), .value = 0.0f });
    auto clip     = Arc<owe::SceneAnimationClip>::make(owe::SceneAnimationClipSpec {
        .mode = String::make("single"_str),
        .fps  = 30.0f,
        .end  = i32(180),
    });
    auto playback = owe::SceneRef<owe::SceneAnimationPlayback>::make(rstd::move(clip));
    node->SetAlphaAnimation({ .curve = rstd::move(curve), .playback = rstd::move(playback) });
    scene.RootMut()->AppendChild(node.clone());

    scene.TickNodeFieldAnimations();
    EXPECT_TRUE(node->IsAlphaOverridden());
    EXPECT_FLOAT_EQ(node->EffectiveAlpha(), 0.0f);

    scene.Runtime().Advance(rstd::f64(2.0));
    scene.TickNodeFieldAnimations();
    EXPECT_FLOAT_EQ(node->EffectiveAlpha(), 0.5f);

    scene.Runtime().Advance(rstd::f64(6.8));
    scene.TickNodeFieldAnimations();
    EXPECT_FLOAT_EQ(node->EffectiveAlpha(), 0.0f);
}

TEST(SceneNodeFieldAnimation, WrapLoopReturnsSmoothlyToFirstKey) {
    owe::SceneAnimationCurve curve;
    curve.c0.push({ .frame = i32(), .value = 0.0f });
    curve.c0.push({ .frame = i32(2), .value = 10.0f });

    EXPECT_FLOAT_EQ(curve.EvaluateScalar(0.0f, { .current = 0.0f, .end = i32(4), .wraps = true }),
                    0.0f);
    EXPECT_FLOAT_EQ(curve.EvaluateScalar(0.0f, { .current = 2.0f, .end = i32(4), .wraps = true }),
                    10.0f);
    EXPECT_FLOAT_EQ(curve.EvaluateScalar(0.0f, { .current = 3.0f, .end = i32(4), .wraps = true }),
                    5.0f);
    EXPECT_FLOAT_EQ(curve.EvaluateScalar(0.0f, { .current = 4.0f, .end = i32(4), .wraps = true }),
                    0.0f);
}

TEST(SceneNodeFieldAnimation, TangentXScalesWithHalfSegmentDuration) {
    owe::SceneAnimationCurve curve;
    curve.c0.push({
        .frame         = i32(),
        .value         = 0.0f,
        .front_enabled = true,
        .front_x       = 1.0f,
        .front_y       = 10.0f,
    });
    curve.c0.push({ .frame = i32(100), .value = 0.0f });

    EXPECT_NEAR(
        curve.EvaluateScalar(0.0f, { .current = 50.0f, .end = i32(100) }), 4.438677f, 0.0001f);
}

TEST(SceneNodeFieldAnimation, StepKeyHoldsPreviousValueUntilItsFrame) {
    owe::SceneAnimationCurve curve;
    curve.c0.push({ .frame = i32(), .value = 2.0f });
    curve.c0.push({ .frame = i32(10), .value = 8.0f, .step = true });

    EXPECT_FLOAT_EQ(curve.EvaluateScalar(0.0f, { .current = 9.0f, .end = i32(10) }), 2.0f);
    EXPECT_FLOAT_EQ(curve.EvaluateScalar(0.0f, { .current = 10.0f, .end = i32(10) }), 8.0f);
}

TEST(SceneNodeFieldAnimation, MirrorTakesPrecedenceOverWrapLoop) {
    owe::SceneAnimationCurve curve;
    curve.c0.push({ .frame = i32(), .value = 0.0f });
    curve.c0.push({ .frame = i32(2), .value = 10.0f });

    EXPECT_FLOAT_EQ(curve.EvaluateScalar(0.0f, { .current = 2.0f, .end = i32(2) }), 10.0f);
    EXPECT_FLOAT_EQ(curve.EvaluateScalar(0.0f, { .current = 1.0f, .end = i32(2) }), 5.0f);
    EXPECT_FLOAT_EQ(curve.EvaluateScalar(0.0f, { .current = 0.0f, .end = i32(2) }), 0.0f);
}

TEST(SceneMeshDirtyEvents, RoutesDataAndLayoutDirtyByOwner) {
    owe::Scene scene;
    scene.RootMut()->ID() = rstd::i32(1);

    auto static_node  = owe::SceneRef<owe::SceneNode>::make();
    static_node->ID() = rstd::i32(2);
    auto static_mesh  = MakeSingleSubmesh("static");
    static_node->AddMesh(static_mesh.clone());
    scene.RootMut()->AppendChild(static_node.clone());

    auto dynamic_node  = owe::SceneRef<owe::SceneNode>::make();
    dynamic_node->ID() = rstd::i32(3);
    auto dynamic_mesh  = owe::SceneRef<owe::SceneMesh>::make(true);
    dynamic_mesh->Submeshes().push(owe::SceneMesh::Submesh {});
    dynamic_mesh->AddMaterial(owe::SceneMaterial {});
    dynamic_node->AddMesh(dynamic_mesh.clone());
    scene.RootMut()->AppendChild(dynamic_node.clone());

    scene.RebuildResourceIndex();
    auto static_id = scene.ResourceIndex().meshId(*static_mesh);
    ASSERT_TRUE(static_id.is_some());

    static_mesh->SetDirty();
    dynamic_mesh->SetDirty();
    auto events = scene.ConsumePreparedMeshDirtyEvents();
    ASSERT_EQ(events.len(), usize(1));
    EXPECT_EQ(events[usize()].mesh.index, static_id->index);
    EXPECT_EQ(events[usize()].flags, owe::SceneMeshDirtyData);
    EXPECT_EQ(static_mesh->DirtyFlags(), owe::SceneMeshDirtyNone);
    EXPECT_EQ(dynamic_mesh->DirtyFlags(), owe::SceneMeshDirtyData);

    dynamic_mesh->SetLayoutDirty();
    events = scene.ConsumePreparedMeshDirtyEvents();
    ASSERT_EQ(events.len(), usize(1));
    EXPECT_EQ(events[usize()].flags, owe::SceneMeshDirtyLayout);
    EXPECT_EQ(dynamic_mesh->DirtyFlags(), owe::SceneMeshDirtyNone);
}

TEST(SceneMaterialPipeline, PublishesOwnedStateAndRoutesEveryPipelineField) {
    owe::SceneMaterial material;
    auto               original  = material.PipelineSnapshot();
    auto               pipeline  = material.Pipeline();
    pipeline.alpha_write         = Some(false);
    pipeline.depth_clamp         = true;
    pipeline.depth_bias          = true;
    pipeline.depth_bias_constant = 1.0f;
    pipeline.depth_bias_clamp    = 2.0f;
    pipeline.depth_bias_slope    = -4.0f;
    ASSERT_TRUE(material.SetPipeline(pipeline));
    EXPECT_EQ(material.PipelineRevision(), original.revision + u64(1));
    EXPECT_EQ(material.ConsumeDirtyFlags(), owe::SceneMaterialDirtyPipeline);
    EXPECT_FALSE(material.SetPipeline(pipeline));
    EXPECT_EQ(material.DirtyFlags(), owe::SceneMaterialDirtyNone);
    EXPECT_TRUE(original.value.alpha_write.is_none());
    EXPECT_FALSE(original.value.depth_bias);
    auto clone = material;
    clone.ConsumeDirtyFlags();
    ASSERT_TRUE(clone.SetDepthTest(true));
    EXPECT_FALSE(material.Pipeline().depth_test);
    EXPECT_TRUE(clone.Pipeline().depth_test);
    auto revision = clone.PipelineRevision();
    material.ConsumeDirtyFlags();
    clone = material;
    EXPECT_EQ(clone.PipelineRevision(), revision + u64(1));
    EXPECT_EQ(clone.DirtyFlags(), owe::SceneMaterialDirtyPipeline | owe::SceneMaterialDirtyGraph);
    EXPECT_FALSE(clone.Pipeline().depth_test);
}

TEST(SceneMaterialPipeline, MoveAssignmentInvalidatesExistingPipelineRevision) {
    owe::SceneMaterial source;
    source.SetCullMode(owe::CullMode::Back);
    source.ConsumeDirtyFlags();
    owe::SceneMaterial target;
    target.SetDepthTest(true);
    target.SetDepthWrite(true);
    auto revision = target.PipelineRevision();
    target        = rstd::move(source);
    EXPECT_EQ(target.PipelineRevision(), revision + u64(1));
    EXPECT_EQ(target.Pipeline().cull_mode, owe::CullMode::Back);
    EXPECT_FALSE(target.Pipeline().depth_test);
    EXPECT_EQ(target.DirtyFlags(), owe::SceneMaterialDirtyPipeline | owe::SceneMaterialDirtyGraph);
}

TEST(SceneMaterialPipeline, DepthStateTransitionsInvalidateGraph) {
    owe::SceneMaterial material;
    ASSERT_TRUE(material.SetDepthTest(true));
    EXPECT_EQ(material.ConsumeDirtyFlags(),
              owe::SceneMaterialDirtyPipeline | owe::SceneMaterialDirtyGraph);
    ASSERT_TRUE(material.SetDepthWrite(true));
    EXPECT_EQ(material.ConsumeDirtyFlags(),
              owe::SceneMaterialDirtyPipeline | owe::SceneMaterialDirtyGraph);
    ASSERT_TRUE(material.SetBlendMode(owe::BlendMode::Additive));
    EXPECT_EQ(material.ConsumeDirtyFlags(),
              owe::SceneMaterialDirtyPipeline | owe::SceneMaterialDirtyGraph);
    ASSERT_TRUE(material.SetDepthTest(false));
    EXPECT_EQ(material.ConsumeDirtyFlags(),
              owe::SceneMaterialDirtyPipeline | owe::SceneMaterialDirtyGraph);
    ASSERT_TRUE(material.SetDepthWrite(false));
    EXPECT_EQ(material.ConsumeDirtyFlags(),
              owe::SceneMaterialDirtyPipeline | owe::SceneMaterialDirtyGraph);
    EXPECT_FALSE(material.SetDepthWrite(false));
    EXPECT_EQ(material.DirtyFlags(), owe::SceneMaterialDirtyNone);
}

TEST(SceneMaterialPipeline, AssignmentDoesNotAcknowledgePendingChanges) {
    owe::SceneMaterial source;
    source.SetDepthTest(true);
    source.ConsumeDirtyFlags();
    owe::SceneMaterial target;
    target.SetDepthTest(true);
    target.SetResourceDirty();
    auto revision = target.PipelineRevision();
    target        = source;
    EXPECT_EQ(target.PipelineRevision(), revision);
    EXPECT_EQ(target.DirtyFlags(),
              owe::SceneMaterialDirtyPipeline | owe::SceneMaterialDirtyResources |
                  owe::SceneMaterialDirtyGraph);
}

TEST(SceneMaterialDirtyEvents, RoutesMaterialDirtyByOwner) {
    owe::Scene scene;
    scene.RootMut()->ID() = rstd::i32(1);

    auto node  = owe::SceneRef<owe::SceneNode>::make();
    node->ID() = rstd::i32(2);
    auto mesh  = MakeSingleSubmesh("material");
    node->AddMesh(mesh.clone());
    scene.RootMut()->AppendChild(node.clone());

    scene.RebuildResourceIndex();
    auto* material = mesh->MaterialSlots()[usize()].as_ptr().as_raw_ptr();
    ASSERT_NE(material, nullptr);
    auto material_id = scene.ResourceIndex().materialId(*material);
    ASSERT_TRUE(material_id.is_some());

    EXPECT_TRUE(material->SetBlendMode(owe::BlendMode::Normal));
    EXPECT_FALSE(material->SetBlendMode(owe::BlendMode::Normal));
    auto events = scene.ConsumePreparedMaterialDirtyEvents();
    ASSERT_EQ(events.len(), usize(1));
    EXPECT_EQ(events[usize()].material.index, material_id->index);
    EXPECT_EQ(events[usize()].flags, owe::SceneMaterialDirtyPipeline);
    EXPECT_EQ(material->DirtyFlags(), owe::SceneMaterialDirtyNone);

    material->SetResourceDirty();
    material->SetCullMode(owe::CullMode::Back);
    events = scene.ConsumePreparedMaterialDirtyEvents();
    ASSERT_EQ(events.len(), usize(1));
    EXPECT_EQ(events[usize()].flags,
              owe::SceneMaterialDirtyResources | owe::SceneMaterialDirtyPipeline);
    EXPECT_EQ(material->DirtyFlags(), owe::SceneMaterialDirtyNone);

    material->SetResourceDirty();
    material->SetGraphDirty();
    events = scene.ConsumePreparedMaterialDirtyEvents();
    ASSERT_EQ(events.len(), usize(1));
    EXPECT_EQ(events[usize()].flags, owe::SceneMaterialDirtyGraph);
    EXPECT_EQ(material->DirtyFlags(), owe::SceneMaterialDirtyNone);

    material->SetTextureBindingsDirty();
    events = scene.ConsumePreparedMaterialDirtyEvents();
    ASSERT_EQ(events.len(), usize(1));
    EXPECT_EQ(events[usize()].flags, owe::SceneMaterialDirtyTextureBindings);
    EXPECT_EQ(material->DirtyFlags(), owe::SceneMaterialDirtyNone);
}

TEST(SceneImageEffect, RetainsNodeAddressesAcrossGrowth) {
    owe::SceneImageEffect effect;
    effect.AddNode({ .sceneNode = owe::SceneRef<owe::SceneNode>::make() });
    auto* first = effect.Nodes()[usize()].get();
    for (int i = 0; i < 128; ++i)
        effect.AddNode({ .sceneNode = owe::SceneRef<owe::SceneNode>::make() });
    EXPECT_EQ(first, effect.Nodes()[usize()].get());
    EXPECT_EQ(effect.Nodes().len(), usize(129));
}

TEST(SceneTextures, LogicalReferencesSurviveSnapshotsAndDefinitionChanges) {
    owe::Scene scene;
    scene.RegisterTexture("asset"_Str, { .url = "source"_Str });
    scene.RegisterRenderTarget("target"_Str, { .width = i32(16), .height = i32(8) });
    auto        first  = owe::ExtractRenderSceneSnapshot(scene);
    auto        second = owe::ExtractRenderSceneSnapshot(scene);
    const auto& a      = first.TextureDescs()[usize()].desc.resource;
    const auto& b      = second.TextureDescs()[usize()].desc.resource;
    EXPECT_EQ(a.id(), b.id());
    EXPECT_EQ(a.revision(), b.revision());
    EXPECT_FALSE(a.definition().source);
    auto id = scene.ResourceIndex().textureId("asset"_str).unwrap();
    EXPECT_EQ(scene.TextureResource(id)->id(), a.id());
    auto target_id = first.renderTargetDescId("target"_str).unwrap();
    auto old       = first.renderTargetDesc(target_id)->desc.resource.clone();
    scene.RenderTargetMut("target"_str).unwrap()->width = i32(32);
    auto third                                          = owe::ExtractRenderSceneSnapshot(scene);
    auto updated = third.renderTargetDesc(third.renderTargetDescId("target"_str).unwrap())
                       ->desc.resource.clone();
    EXPECT_EQ(old.id(), updated.id());
    EXPECT_EQ(updated.revision(), old.revision() + u64(1));
    EXPECT_EQ(old.definition().definition->width, i32(16));
    EXPECT_EQ(updated.definition().definition->width, i32(32));
    scene.RegisterTexture("asset"_Str, { .url = "replacement"_Str });
    auto fourth = owe::ExtractRenderSceneSnapshot(scene);
    EXPECT_EQ(fourth.TextureDescs()[usize()].desc.resource.id(), a.id());
    EXPECT_EQ(fourth.TextureDescs()[usize()].content_revision, u64(2));
    EXPECT_TRUE(scene.RemoveTexture("asset"_str));
    scene.RegisterTexture("asset"_Str, { .url = "source"_Str });
    auto recreated = owe::ExtractRenderSceneSnapshot(scene);
    EXPECT_NE(recreated.TextureDescs()[usize()].desc.resource.id(), a.id());
    EXPECT_GT(recreated.TextureDescs()[usize()].content_revision,
              fourth.TextureDescs()[usize()].content_revision);
    EXPECT_FALSE(scene.TextureResource(id));
    owe::Scene other;
    other.RegisterTexture("asset"_Str, { .url = "source"_Str });
    auto independent = owe::ExtractRenderSceneSnapshot(other);
    EXPECT_NE(independent.TextureDescs()[usize()].desc.resource.id(), a.id());
}

TEST(SceneTextures, CapturedImageSourcesReuseParsedContentAndPreserveOldRuntimeImage) {
    owe::Scene scene;
    scene.SetImageParser(Arc<dyn<owe::IImageParser>>::make(FakeImageParser { true }));
    scene.RegisterTexture("asset"_Str, { .url = "asset"_Str });
    auto before = scene.CaptureImageSource();
    auto parsed = before->Parse("asset"_str).unwrap();
    auto next   = scene.CaptureImageSource();
    EXPECT_TRUE(Arc<owe::Image>::ptr_eq(parsed, next->Parse("asset"_str).unwrap()));
    auto description = next->Describe("asset"_str).unwrap();
    EXPECT_EQ(description.header.width, 32);
    ASSERT_EQ(description.slots.len(), usize(1));
    EXPECT_EQ(description.slots[usize()].width, 32);
    EXPECT_EQ(description.slots[usize()].height, 16);
    auto image                             = Arc<owe::Image>::make();
    image.get_mut().unwrap()->header.width = 128;
    scene.RegisterRuntimeImage("asset"_Str, image.clone());
    auto replaced = scene.CaptureImageSource();
    EXPECT_TRUE(Arc<owe::Image>::ptr_eq(image, replaced->Parse("asset"_str).unwrap()));
    EXPECT_EQ(replaced->Describe("asset"_str).unwrap().header.width, 128);
    EXPECT_EQ(before->Describe("asset"_str).unwrap().header.width, 32);
    EXPECT_TRUE(Arc<owe::Image>::ptr_eq(parsed, before->Parse("asset"_str).unwrap()));
}
