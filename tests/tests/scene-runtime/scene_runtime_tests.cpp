#include <rstd/test/gtest.hpp>

#include <cmath>

import eigen;
import rstd;
import rstd.cppstd;
import owe.user_property;
import wavsen.audio;
import wescene.fs;
import wescene.json;
import wescene.pkg.parse;
import wescene.resource;
import wescene.scene;
import wescene.scene_user_property;
import wescene.script;
import wescene.text;
import wescene.utils;
import wescene.vulkan_render;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cppstd::to_string;
using rstd::sync::Arc;

namespace scene_test
{

class UniformSink {
public:
    explicit UniformSink(owe::UniformOutputId output): m_output(output) {}

    bool Wants(owe::UniformOutputId output) const { return output == m_output; }

    auto Write(owe::UniformOutputId output, owe::UniformValueView value)
        -> rstd::Result<rstd::empty, owe::UniformError> {
        if (! Wants(output)) {
            return rstd::Err(owe::UniformError {
                .message = rstd::string::String::make("unexpected uniform output"_str),
            });
        }
        m_value   = owe::UniformValue(value);
        m_written = true;
        return rstd::Ok(rstd::empty {});
    }

    const owe::UniformValue& Value() const { return m_value; }
    bool                     Written() const { return m_written; }

private:
    owe::UniformOutputId m_output;
    owe::UniformValue    m_value;
    bool                 m_written { false };
};

class EmptyResources {
public:
    auto Texture(rstd::usize) const -> rstd::Option<owe::UniformTextureView> {
        return rstd::None();
    }
    auto Viewport() const -> rstd::array<float, 2> { return { 1920.0f, 1080.0f }; }
    auto TexelSize() const -> rstd::array<float, 2> { return { 1.0f / 1920.0f, 1.0f / 1080.0f }; }
};

class StaticTextureResources {
public:
    auto Texture(rstd::usize index) const -> rstd::Option<owe::UniformTextureView> {
        if (index != rstd::usize()) return rstd::None();
        return rstd::Some(owe::UniformTextureView {
            .has_extent    = true,
            .source_extent = { 512.0f, 512.0f },
            .sample_extent = { 512.0f, 512.0f },
        });
    }
    auto Viewport() const -> rstd::array<float, 2> { return { 1920.0f, 1080.0f }; }
    auto TexelSize() const -> rstd::array<float, 2> { return { 1.0f / 1920.0f, 1.0f / 1080.0f }; }
};

class ShapeSink {
public:
    auto Bind(owe::UniformOutputId, ref<str> name, owe::UniformValueShape shape)
        -> rstd::Result<bool, owe::UniformError> {
        if (name == "g_ModelMatrix"_str) {
            model_shape = shape;
            found_model = true;
        } else if (name == "g_AudioSpectrum16Left"_str) {
            spectrum_shape = shape;
            found_spectrum = true;
        } else if (name == "g_LightsPosition"_str) {
            light_position_shape = shape;
            found_light_position = true;
        } else if (name == "g_TextureReductionScale"_str) {
            texture_reduction_shape = shape;
            found_texture_reduction = true;
        }
        return rstd::Ok(true);
    }

    owe::UniformValueShape model_shape;
    owe::UniformValueShape spectrum_shape;
    owe::UniformValueShape light_position_shape;
    owe::UniformValueShape texture_reduction_shape;
    bool                   found_model { false };
    bool                   found_spectrum { false };
    bool                   found_light_position { false };
    bool                   found_texture_reduction { false };
};

class UpdateContext {
public:
    template<typename Resources>
    UpdateContext(const owe::SceneFrame& frame, const Resources& resources,
                  owe::SceneRenderViewKind view = owe::SceneRenderViewKind::Primary)
        : m_frame(rstd::ref<owe::SceneFrame>::from_raw_parts(rstd::addressof(frame))),
          m_resources(rstd::dyn<owe::UniformResourceView>::from_ref(resources)),
          m_view(view) {}

    auto Frame() const -> rstd::ref<owe::SceneFrame> { return m_frame; }
    auto Resources() const -> rstd::ref<rstd::dyn<owe::UniformResourceView>> { return m_resources; }
    auto RenderView() const -> owe::SceneRenderViewKind { return m_view; }

private:
    rstd::ref<owe::SceneFrame>                     m_frame;
    rstd::ref<rstd::dyn<owe::UniformResourceView>> m_resources;
    owe::SceneRenderViewKind                       m_view;
};

template<typename Source, typename Output>
auto Capture(const owe::SceneFrame& frame, const Source& source, Output output,
             owe::SceneRenderViewKind view = owe::SceneRenderViewKind::Primary)
    -> owe::UniformValue {
    EmptyResources resources;
    UpdateContext  context_impl(frame, resources, view);
    UniformSink    sink_impl(owe::ToUniformOutput(output));
    auto           context = rstd::dyn<owe::UniformUpdateContext>::from_ref(context_impl);
    auto           sink    = rstd::dyn<owe::UniformValueSink>::from_ref(sink_impl);
    auto           result  = source.Evaluate(context.as_ref(), sink.as_mut_ref());
    EXPECT_TRUE(result.is_ok());
    EXPECT_TRUE(sink_impl.Written());
    return sink_impl.Value();
}

} // namespace scene_test

TEST(TransformUniformSource, DescribesModelAsMat4) {
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(1.0, 1.0, -1.0, 1.0));
    auto resolver   = owe::SceneRef<owe::UniformCameraResolver>::make(rstd::move(camera));
    auto scene_node = owe::SceneRef<owe::SceneNode>::make();
    auto node =
        owe::SceneRef<owe::UniformNodeState>::make(rstd::move(scene_node), rstd::move(resolver));
    owe::TransformUniformSource source(rstd::move(state), rstd::move(node));
    scene_test::ShapeSink       sink_impl;
    auto                        sink = rstd::dyn<owe::UniformBindingSink>::from_ref(sink_impl);

    auto result = source.Describe(sink.as_mut_ref());

    ASSERT_TRUE(result.is_ok());
    ASSERT_TRUE(sink_impl.found_model);
    EXPECT_EQ(sink_impl.model_shape.kind, owe::UniformValueKind::Matrix);
    EXPECT_EQ(sink_impl.model_shape.rows, rstd::u32(4));
    EXPECT_EQ(sink_impl.model_shape.columns, rstd::u32(4));
}

TEST(TransformUniformSource, AppliesGeometryTransformAfterNodeTransform) {
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(1.0, 1.0, -1.0, 1.0));
    auto resolver = owe::SceneRef<owe::UniformCameraResolver>::make(rstd::move(camera));
    auto node     = owe::SceneRef<owe::SceneNode>::make();
    node->SetTranslate({ 100.0f, 200.0f, 0.0f });
    node->SetScale({ 2.0f, 3.0f, 1.0f });
    auto mesh = owe::SceneRef<owe::SceneMesh>::make();
    mesh->SetGeometryTransform(
        Eigen::Affine3d(Eigen::Translation3d(Eigen::Vector3d(10.0, -20.0, 0.0))).matrix());
    node->AddMesh(mesh.clone());
    auto node_state =
        owe::SceneRef<owe::UniformNodeState>::make(node.clone(), rstd::move(resolver));
    owe::TransformUniformSource source(state.clone(), rstd::move(node_state));

    auto model =
        scene_test::Capture(owe::SceneFrame {}, source, owe::TransformUniformOutput::Model);

    ASSERT_GT(model.size().to_primitive(), 13u);
    EXPECT_NEAR(model[usize(12)], 120.0f, 1e-5f);
    EXPECT_NEAR(model[usize(13)], 140.0f, 1e-5f);
}

TEST(TransformUniformSource, ViewOutputsDoNotUpdateTheDrawNode) {
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(1.5, 1.0, 1000.0, 60.0));
    auto resolver = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    auto node     = owe::SceneRef<owe::SceneNode>::make();
    auto config   = owe::SceneRef<owe::UniformNodeState>::make(node.clone(), rstd::move(resolver));
    owe::TransformUniformSource source(rstd::move(state), rstd::move(config));

    node->UpdateTrans();
    const auto revision = node->NodeState().WorldRevision();
    node->SetTranslate({ 10.0f, 20.0f, 30.0f });
    using Output     = owe::TransformUniformOutput;
    const auto right = scene_test::Capture(owe::SceneFrame {}, source, Output::ViewRight);
    const auto vp    = scene_test::Capture(owe::SceneFrame {}, source, Output::ViewProjection);
    EXPECT_EQ(right.size(), usize(3));
    EXPECT_EQ(vp.size(), usize(16));
    EXPECT_EQ(node->NodeState().WorldRevision(), revision);

    const auto model = scene_test::Capture(owe::SceneFrame {}, source, Output::Model);
    EXPECT_NE(node->NodeState().WorldRevision(), revision);
    ASSERT_EQ(model.size(), usize(16));
    EXPECT_FLOAT_EQ(model[usize(12)], 10.0f);
}

TEST(TransformUniformSource, ReversesClipDepthWithoutChangingCameraOrModel) {
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(1.5, 1.0, 1000.0, 60.0));
    auto resolver = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    auto node     = owe::SceneRef<owe::SceneNode>::make();
    node->SetTranslate({ 12.0f, 20.0f, -40.0f });
    auto config = owe::SceneRef<owe::UniformNodeState>::make(node.clone(), resolver.clone());
    owe::TransformUniformSource source(state.clone(), config.clone());
    auto                        forward = scene_test::Capture(
        owe::SceneFrame {}, source, owe::TransformUniformOutput::ModelViewProjection);
    config->reverse_depth = true;
    auto reversed         = scene_test::Capture(
        owe::SceneFrame {}, source, owe::TransformUniformOutput::ModelViewProjection);
    auto inverse = scene_test::Capture(
        owe::SceneFrame {}, source, owe::TransformUniformOutput::ModelViewProjectionInverse);
    const Eigen::Map<const Eigen::Matrix4f> a(forward.data());
    const Eigen::Map<const Eigen::Matrix4f> b(reversed.data());
    const Eigen::Map<const Eigen::Matrix4f> inv(inverse.data());
    EXPECT_TRUE(b.row(0).isApprox(a.row(0)));
    EXPECT_TRUE(b.row(1).isApprox(a.row(1)));
    EXPECT_TRUE(b.row(2).isApprox(a.row(3) - a.row(2)));
    EXPECT_TRUE(b.row(3).isApprox(a.row(3)));
    EXPECT_TRUE((b * inv).isApprox(Eigen::Matrix4f::Identity(), 1e-4f));
}

TEST(TransformUniformSource, NormalModelMatrixDoesNotScaleTangentSpace) {
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(1.0, 1.0, -1.0, 1.0));
    auto resolver = owe::SceneRef<owe::UniformCameraResolver>::make(rstd::move(camera));
    auto node     = owe::SceneRef<owe::SceneNode>::make();
    node->SetScale({ 0.00636f, 0.00636f, 0.00636f });
    auto node_state =
        owe::SceneRef<owe::UniformNodeState>::make(node.clone(), rstd::move(resolver));
    owe::TransformUniformSource source(state.clone(), rstd::move(node_state));

    auto normal_model =
        scene_test::Capture(owe::SceneFrame {}, source, owe::TransformUniformOutput::NormalModel);

    ASSERT_EQ(normal_model.size(), usize(9));
    EXPECT_NEAR(normal_model[usize()], 1.0f, 1e-5f);
    EXPECT_NEAR(normal_model[usize(4)], 1.0f, 1e-5f);
    EXPECT_NEAR(normal_model[usize(8)], 1.0f, 1e-5f);
}

TEST(TransformUniformSource, UsesResolvedPerspectiveCameraEyePosition) {
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(16.0 / 9.0, 0.1, 10000.0, 60.0));
    camera->SetLookAt(
        Eigen::Vector3d { -0.25, 0.5, 3.25 }, Eigen::Vector3d::Zero(), Eigen::Vector3d::UnitY());
    auto resolver   = owe::SceneRef<owe::UniformCameraResolver>::make(rstd::move(camera));
    auto scene_node = owe::SceneRef<owe::SceneNode>::make();
    auto node =
        owe::SceneRef<owe::UniformNodeState>::make(rstd::move(scene_node), rstd::move(resolver));
    owe::TransformUniformSource source(rstd::move(state), rstd::move(node));

    auto eye =
        scene_test::Capture(owe::SceneFrame {}, source, owe::TransformUniformOutput::EyePosition);

    ASSERT_EQ(eye.size(), usize(3));
    EXPECT_FLOAT_EQ(eye[usize()], -0.25f);
    EXPECT_FLOAT_EQ(eye[usize(1)], 0.5f);
    EXPECT_FLOAT_EQ(eye[usize(2)], 3.25f);
}

TEST(TransformUniformSource, UsesConfiguredEyePositionBeforePerspectiveCamera) {
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(16.0 / 9.0, 0.1, 10000.0, 60.0));
    camera->SetLookAt(
        Eigen::Vector3d { 1.0, 2.0, 3.0 }, Eigen::Vector3d::Zero(), Eigen::Vector3d::UnitY());
    auto resolver   = owe::SceneRef<owe::UniformCameraResolver>::make(rstd::move(camera));
    auto scene_node = owe::SceneRef<owe::SceneNode>::make();
    auto node =
        owe::SceneRef<owe::UniformNodeState>::make(rstd::move(scene_node), rstd::move(resolver));
    node->eye_position_override = Some(array<float, 3> { 4.0f, 5.0f, 6.0f });
    owe::TransformUniformSource source(rstd::move(state), rstd::move(node));

    auto eye =
        scene_test::Capture(owe::SceneFrame {}, source, owe::TransformUniformOutput::EyePosition);

    ASSERT_EQ(eye.size(), usize(3));
    EXPECT_FLOAT_EQ(eye[usize()], 4.0f);
    EXPECT_FLOAT_EQ(eye[usize(1)], 5.0f);
    EXPECT_FLOAT_EQ(eye[usize(2)], 6.0f);
}

TEST(TransformUniformSource, WorldSpaceSpriteOrientationFollowsCameraAndReflection) {
    using Output = owe::TransformUniformOutput;
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(1.0, 0.1, 100.0, 60.0));
    auto resolver = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    auto node     = owe::SceneRef<owe::SceneNode>::make();
    node->SetScale({ 2.0f, 3.0f, 4.0f });
    node->SetRotation({ 0.3f, 0.7f, 0.2f });
    auto config = owe::SceneRef<owe::UniformNodeState>::make(node.clone(), resolver.clone());
    config->vertices_in_world_space = true;
    owe::TransformUniformSource source(state.clone(), config.clone());
    for (const auto& eye : { Eigen::Vector3d(0.0, 0.0, 3.0), Eigen::Vector3d(3.0, 2.0, 1.0) }) {
        camera->SetLookAt(eye, Eigen::Vector3d::Zero(), Eigen::Vector3d::UnitY());
        for (auto view :
             { owe::SceneRenderViewKind::Primary, owe::SceneRenderViewKind::Reflection }) {
            const auto capture_axis = [&](Output output) -> Eigen::Vector3d {
                auto value = scene_test::Capture(owe::SceneFrame {}, source, output, view);
                return { value[usize()], value[usize(1)], value[usize(2)] };
            };
            const Eigen::Vector3d backward = camera->RenderTransforms(view).eye.normalized();
            const auto            right    = capture_axis(Output::OrientationRight);
            const auto            up       = capture_axis(Output::OrientationUp);
            EXPECT_TRUE(capture_axis(Output::OrientationForward).isApprox(backward, 1e-6));
            EXPECT_TRUE(right.cross(up).isApprox(backward, 1e-6));
            EXPECT_NEAR(right.norm(), 1.0, 1e-6);
            EXPECT_NEAR(up.norm(), 1.0, 1e-6);
            EXPECT_TRUE(capture_axis(Output::ViewForward).isApprox(-backward, 1e-6));
        }
    }
}

TEST(TransformUniformSource, LocalSpriteOrientationCancelsParentRotation) {
    using Output = owe::TransformUniformOutput;
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(1.0, 0.1, 100.0, 60.0));
    camera->SetLookAt({ 3.0, 2.0, 1.0 }, Eigen::Vector3d::Zero(), Eigen::Vector3d::UnitY());
    auto resolver = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    auto node     = owe::SceneRef<owe::SceneNode>::make();
    auto parent   = owe::SceneRef<owe::SceneNode>::make();
    parent->SetRotation({ -0.2f, 0.4f, 0.1f });
    ASSERT_TRUE(parent->AppendChild(node.clone()));
    node->SetRotation({ 0.3f, 0.7f, 0.2f });
    node->SetScale({ 0.00636f, 0.00636f, 0.00636f });
    auto config = owe::SceneRef<owe::UniformNodeState>::make(node.clone(), resolver.clone());
    owe::TransformUniformSource source(state.clone(), config.clone());
    const auto                  capture_axis = [&](Output output) -> Eigen::Vector3d {
        auto value = scene_test::Capture(owe::SceneFrame {}, source, output);
        return { value[usize()], value[usize(1)], value[usize(2)] };
    };
    const auto            right  = capture_axis(Output::OrientationRight);
    const auto            up     = capture_axis(Output::OrientationUp);
    const Eigen::Matrix3d model  = node->ModelTrans().block<3, 3>(0, 0);
    const Eigen::Vector3d normal = (model * right).cross(model * up).normalized();
    EXPECT_TRUE(normal.isApprox(-camera->GetDirection(), 1e-6));
    EXPECT_NEAR(right.norm(), 1.0, 1e-6);
    EXPECT_NEAR(up.norm(), 1.0, 1e-6);

    node->SetScale({ 0.00636f, 0.01272f, 0.01908f });
    const auto            scaled_right = capture_axis(Output::OrientationRight);
    const auto            scaled_up    = capture_axis(Output::OrientationUp);
    const Eigen::Matrix3d scaled_model = node->ModelTrans().block<3, 3>(0, 0);
    const Eigen::Vector3d scaled_normal =
        (scaled_model * scaled_right).cross(scaled_model * scaled_up).normalized();
    EXPECT_TRUE(scaled_normal.isApprox(-camera->GetDirection(), 1e-6));

    node->SetScale(Eigen::Vector3f::Zero());
    EXPECT_TRUE(capture_axis(Output::OrientationRight).allFinite());
    EXPECT_TRUE(capture_axis(Output::OrientationUp).allFinite());
}

TEST(AudioUniformSource, ExposesLogicalSpectrumValues) {
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    owe::scene_audio::Buffers buffers {};
    for (usize band {}; band < usize(16); ++band) {
        buffers.bands16.left[band] = static_cast<float>(band.to_primitive() + 1);
    }
    state->SetAudioSpectrum(buffers);
    owe::AudioUniformSource source(state.clone());

    scene_test::ShapeSink shape_sink_impl;
    auto shape_sink = rstd::dyn<owe::UniformBindingSink>::from_ref(shape_sink_impl);
    auto described  = source.Describe(shape_sink.as_mut_ref());

    ASSERT_TRUE(described.is_ok());
    ASSERT_TRUE(shape_sink_impl.found_spectrum);
    EXPECT_EQ(shape_sink_impl.spectrum_shape.kind, owe::UniformValueKind::Linear);
    EXPECT_EQ(shape_sink_impl.spectrum_shape.min_elements, rstd::u32(16));
    EXPECT_EQ(shape_sink_impl.spectrum_shape.max_elements, rstd::u32(16));

    owe::SceneFrame frame;
    auto value = scene_test::Capture(frame, source, owe::AudioUniformOutput::Spectrum16Left);
    ASSERT_EQ(value.size(), usize(16));
    EXPECT_EQ(value.View().layout.kind, owe::UniformValueKind::Linear);
    for (usize band {}; band < usize(16); ++band) {
        EXPECT_FLOAT_EQ(value[band], static_cast<float>(band.to_primitive() + 1));
    }
}

TEST(VolumetricUniformSource, FollowsCameraAndLightVisibility) {
    using O = owe::VolumetricUniformOutput;
    owe::Scene scene;
    auto       camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(16.0 / 9.0, 0.01, 10000.0, 50.0));
    camera->SetLookAt({ 0.0, 0.0, 9.0 }, Eigen::Vector3d::Zero(), Eigen::Vector3d::UnitY());
    scene.RegisterCamera("volume-camera"_Str, camera.clone());
    ASSERT_TRUE(scene.SetActiveCamera("volume-camera"_str));
    auto node = owe::SceneRef<owe::SceneNode>::make();
    node->SetTranslate({ 9.0f, 9.0f, 1.0f });
    node->SetScale({ 1.0f, 1.88825f, 1.0f });
    owe::SceneLight::Desc desc;
    desc.radius              = 50.0f;
    desc.intensity           = 20.96f;
    desc.volumetric_density  = 10.0f;
    desc.volumetric_exponent = 10.0f;
    auto light               = scene.RegisterLight(Box<owe::SceneLight>::make(desc));
    light->setNode(node.as_ptr());
    owe::VolumetricUniformSource fullscreen(
        ref<owe::Scene>::from_raw_parts(&scene), node.clone(), owe::VolumetricDrawKind::Fullscreen);
    owe::VolumetricUniformSource front(
        ref<owe::Scene>::from_raw_parts(&scene), node.clone(), owe::VolumetricDrawKind::Front);
    auto capture = [&](const auto& source, O output) {
        return scene_test::Capture(owe::SceneFrame {}, source, output);
    };
    EXPECT_FLOAT_EQ(capture(fullscreen, O::OriginDensity)[usize(3)], 10.0f);
    EXPECT_FLOAT_EQ(capture(front, O::OriginDensity)[usize(3)], 0.0f);
    auto transform = capture(fullscreen, O::LightTransform);
    EXPECT_FLOAT_EQ(transform[usize()], 50.0f);
    EXPECT_FLOAT_EQ(transform[usize(5)], 50.0f);
    EXPECT_FLOAT_EQ(transform[usize(12)], 9.0f);
    EXPECT_FLOAT_EQ(capture(fullscreen, O::Parameters)[usize()], 49.5f);
    EXPECT_FLOAT_EQ(capture(fullscreen, O::ColorExponent)[usize(3)], 10.0f);
    camera->SetLookAt({ 0.0, 0.0, 100.0 }, Eigen::Vector3d::Zero(), Eigen::Vector3d::UnitY());
    EXPECT_FLOAT_EQ(capture(fullscreen, O::OriginDensity)[usize(3)], 0.0f);
    EXPECT_FLOAT_EQ(capture(front, O::OriginDensity)[usize(3)], 10.0f);
    light->setRuntimeVisible(false);
    EXPECT_FLOAT_EQ(capture(front, O::OriginDensity)[usize(3)], 0.0f);
    light->setRuntimeVisible(true);
    node->SetVisible(false);
    EXPECT_FLOAT_EQ(capture(front, O::OriginDensity)[usize(3)], 0.0f);
}

TEST(VolumetricUniformSource, MissingLightPublishesFiniteNeutralValues) {
    owe::Scene                   scene;
    owe::VolumetricUniformSource source(ref<owe::Scene>::from_raw_parts(&scene),
                                        owe::SceneRef<owe::SceneNode>::make(),
                                        owe::VolumetricDrawKind::Fullscreen);
    auto                         parameters =
        scene_test::Capture(owe::SceneFrame {}, source, owe::VolumetricUniformOutput::Parameters);
    EXPECT_FLOAT_EQ(parameters[usize()], 1.0f);
    EXPECT_FLOAT_EQ(parameters[usize(3)], 0.0f);
    auto density = scene_test::Capture(
        owe::SceneFrame {}, source, owe::VolumetricUniformOutput::OriginDensity);
    EXPECT_FLOAT_EQ(density[usize(3)], 0.0f);
}

TEST(LightUniformSource, ExposesLogicalVec3Array) {
    owe::Scene              scene;
    owe::LightUniformSource source(ref<owe::Scene>::from_raw_parts(&scene));
    scene_test::ShapeSink   shape_sink_impl;
    auto shape_sink = rstd::dyn<owe::UniformBindingSink>::from_ref(shape_sink_impl);
    auto described  = source.Describe(shape_sink.as_mut_ref());

    ASSERT_TRUE(described.is_ok());
    ASSERT_TRUE(shape_sink_impl.found_light_position);
    EXPECT_EQ(shape_sink_impl.light_position_shape.kind, owe::UniformValueKind::Linear);
    EXPECT_EQ(shape_sink_impl.light_position_shape.min_elements, rstd::u32(12));
    EXPECT_EQ(shape_sink_impl.light_position_shape.max_elements, rstd::u32(12));

    owe::SceneFrame frame;
    auto            value = scene_test::Capture(frame, source, owe::LightUniformOutput::Position);
    ASSERT_EQ(value.size(), usize(12));
    for (usize index {}; index < value.size(); ++index) EXPECT_FLOAT_EQ(value[index], 0.0f);
}

TEST(SceneNodeFramework, PreservesDoublePrecisionCompositionAndInvalidation) {
    auto            parent = owe::SceneRef<owe::SceneNode>::make();
    auto            child  = owe::SceneRef<owe::SceneNode>::make();
    owe::SceneNode  anchor;
    Eigen::Matrix4d frame = Eigen::Matrix4d::Identity();
    frame(0, 3)           = 100000000.125;
    parent->SetLocalFrame(frame);
    parent->SetRotation({ 0.2f, -0.3f, 0.4f });
    child->SetTranslate({ 1.0f, 2.0f, 3.0f });
    child->SetScale({ 2.0f, 3.0f, 4.0f });
    ASSERT_TRUE(parent->AppendChild(child.clone()));
    ASSERT_TRUE(anchor.SetParentAnchor(child.as_ptr()));
    anchor.UpdateTrans();
    Eigen::Matrix4d expected = parent->GetLocalTrans() * child->GetLocalTrans();
    EXPECT_TRUE(child->ModelTrans().isApprox(expected, 1e-14));
    EXPECT_TRUE(anchor.ModelTrans().isApprox(expected, 1e-14));
    auto revision = child->NodeState().WorldRevision();
    anchor.UpdateTrans();
    EXPECT_EQ(child->NodeState().WorldRevision(), revision);
    parent->SetTranslate({ 4.0f, 5.0f, 6.0f });
    anchor.UpdateTrans();
    expected = parent->GetLocalTrans() * child->GetLocalTrans();
    EXPECT_TRUE(anchor.ModelTrans().isApprox(expected, 1e-14));
    EXPECT_EQ(parent->GetChildren().len(), usize(1));
    EXPECT_TRUE(child->GetChildren().is_empty());
}

TEST(SceneNodeFramework, ReparentsAndRejectsCyclesWithoutDuplicateTraversal) {
    auto first  = owe::SceneRef<owe::SceneNode>::make();
    auto second = owe::SceneRef<owe::SceneNode>::make();
    auto child  = owe::SceneRef<owe::SceneNode>::make();
    first->SetTranslate({ 10.0f, 0.0f, 0.0f });
    second->SetTranslate({ 20.0f, 0.0f, 0.0f });
    first->AppendChild(child.clone());
    child->UpdateTrans();
    ASSERT_TRUE(second->AppendChild(child.clone()));
    ASSERT_TRUE(second->AppendChild(child.clone()));
    EXPECT_TRUE(first->GetChildren().is_empty());
    EXPECT_EQ(second->GetChildren().len(), usize(1));
    child->UpdateTrans();
    EXPECT_DOUBLE_EQ(child->ModelTrans()(0, 3), 20.0);
    EXPECT_FALSE(child->AppendChild(second.clone()));
    EXPECT_FALSE(second->SetParentAnchor(child.as_ptr()));
    second->ClearChildren();
    child->UpdateTrans();
    EXPECT_EQ(child->Parent(), nullptr);
    EXPECT_DOUBLE_EQ(child->ModelTrans()(0, 3), 0.0);
}

TEST(SceneNodeFramework, InvalidatesCachedWorldAfterParentDestruction) {
    auto           child = owe::SceneRef<owe::SceneNode>::make();
    owe::SceneNode anchor;
    child->SetTranslate({ 3.0f, 0.0f, 0.0f });
    {
        owe::SceneNode parent;
        parent.SetTranslate({ 10.0f, 0.0f, 0.0f });
        parent.AppendChild(child.clone());
        anchor.SetParentAnchor(&parent);
        child->UpdateTrans();
        anchor.UpdateTrans();
        EXPECT_DOUBLE_EQ(child->ModelTrans()(0, 3), 13.0);
    }
    EXPECT_EQ(child->Parent(), nullptr);
    EXPECT_EQ(anchor.Parent(), nullptr);
    child->UpdateTrans();
    anchor.UpdateTrans();
    EXPECT_DOUBLE_EQ(child->ModelTrans()(0, 3), 3.0);
    EXPECT_DOUBLE_EQ(anchor.ModelTrans()(0, 3), 0.0);
}

TEST(LightUniformSource, PublishesWorldDirectionAndType) {
    auto parent = owe::SceneRef<owe::SceneNode>::make();
    parent->SetTranslate({ 10.0f, 20.0f, 30.0f });
    parent->SetRotation({ 0.0f, 0.0f, -0.25f });
    auto node = owe::SceneRef<owe::SceneNode>::make();
    node->SetTranslate({ 2.0f, 0.0f, 0.0f });
    parent->AppendChild(node.clone());

    owe::SceneLight::Desc desc;
    desc.type        = owe::SceneLightType::Directional;
    desc.color       = { 0.25f, 0.5f, 1.0f };
    desc.intensity   = 2.0f;
    desc.cast_shadow = true;
    owe::Scene scene;
    auto       light = Box<owe::SceneLight>::make(desc);
    light->setNode(node.as_ptr());
    (void)scene.RegisterLight(rstd::move(light));
    owe::LightUniformSource source(ref<owe::Scene>::from_raw_parts(&scene));
    owe::SceneFrame         frame;

    auto position = scene_test::Capture(frame, source, owe::LightUniformOutput::Position);
    ASSERT_EQ(position.size(), usize(12));
    EXPECT_NEAR(position[usize()], 10.0f + 2.0f * std::cos(0.25f), 1e-5f);
    EXPECT_NEAR(position[usize(1)], 20.0f - 2.0f * std::sin(0.25f), 1e-5f);
    EXPECT_NEAR(position[usize(2)], 30.0f, 1e-5f);

    auto direction = scene_test::Capture(frame, source, owe::LightUniformOutput::DirectionType);
    ASSERT_EQ(direction.size(), usize(16));
    EXPECT_NEAR(direction[usize()], -std::cos(0.25f), 1e-5f);
    EXPECT_NEAR(direction[usize(1)], std::sin(0.25f), 1e-5f);
    EXPECT_NEAR(direction[usize(2)], 0.0f, 1e-5f);
    EXPECT_FLOAT_EQ(direction[usize(3)], static_cast<float>(owe::SceneLightType::Directional));

    auto color = scene_test::Capture(frame, source, owe::LightUniformOutput::ColorRadius);
    ASSERT_EQ(color.size(), usize(16));
    EXPECT_FLOAT_EQ(color[usize()], 0.5f);
    EXPECT_FLOAT_EQ(color[usize(1)], 1.0f);
    EXPECT_FLOAT_EQ(color[usize(2)], 2.0f);

    auto cast_shadow = scene_test::Capture(frame, source, owe::LightUniformOutput::CastShadow);
    ASSERT_EQ(cast_shadow.size(), usize(4));
    EXPECT_FLOAT_EQ(cast_shadow[usize()], 1.0f);
}

TEST(LightUniformSource, HiddenAncestorsDoNotConsumeLightSlots) {
    auto parent  = owe::SceneRef<owe::SceneNode>::make();
    auto hidden  = owe::SceneRef<owe::SceneNode>::make();
    auto visible = owe::SceneRef<owe::SceneNode>::make();
    parent->AppendChild(hidden.clone());
    parent->SetVisible(false);

    owe::SceneLight::Desc point_desc;
    point_desc.color = { 1.0f, 0.0f, 0.0f };
    owe::SceneLight::Desc sun_desc;
    sun_desc.type  = owe::SceneLightType::Directional;
    sun_desc.color = { 0.0f, 1.0f, 0.0f };
    owe::Scene scene;
    for (int index = 0; index < 4; ++index) {
        auto point = Box<owe::SceneLight>::make(point_desc);
        point->setNode(hidden.as_ptr());
        (void)scene.RegisterLight(rstd::move(point));
    }
    auto sun = Box<owe::SceneLight>::make(sun_desc);
    sun->setNode(visible.as_ptr());
    (void)scene.RegisterLight(rstd::move(sun));
    owe::LightUniformSource source(ref<owe::Scene>::from_raw_parts(&scene));
    owe::SceneFrame         frame;

    auto color = scene_test::Capture(frame, source, owe::LightUniformOutput::ColorRadius);
    EXPECT_FLOAT_EQ(color[usize()], 0.0f);
    EXPECT_FLOAT_EQ(color[usize(1)], 1.0f);
    auto direction = scene_test::Capture(frame, source, owe::LightUniformOutput::DirectionType);
    EXPECT_FLOAT_EQ(direction[usize(3)], static_cast<float>(owe::SceneLightType::Directional));
    parent->SetVisible(true);
    color = scene_test::Capture(frame, source, owe::LightUniformOutput::ColorRadius);
    EXPECT_FLOAT_EQ(color[usize()], 1.0f);
    EXPECT_FLOAT_EQ(color[usize(1)], 0.0f);
}

TEST(SceneLightUniformSource, PacksConfiguredKindsWithoutMixedSlotLimit) {
    owe::Scene scene;
    for (int index = 0; index < 2; ++index) {
        auto node = owe::SceneRef<owe::SceneNode>::make();
        node->SetTranslate({ static_cast<float>(index + 1), 0.0f, 0.0f });
        scene.RootMut()->AppendChild(node.clone());
        auto light = Box<owe::SceneLight>::make(owe::SceneLight::Desc {
            .radius = 5.0f, .intensity = static_cast<float>(index), .exponent = 2.0f });
        light->setNode(node.as_ptr());
        (void)scene.RegisterLight(rstd::move(light));
    }
    for (int index = 0; index < 4; ++index) {
        auto node = owe::SceneRef<owe::SceneNode>::make();
        node->SetScale({ 0.5f, 0.75f, 2.0f });
        scene.RootMut()->AppendChild(node.clone());
        auto light = Box<owe::SceneLight>::make(owe::SceneLight::Desc {
            .type = owe::SceneLightType::Directional, .intensity = static_cast<float>(index + 1) });
        light->setNode(node.as_ptr());
        (void)scene.RegisterLight(rstd::move(light));
    }
    owe::SceneLightUniformSource source(ref<owe::Scene>::from_raw_parts(&scene),
                                        { .point = u32(2), .directional = u32(5) });
    owe::SceneFrame              frame;
    auto points = scene_test::Capture(frame, source, owe::SceneLightUniformOutput::PointColor);
    ASSERT_EQ(points.size(), usize(8));
    EXPECT_FLOAT_EQ(points[usize()], 0.0f);
    EXPECT_FLOAT_EQ(points[usize(4)], 1.0f);
    auto origins = scene_test::Capture(frame, source, owe::SceneLightUniformOutput::PointOrigin);
    EXPECT_FLOAT_EQ(origins[usize()], 1.0f);
    EXPECT_FLOAT_EQ(origins[usize(4)], 2.0f);
    EXPECT_FLOAT_EQ(origins[usize(3)], 2.0f);
    auto colors =
        scene_test::Capture(frame, source, owe::SceneLightUniformOutput::DirectionalColor);
    ASSERT_EQ(colors.size(), usize(20));
    EXPECT_FLOAT_EQ(colors[usize(12)], 4.0f);
    for (usize index(16); index < usize(20); ++index) EXPECT_FLOAT_EQ(colors[index], 0.0f);
    auto directions =
        scene_test::Capture(frame, source, owe::SceneLightUniformOutput::DirectionalDirection);
    ASSERT_EQ(directions.size(), usize(20));
    EXPECT_FLOAT_EQ(directions[usize()], -0.5f);
    EXPECT_FLOAT_EQ(directions[usize(12)], -0.5f);
    EXPECT_FLOAT_EQ(directions[usize(16)], 0.0f);
    EXPECT_FLOAT_EQ(directions[usize(17)], 1.0f);
    EXPECT_FLOAT_EQ(directions[usize(18)], 0.0f);
    EXPECT_FLOAT_EQ(directions[usize(19)], 0.0f);
}

TEST(SceneLightUniformSource, TransformsTubeEndpointAndReadsLiveParameters) {
    owe::Scene scene;
    auto       parent = owe::SceneRef<owe::SceneNode>::make();
    parent->SetTranslate({ 10.0f, 20.0f, 30.0f });
    scene.RootMut()->AppendChild(parent.clone());
    auto node = owe::SceneRef<owe::SceneNode>::make();
    node->SetTranslate({ 1.0f, 2.0f, 3.0f });
    node->SetScale({ 2.0f, 3.0f, 4.0f });
    parent->AppendChild(node.clone());
    auto light =
        Box<owe::SceneLight>::make(owe::SceneLight::Desc { .type = owe::SceneLightType::Tube,
                                                           .control_point = { 0.0f, 25.0f, 0.0f },
                                                           .radius        = 30.0f,
                                                           .exponent      = 1.26f });
    auto parameters = light->ParametersOwner();
    light->setNode(node.as_ptr());
    (void)scene.RegisterLight(rstd::move(light));
    owe::SceneLightUniformSource source(ref<owe::Scene>::from_raw_parts(&scene),
                                        { .tube = u32(1) });
    owe::SceneFrame              frame;
    auto a = scene_test::Capture(frame, source, owe::SceneLightUniformOutput::TubeOriginA);
    auto b = scene_test::Capture(frame, source, owe::SceneLightUniformOutput::TubeOriginB);
    EXPECT_FLOAT_EQ(a[usize()], 11.0f);
    EXPECT_FLOAT_EQ(a[usize(1)], 22.0f);
    EXPECT_FLOAT_EQ(a[usize(2)], 33.0f);
    EXPECT_FLOAT_EQ(a[usize(3)], 1.26f);
    EXPECT_FLOAT_EQ(b[usize()], 11.0f);
    EXPECT_FLOAT_EQ(b[usize(1)], 97.0f);
    EXPECT_FLOAT_EQ(b[usize(2)], 33.0f);
    parameters->intensity = 2.0f;
    parameters->radius    = 12.0f;
    auto color = scene_test::Capture(frame, source, owe::SceneLightUniformOutput::TubeColor);
    EXPECT_FLOAT_EQ(color[usize()], 2.0f);
    EXPECT_FLOAT_EQ(color[usize(3)], 12.0f);
    parent->SetVisible(false);
    color = scene_test::Capture(frame, source, owe::SceneLightUniformOutput::TubeColor);
    EXPECT_FLOAT_EQ(color[usize()], 0.0f);
}

TEST(SceneLightUniformSource, ProjectsCookieForConfiguredSpotAfterVisibilityChanges) {
    owe::Scene scene;
    const auto add_spot = [&](i32 id) {
        auto node  = owe::SceneRef<owe::SceneNode>::make();
        node->ID() = id;
        scene.RootMut()->AppendChild(node.clone());
        auto light = Box<owe::SceneLight>::make(owe::SceneLight::Desc {
            .type = owe::SceneLightType::Spot, .radius = 7.0f, .outer_cone_cos = 0.98162717f });
        light->setNode(node.as_ptr());
        (void)scene.RegisterLight(rstd::move(light));
        return node;
    };
    const auto regular   = add_spot(i32(1));
    const auto projector = add_spot(i32(2));
    projector->SetTranslate({ 2.0f, 3.0f, 4.0f });
    owe::SceneLightUniformSource source(ref<owe::Scene>::from_raw_parts(&scene),
                                        { .spot = u32(2), .spot_cookie_light = Some(i32(2)) });
    using O = owe::SceneLightUniformOutput;
    const owe::SceneFrame frame;
    auto                  params = scene_test::Capture(frame, source, O::SpotParams);
    ASSERT_EQ(params.size(), usize(8));
    EXPECT_FLOAT_EQ(params[usize(3)], 0.0f);
    EXPECT_FLOAT_EQ(params[usize(7)], 1.0f);

    regular->SetVisible(false);
    params = scene_test::Capture(frame, source, O::SpotParams);
    EXPECT_FLOAT_EQ(params[usize(3)], 1.0f);
    EXPECT_FLOAT_EQ(params[usize(7)], 0.0f);
    const auto rows = scene_test::Capture(frame, source, O::SpotCookieProjection);
    ASSERT_EQ(rows.size(), usize(12));
    const auto project = [&](usize row, float x, float y, float z) {
        return rows[row] * x + rows[row + usize(1)] * y + rows[row + usize(2)] * z +
               rows[row + usize(3)];
    };
    EXPECT_NEAR(project(usize(0), 3.0f, 3.0f, 4.0f), 0.0f, 1e-5f);
    EXPECT_NEAR(project(usize(4), 3.0f, 3.0f, 4.0f), 0.0f, 1e-5f);
    EXPECT_FLOAT_EQ(project(usize(8), 3.0f, 3.0f, 4.0f), 1.0f);
    EXPECT_FLOAT_EQ(project(usize(8), 1.0f, 3.0f, 4.0f), -1.0f);
}

TEST(ShadowUniformSource, UsesAuthoredCascadeExtentAndLightObjectFrame) {
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(1.0, 0.1, 1000.0, 50.0));
    camera->SetLookAt(Eigen::Vector3d::Zero(), -Eigen::Vector3d::UnitZ(), Eigen::Vector3d::UnitY());

    auto                  light_node = owe::SceneRef<owe::SceneNode>::make();
    owe::SceneLight::Desc desc;
    desc.type                 = owe::SceneLightType::Directional;
    desc.cast_shadow          = true;
    desc.penumbra             = 0.35f;
    desc.cascade_distances[0] = 10.0f;
    desc.cascade_distances[1] = 30.0f;
    desc.cascade_distances[2] = 40.0f;
    owe::Scene scene;
    auto       light = Box<owe::SceneLight>::make(desc);
    light->setNode(light_node.as_ptr());
    (void)scene.RegisterLight(rstd::move(light));
    auto shadows = owe::SceneRef<owe::ShadowAtlasLayout>::make();
    ASSERT_TRUE(shadows->Add(light_node->ID(), owe::SceneLightType::Directional));
    owe::ShadowUniformSource source(
        rstd::move(camera), ref<owe::Scene>::from_raw_parts(&scene), rstd::move(shadows));

    owe::SceneFrame frame;
    auto            matrices =
        scene_test::Capture(frame, source, owe::ShadowUniformOutput::ViewProjectionMatrices);
    ASSERT_EQ(matrices.size(), usize(96));
    constexpr float axis = 0.99830814f;
    EXPECT_NEAR(matrices[usize(8)], axis * 0.2f, 1e-6f);
    EXPECT_NEAR(matrices[usize(5)], axis * 0.2f, 1e-6f);
    EXPECT_NEAR(matrices[usize(2)], -axis / 120.0f, 1e-6f);
    EXPECT_NEAR(matrices[usize(12)], axis, 1e-6f);
    EXPECT_NEAR(matrices[usize(14)], 0.5f, 1e-6f);
    EXPECT_NEAR(matrices[usize(16 + 8)], axis * 2.0f / 30.0f, 1e-6f);
    EXPECT_NEAR(matrices[usize(16 + 2)], -axis / 120.0f, 1e-6f);
    EXPECT_NEAR(matrices[usize(32 + 2)], -axis / 120.0f, 1e-6f);
    EXPECT_NEAR(matrices[usize(32 + 8)], axis * 0.05f, 1e-6f);
    EXPECT_FLOAT_EQ(matrices[usize(48)], 0.0f);

    auto params = scene_test::Capture(frame, source, owe::ShadowUniformOutput::ShadowParams);
    ASSERT_EQ(params.size(), usize(24));
    EXPECT_FLOAT_EQ(params[usize()], 0.35f);
    EXPECT_FLOAT_EQ(params[usize(1)], 12.0f);
    EXPECT_FLOAT_EQ(params[usize(4)], 0.35f);
    EXPECT_FLOAT_EQ(params[usize(5)], 4.0f);
    EXPECT_FLOAT_EQ(params[usize(9)], 3.0f);
    EXPECT_FLOAT_EQ(params[usize(12)], 0.0f);

    auto atlas = scene_test::Capture(frame, source, owe::ShadowUniformOutput::AtlasTransforms);
    ASSERT_EQ(atlas.size(), usize(24));
    EXPECT_FLOAT_EQ(atlas[usize()], 0.0f);
    EXPECT_FLOAT_EQ(atlas[usize(2)], 1.0f / 3.0f);
    EXPECT_FLOAT_EQ(atlas[usize(4)], 1.0f / 3.0f);
    EXPECT_FLOAT_EQ(atlas[usize(8)], 2.0f / 3.0f);
}

TEST(ShadowAtlasLayout, ResolvesShadowQualityAndPcssTogether) {
    using Quality = owe::SceneShadowQuality;
    owe::ShadowAtlasLayout medium;
    EXPECT_EQ(medium.TileExtent(), u32(256));
    EXPECT_FALSE(medium.Settings().pcss);
    owe::ShadowAtlasLayout soft({ .pcss = true });
    EXPECT_EQ(soft.TileExtent(), u32(512));
    EXPECT_EQ(soft.Settings().quality, Quality::High);
    owe::ShadowAtlasLayout ultra({ .quality = Quality::Ultra, .pcss = true });
    EXPECT_EQ(ultra.TileExtent(), u32(1024));
    EXPECT_EQ(ultra.Settings().quality, Quality::Ultra);
    EXPECT_TRUE(ultra.Settings().pcss);
}

TEST(ShadowAtlasLayout, KeepsLightBindingsWithinTheReceiverTileCapacity) {
    owe::ShadowAtlasLayout layout;
    EXPECT_FALSE(layout.Add(i32(1), owe::SceneLightType::Tube));
    EXPECT_TRUE(layout.Add(i32(2), owe::SceneLightType::Spot));
    EXPECT_TRUE(layout.Add(i32(3), owe::SceneLightType::Directional));
    EXPECT_EQ(layout.TileCount(), usize(4));
    EXPECT_EQ(layout.Find(i32(2)).unwrap()->first_tile, usize());
    EXPECT_EQ(layout.Find(i32(3)).unwrap()->first_tile, usize(1));
    EXPECT_FLOAT_EQ(layout.Transform(usize())[usize(2)], 0.25f);
    EXPECT_FLOAT_EQ(layout.Transform(usize(3))[usize()], 0.75f);
    EXPECT_FALSE(layout.Add(i32(4), owe::SceneLightType::Directional));
    EXPECT_EQ(layout.TileCount(), usize(4));
    EXPECT_TRUE(layout.Find(i32(4)).is_none());
}

TEST(ShadowAtlasLayout, PointFacesShareOneTileAndBatchPerLight) {
    using Type = owe::SceneLightType;
    owe::ShadowAtlasLayout layout({ .quality = owe::SceneShadowQuality::Ultra, .pcss = true });
    ASSERT_TRUE(layout.Add(i32(1), Type::Point));
    EXPECT_FALSE(layout.Add(i32(1), Type::Point));
    ASSERT_TRUE(layout.Add(i32(2), Type::Point));
    ASSERT_TRUE(layout.Add(i32(3), Type::Directional));
    EXPECT_EQ(layout.TileCount(), usize(5));
    ASSERT_EQ(layout.Batches().len(), usize(3));
    const auto second = layout.Viewports(usize(1));
    ASSERT_EQ(second.len(), usize(6));
    for (usize i {}; i < second.len(); ++i) {
        EXPECT_EQ(second[i].scissor_x, i32(1024) + rstd::as_cast<i32>(i % usize(2)) * i32(512));
        EXPECT_EQ(second[i].scissor_y, rstd::as_cast<i32>(i / usize(2)) * i32(341));
        EXPECT_EQ(second[i].scissor_width, u32(512));
        EXPECT_EQ(second[i].scissor_height, u32(341));
        EXPECT_EQ(second[i].height, f32(-341.0f));
    }
    EXPECT_FLOAT_EQ(layout.Transform(usize(1))[usize(2)], 0.2f);
    const auto cascades = layout.Viewports(usize(2));
    ASSERT_EQ(cascades.len(), usize(3));
    EXPECT_EQ(cascades[usize()].scissor_x, i32(2048));
    EXPECT_EQ(cascades[usize(2)].scissor_x, i32(4096));
}

TEST(ShadowUniformSource, PointProjectionMatchesFixedAndSoftShadowFaces) {
    using Quality = owe::SceneShadowQuality;
    owe::Scene scene;
    auto       node = owe::SceneRef<owe::SceneNode>::make();
    node->ID()      = i32(9);
    scene.RootMut()->AppendChild(node.clone());
    auto light = scene.RegisterLight(Box<owe::SceneLight>::make(owe::SceneLight::Desc {
        .type = owe::SceneLightType::Point, .radius = 30.0f, .cast_shadow = true }));
    light->setNode(node.as_ptr());
    auto check = [&](Quality quality, bool pcss, float sx, float sy) {
        auto layout =
            owe::SceneRef<owe::ShadowAtlasLayout>::make(owe::SceneShadowSettings { quality, pcss });
        ASSERT_TRUE(layout->Add(node->ID(), light->type()));
        owe::SceneLightUniformSource typed(
            ref<owe::Scene>::from_raw_parts(&scene), { .point = u32(1) }, layout.clone());
        auto values = scene_test::Capture(
            owe::SceneFrame {}, typed, owe::SceneLightUniformOutput::PointShadow);
        ASSERT_EQ(values.size(), usize(4));
        EXPECT_FLOAT_EQ(values[usize()], 1.0f);
        EXPECT_FLOAT_EQ(values[usize(1)], 0.0f);
        EXPECT_NEAR(values[usize(2)], sx, 1e-6f);
        EXPECT_NEAR(values[usize(3)], sy, 1e-6f);
    };
    check(Quality::Medium, false, 0.93251508f, 0.93251508f);
    check(Quality::High, false, 0.96568877f, 0.96568877f);
    check(Quality::Ultra, false, 0.97927243f, 0.97927243f);
    check(Quality::High, true, 0.95937502f, 0.93882352f);
    check(Quality::Ultra, true, 0.96328127f, 0.94486803f);
}

TEST(ShadowUniformSource, PointCasterAxesAndMixedBatchesFollowRuntimeTransforms) {
    using Type   = owe::SceneLightType;
    using Output = owe::ShadowUniformOutput;
    owe::Scene scene;
    auto       camera =
        owe::SceneRef<owe::SceneCamera>::make(owe::SceneCamera::MakePerspective(1, 0.1, 1000, 50));
    auto layout = owe::SceneRef<owe::ShadowAtlasLayout>::make(
        owe::SceneShadowSettings { .quality = owe::SceneShadowQuality::Ultra, .pcss = true });
    auto add = [&](i32 id, Type type) {
        auto node  = owe::SceneRef<owe::SceneNode>::make();
        node->ID() = id;
        scene.RootMut()->AppendChild(node.clone());
        auto light = scene.RegisterLight(Box<owe::SceneLight>::make(owe::SceneLight::Desc {
            .type = type, .radius = 30.0f, .outer_cone_cos = 0.5f, .cast_shadow = true }));
        light->setNode(node.as_ptr());
        EXPECT_TRUE(layout->Add(id, type));
        return node;
    };
    auto point = add(i32(1), Type::Point);
    point->SetTranslate({ 0, 0, -2 });
    auto                     spot = add(i32(2), Type::Spot);
    owe::ShadowUniformSource source(
        camera.clone(), ref<owe::Scene>::from_raw_parts(&scene), layout.clone());
    auto            point_batch = source.ForBatch(usize());
    auto            spot_batch  = source.ForBatch(usize(1));
    owe::SceneFrame frame;
    const auto      point_matrices =
        scene_test::Capture(frame, point_batch, Output::ViewProjectionMatrices);
    const auto spot_matrices =
        scene_test::Capture(frame, spot_batch, Output::ViewProjectionMatrices);
    const auto receivers = scene_test::Capture(frame, source, Output::ViewProjectionMatrices);
    const auto params    = scene_test::Capture(frame, source, Output::ShadowParams);
    EXPECT_NEAR(params[usize()], 0.35f, 1e-6f);
    EXPECT_NEAR(params[usize(1)], 0.001669449f, 1e-7f);
    EXPECT_NEAR(params[usize(2)], 0.05008347f, 1e-7f);
    EXPECT_FLOAT_EQ(params[usize(3)], -1.0f);
    EXPECT_NEAR(point_matrices[usize(14)], 0.04908347f, 1e-7f);
    EXPECT_NEAR(point_matrices[usize(8)], 0.96328127f, 1e-6f);
    EXPECT_NEAR(point_matrices[usize(5)], 0.94486803f, 1e-6f);
    for (usize face {}; face < usize(6); ++face) {
        Eigen::Matrix4f view;
        for (usize i {}; i < usize(16); ++i)
            view.data()[i.to_primitive()] = point_matrices[face * usize(16) + i];
        Eigen::Vector4f position { 0, 0, -2, 1 };
        position[(face / usize(2)).to_primitive()] += face % usize(2) == usize() ? 4.0f : -4.0f;
        const Eigen::Vector4f projected = view * position;
        EXPECT_NEAR(projected.x(), 0.0f, 1e-6f);
        EXPECT_NEAR(projected.y(), 0.0f, 1e-6f);
        EXPECT_NEAR(projected.z(), params[usize(2)] - 0.001f - 4.0f * params[usize(1)], 1e-6f);
        EXPECT_NEAR(projected.w(), 4.0f, 1e-6f);
    }
    for (usize i {}; i < usize(16); ++i)
        EXPECT_FLOAT_EQ(spot_matrices[i], receivers[usize(16) + i]);
    EXPECT_FLOAT_EQ(spot_matrices[usize(3)], 1.0f);
    point->SetTranslate({ 3, 0, -2 });
    ++frame.revision;
    auto changed = scene_test::Capture(frame, point_batch, Output::ViewProjectionMatrices);
    EXPECT_FLOAT_EQ(changed[usize(15)], -3.0f);
    point->SetVisible(false);
    ++frame.revision;
    changed = scene_test::Capture(frame, point_batch, Output::ViewProjectionMatrices);
    EXPECT_FLOAT_EQ(changed[usize(15)], 0.0f);
    owe::SceneLightUniformSource typed(ref<owe::Scene>::from_raw_parts(&scene),
                                       { .point = u32(1), .spot = u32(1) },
                                       layout.clone());
    EXPECT_FLOAT_EQ(
        scene_test::Capture(frame, typed, owe::SceneLightUniformOutput::SpotParams)[usize(2)],
        1.0f);
}

TEST(ShadowUniformSource, CasterKeepsSparseFaceIndicesAndTracksMotion) {
    using Output = owe::ShadowUniformOutput;
    owe::Scene scene;
    auto       camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(1.0, 0.1, 1000.0, 50.0));
    camera->SetLookAt(Eigen::Vector3d::Zero(), -Eigen::Vector3d::UnitZ(), Eigen::Vector3d::UnitY());
    auto layout = owe::SceneRef<owe::ShadowAtlasLayout>::make();
    ASSERT_TRUE(layout->Add(i32(1), owe::SceneLightType::Point));
    auto lamp  = owe::SceneRef<owe::SceneNode>::make();
    lamp->ID() = i32(1);
    auto light = scene.RegisterLight(Box<owe::SceneLight>::make(owe::SceneLight::Desc {
        .type = owe::SceneLightType::Point, .radius = 30.0f, .cast_shadow = true }));
    light->setNode(lamp.as_ptr());
    ASSERT_TRUE(layout->Add(i32(2), owe::SceneLightType::Spot));
    auto spot  = owe::SceneRef<owe::SceneNode>::make();
    spot->ID() = i32(2);
    auto cone  = scene.RegisterLight(
        Box<owe::SceneLight>::make(owe::SceneLight::Desc { .type   = owe::SceneLightType::Spot,
                                                           .radius = 30.0f,
                                                           .outer_cone_cos = 0.7f,
                                                           .cast_shadow    = true }));
    cone->setNode(spot.as_ptr());
    owe::ShadowUniformSource source(
        camera.clone(), ref<owe::Scene>::from_raw_parts(&scene), layout.clone());
    auto model = owe::SceneRef<owe::SceneNode>::make();
    auto bounds =
        Some(owe::ModelBounds { Eigen::Vector3f::Zero(), Eigen::Vector3f::Constant(0.15f) });
    auto            caster = source.ForCaster(model.clone(), bounds);
    owe::SceneFrame frame;
    auto            check = [&](Eigen::Vector3f position, u32 expected, float packed) {
        model->SetTranslate(position);
        ++frame.revision;
        const auto indices = scene_test::Capture(frame, caster, Output::ViewIndices);
        ASSERT_EQ(model->shadow.instance_counts.len(), usize(2));
        EXPECT_EQ(model->shadow.instance_counts[usize()], expected);
        EXPECT_FLOAT_EQ(indices[usize()], packed);
    };
    check({ 4, 0, 0 }, u32(1), 0);
    EXPECT_EQ(model->shadow.instance_counts[usize(1)], u32(1));
    check({ -4, 0, 0 }, u32(1), 1);
    EXPECT_EQ(model->shadow.instance_counts[usize(1)], u32());
    check({ -4, 0, -4 }, u32(2), 1 + 5 * 8);
    check({ 0, 0, 4 }, u32(1), 4);
    check({ 0, 0, 0 }, u32(6), 181896);
    auto unbounded = owe::SceneRef<owe::SceneNode>::make();
    unbounded->SetTranslate({ -4, 0, 0 });
    auto unknown = source.ForCaster(unbounded.clone(), None());
    (void)scene_test::Capture(frame, unknown, Output::ViewIndices);
    EXPECT_EQ(unbounded->shadow.instance_counts[usize()], u32(6));
    EXPECT_EQ(unbounded->shadow.instance_counts[usize(1)], u32(1));
    lamp->SetVisible(false);
    check({ -4, 0, 0 }, u32(), 0);
}

TEST(ShadowUniformSource, CasterBoundsFollowVisiblePuppetLayersIncludingZeroBlend) {
    owe::Scene scene;
    auto       camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(1.0, 0.1, 1000.0, 50.0));
    camera->SetLookAt(Eigen::Vector3d::Zero(), -Eigen::Vector3d::UnitZ(), Eigen::Vector3d::UnitY());
    auto layout = owe::SceneRef<owe::ShadowAtlasLayout>::make();
    ASSERT_TRUE(layout->Add(i32(1), owe::SceneLightType::Point));
    auto lamp  = owe::SceneRef<owe::SceneNode>::make();
    lamp->ID() = i32(1);
    auto light = scene.RegisterLight(Box<owe::SceneLight>::make(owe::SceneLight::Desc {
        .type = owe::SceneLightType::Point, .radius = 30.0f, .cast_shadow = true }));
    light->setNode(lamp.as_ptr());
    owe::ShadowUniformSource source(
        camera.clone(), ref<owe::Scene>::from_raw_parts(&scene), layout.clone());

    auto puppet = Arc<owe::Puppet>::make();
    auto draft  = puppet.get_mut().unwrap();
    draft->bones.emplace_back();
    auto add_clip = [&](int id, float x, float size, bool valid) {
        auto& anim    = draft->anims.emplace_back();
        anim.id       = id;
        anim.mode     = owe::Puppet::PlayMode::Loop;
        anim.fps      = 30;
        anim.length   = 60;
        anim.has_aabb = valid;
        anim.aabb_min = { x - size, -size, -size };
        anim.aabb_max = { x + size, size, size };
    };
    add_clip(1, -4, 0.1f, true);
    add_clip(2, 4, 0.1f, true);
    add_clip(3, 0, 100, true);
    add_clip(4, 0, 0, true);
    add_clip(5, 0, 0, false);
    draft->prepared();

    owe::PuppetLayer::AnimationLayer layers[] = {
        { .id = 1, .layer_id = 11 },
        { .id = 2, .blend = 0.0 },
        { .id = 4 },
        { .id = 5, .visible = false, .layer_id = 15 },
    };
    auto layer = owe::SceneRef<owe::PuppetLayer>::make(puppet.clone());
    layer->prepared(slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(layers, usize(4)));
    auto state = owe::SceneRef<owe::SceneAnimationLayer>::make("right"_Str);
    state->SetBlend(0.0f);
    layer->SetRuntimeAnimationLayer(usize(1), state.clone());
    owe::Mdl mdl;
    auto&    mesh = mdl.meshes.emplace_back();
    mesh.positions.push({ -0.1f, -0.1f, 3.9f });
    mesh.positions.push({ 0.1f, 0.1f, 4.1f });
    mdl.puppet             = Some(puppet.clone());
    auto            model  = owe::SceneRef<owe::SceneNode>::make();
    auto            caster = source.ForCaster(model.clone(), mdl.MeshBounds(), Some(layer.clone()));
    owe::SceneFrame frame;
    auto            check = [&](u32 count, float packed) {
        ++frame.revision;
        auto indices = scene_test::Capture(frame, caster, owe::ShadowUniformOutput::ViewIndices);
        EXPECT_EQ(model->shadow.instance_counts[usize()], count);
        EXPECT_FLOAT_EQ(indices[usize()], packed);
    };
    check(u32(6), 181896);
    state->SetVisible(false);
    check(u32(1), 1);
    layer->SetAnimationVisible(i32(11), false);
    check(u32(1), 4);
    state->SetVisible(true);
    check(u32(1), 0);
    layer->SetAnimationVisible(i32(15), true);
    check(u32(6), 181896);
}

TEST(ShadowUniformSource, CameraCullsAndCompactsPointLightsAcrossAllConsumers) {
    using Output = owe::ShadowUniformOutput;
    using Type   = owe::SceneLightType;
    owe::Scene scene;
    auto       camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(1.0, 0.1, 1000.0, 60.0));
    camera->SetLookAt(Eigen::Vector3d::Zero(), -Eigen::Vector3d::UnitZ(), Eigen::Vector3d::UnitY());
    scene.RegisterCamera("main"_Str, camera.clone());
    ASSERT_TRUE(scene.SetActiveCamera("main"_str));
    auto layout = owe::SceneRef<owe::ShadowAtlasLayout>::make();
    auto add    = [&](i32 id, Eigen::Vector3f origin) {
        auto lamp  = owe::SceneRef<owe::SceneNode>::make();
        lamp->ID() = id;
        lamp->SetTranslate(origin);
        auto light = scene.RegisterLight(
            Box<owe::SceneLight>::make(owe::SceneLight::Desc { .type               = Type::Point,
                                                               .radius             = 3.0f,
                                                               .cast_shadow        = true,
                                                               .volumetric_density = 1.0f }));
        light->setNode(lamp.as_ptr());
        EXPECT_TRUE(layout->Add(id, Type::Point));
        return lamp;
    };
    auto                         front     = add(i32(1), { 0, 0, -10 });
    auto                         side      = add(i32(2), { 40, 0, -10 });
    auto                         edge      = add(i32(3), { 9, 0, -10 });
    auto                         scene_ref = ref<owe::Scene>::from_raw_parts(&scene);
    owe::ShadowUniformSource     source(camera.clone(), scene_ref, layout.clone());
    owe::SceneLightUniformSource typed(scene_ref, { .point = u32(3) }, layout.clone());
    owe::LightUniformSource      legacy(scene_ref, layout.clone());
    owe::VolumetricUniformSource volume(
        scene_ref, edge.clone(), owe::VolumetricDrawKind::Front, layout.clone());
    auto            batch = source.ForBatch(usize(1));
    owe::SceneFrame frame;
    auto coords = scene_test::Capture(frame, typed, owe::SceneLightUniformOutput::PointOrigin);
    EXPECT_FLOAT_EQ(coords[usize(4)], 9);
    EXPECT_FLOAT_EQ(coords[usize(10)], 0);
    EXPECT_FLOAT_EQ(scene_test::Capture(frame, batch, Output::ViewProjectionMatrices)[usize(15)],
                    -9);
    EXPECT_FLOAT_EQ(
        scene_test::Capture(frame, volume, owe::VolumetricUniformOutput::ShadowTransform)[usize()],
        1.0f / 3.0f);
    EXPECT_FLOAT_EQ(scene_test::Capture(frame, legacy, owe::LightUniformOutput::Position)[usize(3)],
                    9);
    camera->SetLookAt(Eigen::Vector3d::Zero(), Eigen::Vector3d::UnitX(), Eigen::Vector3d::UnitY());
    ++frame.revision;
    coords = scene_test::Capture(frame, typed, owe::SceneLightUniformOutput::PointOrigin);
    EXPECT_FLOAT_EQ(coords[usize()], 40);
    camera->SetLookAt(Eigen::Vector3d::Zero(), Eigen::Vector3d::UnitZ(), Eigen::Vector3d::UnitY());
    ++frame.revision;
    EXPECT_FLOAT_EQ(
        scene_test::Capture(frame, volume, owe::VolumetricUniformOutput::OriginDensity)[usize(3)],
        0);
    EXPECT_FLOAT_EQ(scene_test::Capture(frame, batch, Output::ViewProjectionMatrices)[usize(15)],
                    0);
    EXPECT_FALSE(layout->ActiveBinding(i32(1)));
    EXPECT_FALSE(layout->ActiveBinding(i32(2)));
    EXPECT_FALSE(layout->ActiveBinding(i32(3)));
}

TEST(ShadowUniformSource, SpotPenumbraTracksOuterCone) {
    auto check = [](float angle, float expected) {
        owe::Scene scene;
        auto       camera = owe::SceneRef<owe::SceneCamera>::make(
            owe::SceneCamera::MakePerspective(1, 0.1, 1000, 50));
        auto shadows = owe::SceneRef<owe::ShadowAtlasLayout>::make();
        ASSERT_TRUE(shadows->Add(i32(1), owe::SceneLightType::Spot));
        auto node  = owe::SceneRef<owe::SceneNode>::make();
        node->ID() = i32(1);
        scene.RootMut()->AppendChild(node.clone());
        auto light = scene.RegisterLight(Box<owe::SceneLight>::make(owe::SceneLight::Desc {
            .type           = owe::SceneLightType::Spot,
            .radius         = 6.74f,
            .outer_cone_cos = (f32(angle) * f32::consts::PI / f32(180.0f)).cos().to_primitive(),
            .cast_shadow    = true,
        }));
        light->setNode(node.as_ptr());
        owe::ShadowUniformSource source(
            rstd::move(camera), ref<owe::Scene>::from_raw_parts(&scene), rstd::move(shadows));
        auto params =
            scene_test::Capture(owe::SceneFrame {}, source, owe::ShadowUniformOutput::ShadowParams);
        ASSERT_EQ(params.size(), usize(24));
        EXPECT_NEAR(params[usize()], expected, 1e-6f);
    };
    check(40.84f, 0.46754646f);
    check(77.94f, 0.086346157f);
}

TEST(ShadowUniformSource, SpotAndDirectionalReceiversUseTheirOwnViewportRanges) {
    owe::Scene scene;
    auto       camera =
        owe::SceneRef<owe::SceneCamera>::make(owe::SceneCamera::MakePerspective(1, 0.1, 1000, 50));
    auto shadows = owe::SceneRef<owe::ShadowAtlasLayout>::make();
    ASSERT_TRUE(shadows->Add(i32(2), owe::SceneLightType::Spot));
    ASSERT_TRUE(shadows->Add(i32(1), owe::SceneLightType::Directional));
    auto directional  = owe::SceneRef<owe::SceneNode>::make();
    directional->ID() = i32(1);
    scene.RootMut()->AppendChild(directional.clone());
    auto dir_light = scene.RegisterLight(Box<owe::SceneLight>::make(
        owe::SceneLight::Desc { .type = owe::SceneLightType::Directional, .cast_shadow = true }));
    dir_light->setNode(directional.as_ptr());
    auto spot  = owe::SceneRef<owe::SceneNode>::make();
    spot->ID() = i32(2);
    spot->SetTranslate({ 0, 19, 0 });
    spot->SetRotation({ 0, 0, -(f32::consts::PI / f32(2.0f)).to_primitive() });
    scene.RootMut()->AppendChild(spot.clone());
    auto spot_light = scene.RegisterLight(
        Box<owe::SceneLight>::make(owe::SceneLight::Desc { .type   = owe::SceneLightType::Spot,
                                                           .radius = 28.94f,
                                                           .inner_cone_cos = 0.850811f,
                                                           .outer_cone_cos = 0.173648f,
                                                           .cast_shadow    = true }));
    spot_light->setNode(spot.as_ptr());
    owe::ShadowUniformSource source(
        camera.clone(), ref<owe::Scene>::from_raw_parts(&scene), shadows.clone());
    auto matrices = scene_test::Capture(
        owe::SceneFrame {}, source, owe::ShadowUniformOutput::ViewProjectionMatrices);
    ASSERT_EQ(matrices.size(), usize(96));
    const auto spot_vp = owe::SpotLightViewProjection(*spot_light);
    for (usize index {}; index < usize(16); ++index)
        EXPECT_NEAR(matrices[index], spot_vp.data()[index.to_primitive()], 1e-6);
    const Eigen::Vector4d projected = spot_vp * Eigen::Vector4d(0, 0, 0, 1);
    EXPECT_NEAR(projected.x() / projected.w(), 0.0, 1e-5);
    EXPECT_NEAR(projected.y() / projected.w(), 0.0, 1e-5);
    EXPECT_GT(projected.z() / projected.w(), 0.0);
    EXPECT_LT(projected.z() / projected.w(), 1.0);
    auto params =
        scene_test::Capture(owe::SceneFrame {}, source, owe::ShadowUniformOutput::ShadowParams);
    ASSERT_EQ(params.size(), usize(24));
    EXPECT_NEAR(params[usize()], 0.07126163f, 1e-6f);
    const double depth = projected.z() / projected.w();
    const double distance =
        std::abs(params[usize(2)] / (depth * params[usize(3)] - params[usize(1)]));
    EXPECT_NEAR(distance, 19.0, 1e-4);
    EXPECT_FLOAT_EQ(params[usize(4)], 0.7f);
    owe::SceneLightUniformSource typed(ref<owe::Scene>::from_raw_parts(&scene),
                                       { .spot = u32(1), .directional = u32(1) },
                                       shadows.clone());
    auto                         spot_params =
        scene_test::Capture(owe::SceneFrame {}, typed, owe::SceneLightUniformOutput::SpotParams);
    auto dir_params = scene_test::Capture(
        owe::SceneFrame {}, typed, owe::SceneLightUniformOutput::DirectionalShadow);
    EXPECT_FLOAT_EQ(spot_params[usize(2)], 0.0f);
    EXPECT_FLOAT_EQ(dir_params[usize(1)], 1.0f);
    spot->SetVisible(false);
    dir_params = scene_test::Capture(
        owe::SceneFrame {}, typed, owe::SceneLightUniformOutput::DirectionalShadow);
    EXPECT_FLOAT_EQ(dir_params[usize(1)], 1.0f);
}

TEST(ShadowUniformSource, DirectionalCascadesMatchRotatedLightAtFinalEye) {
    owe::Scene scene;
    auto       camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(1.0, 0.1, 1000.0, 50.0));
    camera->SetLookAt(
        { -4.088191, 1.77446, -9.673468 }, { 3, 0, 1.18551 }, Eigen::Vector3d::UnitY());
    auto light_node  = owe::SceneRef<owe::SceneNode>::make();
    light_node->ID() = i32(1);
    light_node->SetRotation({ 2.93859f, 3.40339f, 2.71591f });
    scene.RootMut()->AppendChild(light_node.clone());
    auto light = scene.RegisterLight(Box<owe::SceneLight>::make(owe::SceneLight::Desc {
        .type              = owe::SceneLightType::Directional,
        .cascade_distances = { 4.46f, 8.41f, 24.23f },
        .cast_shadow       = true,
    }));
    light->setNode(light_node.as_ptr());
    auto shadows = owe::SceneRef<owe::ShadowAtlasLayout>::make(
        owe::SceneShadowSettings { .quality = owe::SceneShadowQuality::Ultra });
    ASSERT_TRUE(shadows->Add(i32(1), owe::SceneLightType::Directional));
    owe::ShadowUniformSource source(
        rstd::move(camera), ref<owe::Scene>::from_raw_parts(&scene), rstd::move(shadows));

    const auto matrices = scene_test::Capture(
        owe::SceneFrame {}, source, owe::ShadowUniformOutput::ViewProjectionMatrices);
    ASSERT_EQ(matrices.size(), usize(96));
    EXPECT_NEAR(matrices[usize(12)], 2.9325297f, 1e-5f);
    EXPECT_NEAR(matrices[usize(13)], -0.67268813f, 1e-5f);
    EXPECT_NEAR(matrices[usize(14)], 0.2979666f, 1e-5f);
    EXPECT_NEAR(matrices[usize(28)], 1.2420357f, 1e-5f);
    EXPECT_NEAR(matrices[usize(29)], -0.33926883f, 1e-5f);
    EXPECT_NEAR(matrices[usize(30)], 0.2979666f, 1e-5f);
    EXPECT_NEAR(matrices[usize(44)], -0.001949798f, 1e-5f);
    EXPECT_NEAR(matrices[usize(45)], -0.09359139f, 1e-5f);
    EXPECT_NEAR(matrices[usize(46)], 0.31300309f, 1e-5f);
    auto       batch  = source.ForBatch(usize());
    const auto caster = scene_test::Capture(
        owe::SceneFrame {}, batch, owe::ShadowUniformOutput::ViewProjectionMatrices);
    for (usize i {}; i < usize(48); ++i) EXPECT_FLOAT_EQ(caster[i], matrices[i]);
}

TEST(ShadowUniformSource, DirectionalCascadeTruncatesInWorldSpace) {
    owe::Scene scene;
    auto       camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(1.0, 0.1, 1000.0, 50.0));
    camera->SetLookAt({ 0, -0.21875, 16.21875 }, { 0, -0.21875, 0 }, Eigen::Vector3d::UnitY());
    auto rig         = owe::SceneRef<owe::SceneNode>::make();
    auto light_node  = owe::SceneRef<owe::SceneNode>::make();
    light_node->ID() = i32(1);
    scene.RootMut()->AppendChild(rig.clone());
    rig->AppendChild(light_node.clone());
    auto light = scene.RegisterLight(Box<owe::SceneLight>::make(owe::SceneLight::Desc {
        .type              = owe::SceneLightType::Directional,
        .cascade_distances = { 32.0f, 64.0f, 128.0f },
        .cast_shadow       = true,
    }));
    light->setNode(light_node.as_ptr());
    auto shadows = owe::SceneRef<owe::ShadowAtlasLayout>::make();
    ASSERT_TRUE(shadows->Add(i32(1), owe::SceneLightType::Directional));
    owe::ShadowUniformSource source(
        rstd::move(camera), ref<owe::Scene>::from_raw_parts(&scene), rstd::move(shadows));

    owe::SceneFrame frame;
    const auto      check = [&]() {
        ++frame.revision;
        const auto matrices =
            scene_test::Capture(frame, source, owe::ShadowUniformOutput::ViewProjectionMatrices);
        EXPECT_NEAR(matrices[usize(12)], -0.99830814f / 128.0f, 1e-7f);
        EXPECT_NEAR(matrices[usize(13)], 0.99830814f / 128.0f, 1e-7f);
    };
    check();
    light_node->SetTranslate({ 0.0f, 0.0f, 0.03125f });
    check();
    rig->SetTranslate({ 0.0f, 0.0f, 0.03125f });
    check();
    rig->SetTranslate({ 0.0f, 0.0f, 0.21875f });
    check();
}

TEST(VolumetricUniformSource, SpotConeUsesShadowSlotAndRuntimeLightParameters) {
    using O = owe::VolumetricUniformOutput;
    owe::Scene scene;
    auto       camera =
        owe::SceneRef<owe::SceneCamera>::make(owe::SceneCamera::MakePerspective(1, 0.01, 100, 50));
    camera->SetLookAt({ 5, 0, 0 }, Eigen::Vector3d::Zero(), Eigen::Vector3d::UnitY());
    scene.RegisterCamera("spot"_Str, camera.clone());
    ASSERT_TRUE(scene.SetActiveCamera("spot"_str));
    auto node  = owe::SceneRef<owe::SceneNode>::make();
    node->ID() = i32(7);
    auto light = scene.RegisterLight(
        Box<owe::SceneLight>::make(owe::SceneLight::Desc { .type      = owe::SceneLightType::Spot,
                                                           .radius    = 10,
                                                           .intensity = 3,
                                                           .inner_cone_cos     = 0.9f,
                                                           .outer_cone_cos     = 0.8f,
                                                           .cast_shadow        = true,
                                                           .volumetric_density = 2 }));
    light->setNode(node.as_ptr());
    auto shadows = owe::SceneRef<owe::ShadowAtlasLayout>::make();
    ASSERT_TRUE(shadows->Add(i32(7), owe::SceneLightType::Spot));
    owe::VolumetricUniformSource fullscreen(ref<owe::Scene>::from_raw_parts(&scene),
                                            node.clone(),
                                            owe::VolumetricDrawKind::Fullscreen,
                                            shadows.clone());
    EXPECT_FLOAT_EQ(scene_test::Capture(owe::SceneFrame {}, fullscreen, O::OriginDensity)[usize(3)],
                    2.0f);
    EXPECT_FLOAT_EQ(
        scene_test::Capture(owe::SceneFrame {}, fullscreen, O::ShadowTransform)[usize(2)], 1.0f);
    EXPECT_FLOAT_EQ(scene_test::Capture(owe::SceneFrame {}, fullscreen, O::Direction)[usize()],
                    1.0f);
    const auto transform = scene_test::Capture(owe::SceneFrame {}, fullscreen, O::LightTransform);
    const Eigen::Matrix4f frustum = Eigen::Map<const Eigen::Matrix4f>(transform.data());
    EXPECT_TRUE((owe::SpotLightViewProjection(*light).cast<float>() * frustum)
                    .isApprox(Eigen::Matrix4f::Identity(), 1e-5f));
    camera->SetLookAt({ 0, 5, 0 }, Eigen::Vector3d::Zero(), Eigen::Vector3d::UnitZ());
    EXPECT_FLOAT_EQ(scene_test::Capture(owe::SceneFrame {}, fullscreen, O::OriginDensity)[usize(3)],
                    0.0f);
    auto parameters       = light->ParametersOwner();
    parameters->radius    = 20;
    parameters->intensity = 4;
    const auto values     = scene_test::Capture(owe::SceneFrame {}, fullscreen, O::Parameters);
    EXPECT_FLOAT_EQ(values[usize()], 19.8f);
    EXPECT_FLOAT_EQ(values[usize(3)], 4.0f);
}

TEST(TextureUniformSource, PublishesUnreducedTextureScale) {
    owe::TextureUniformSource source;
    scene_test::ShapeSink     binding_sink;
    auto                      bindings = rstd::dyn<owe::UniformBindingSink>::from_ref(binding_sink);
    ASSERT_TRUE(source.Describe(bindings.as_mut_ref()).is_ok());
    ASSERT_TRUE(binding_sink.found_texture_reduction);
    EXPECT_EQ(binding_sink.texture_reduction_shape.scalar, owe::UniformScalarType::Float32);
    EXPECT_EQ(binding_sink.texture_reduction_shape.kind, owe::UniformValueKind::Linear);
    EXPECT_EQ(binding_sink.texture_reduction_shape.min_elements, u32(1));
    EXPECT_EQ(binding_sink.texture_reduction_shape.max_elements, u32(1));

    owe::SceneFrame frame;
    auto scale = scene_test::Capture(frame, source, owe::TextureUniformOutput::ReductionScale);
    ASSERT_EQ(scale.size(), usize(1));
    EXPECT_FLOAT_EQ(scale[usize()], 1.0f);
}

TEST(TextureUniformSource, StaticTextureUsesIdentityTransform) {
    owe::SceneFrame                    frame;
    scene_test::StaticTextureResources resources;
    scene_test::UpdateContext          context_impl(frame, resources);
    owe::TextureUniformSource          source;
    scene_test::UniformSink            sink_impl(owe::TextureRotationOutput(0));
    auto context = rstd::dyn<owe::UniformUpdateContext>::from_ref(context_impl);
    auto sink    = rstd::dyn<owe::UniformValueSink>::from_ref(sink_impl);

    auto result = source.Evaluate(context.as_ref(), sink.as_mut_ref());

    ASSERT_TRUE(result.is_ok());
    ASSERT_TRUE(sink_impl.Written());
    const auto& rotation = sink_impl.Value();
    ASSERT_EQ(rotation.size(), usize(4));
    EXPECT_FLOAT_EQ(rotation[usize()], 1.0f);
    EXPECT_FLOAT_EQ(rotation[usize(1)], 0.0f);
    EXPECT_FLOAT_EQ(rotation[usize(2)], 0.0f);
    EXPECT_FLOAT_EQ(rotation[usize(3)], 1.0f);
}

TEST(TextureUniformSource, PublishesSampleTexelExtent) {
    owe::SceneFrame                    frame;
    scene_test::StaticTextureResources resources;
    scene_test::UpdateContext          context_impl(frame, resources);
    owe::TextureUniformSource          source;
    scene_test::UniformSink            sink_impl(owe::TextureTexelOutput(0));
    auto context = rstd::dyn<owe::UniformUpdateContext>::from_ref(context_impl);
    auto sink    = rstd::dyn<owe::UniformValueSink>::from_ref(sink_impl);

    auto result = source.Evaluate(context.as_ref(), sink.as_mut_ref());

    ASSERT_TRUE(result.is_ok());
    ASSERT_TRUE(sink_impl.Written());
    const auto& texel = sink_impl.Value();
    ASSERT_EQ(texel.size(), usize(4));
    EXPECT_FLOAT_EQ(texel[usize()], 1.0f / 512.0f);
    EXPECT_FLOAT_EQ(texel[usize(1)], 1.0f / 512.0f);
    EXPECT_FLOAT_EQ(texel[usize(2)], 512.0f);
    EXPECT_FLOAT_EQ(texel[usize(3)], 512.0f);
}

TEST(AudioResponseDemand, AggregatesLeasesAndHonorsRuntimeGate) {
    owe::AudioResponseDemand demand;
    std::vector<bool>        changes;
    demand.SetCallback([&changes](bool active) {
        changes.push_back(active);
    });
    ASSERT_EQ(changes, (std::vector<bool> { false }));

    auto first  = rstd::Some(demand.Acquire());
    auto second = rstd::Some(demand.Acquire());
    EXPECT_TRUE(demand.Active());
    EXPECT_EQ(changes, (std::vector<bool> { false, true }));
    first = rstd::None();
    EXPECT_TRUE(demand.Active());
    second = rstd::None();
    EXPECT_FALSE(demand.Active());
    EXPECT_EQ(changes, (std::vector<bool> { false, true, false }));

    auto gated = rstd::Some(demand.Acquire());
    demand.SetEnabled(false);
    demand.SetEnabled(true);
    gated = rstd::None();
    EXPECT_EQ(changes, (std::vector<bool> { false, true, false, true, false, true, false }));
}

TEST(AudioResponseDemand, ReconcilesLeaseOwnerReplacementAtomically) {
    owe::AudioResponseDemand demand;
    std::vector<bool>        changes;
    demand.SetCallback([&changes](bool active) {
        changes.push_back(active);
    });

    auto lease = rstd::Some(demand.Acquire());
    ASSERT_EQ(changes, (std::vector<bool> { false, true }));
    {
        auto reconciliation = demand.BeginReconciliation();
        lease               = rstd::None();
        lease               = rstd::Some(demand.Acquire());
        EXPECT_TRUE(demand.Active());
    }
    EXPECT_EQ(changes, (std::vector<bool> { false, true }));

    {
        auto outer = demand.BeginReconciliation();
        {
            auto inner = demand.BeginReconciliation();
            lease      = rstd::None();
        }
        EXPECT_FALSE(demand.Active());
        EXPECT_EQ(changes, (std::vector<bool> { false, true }));
    }
    EXPECT_EQ(changes, (std::vector<bool> { false, true, false }));

    {
        auto reconciliation = demand.BeginReconciliation();
        lease               = rstd::Some(demand.Acquire());
    }
    EXPECT_EQ(changes, (std::vector<bool> { false, true, false, true }));
}

TEST(SceneAudioAverage, SharesAtomicStateWithStreamOwner) {
    owe::Scene scene;
    auto       stream_owner = scene.AudioAverageHandle();

    stream_owner->Store(usize(3), f32(0.75f));

    EXPECT_FLOAT_EQ(scene.AudioAverage(usize(3)).to_primitive(), 0.75f);
}

TEST(SceneParserSoundScript, UserPropertyCanStartSilentSoundFromVolumeField) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {},
            "objects": [
                {
                    "id": 1,
                    "name": "BGM Controller",
                    "sound": ["sounds/controller.mp3"],
                    "startsilent": true,
                    "volume": {
                        "value": 0.7,
                        "script": "export function applyUserProperties(properties) { if (properties.song_selection) thisScene.getLayer('BGM Target').play(); } export function update(value) { return value * 0.5; }"
                    }
                },
                {
                    "id": 2,
                    "name": "BGM Target",
                    "sound": ["sounds/target.mp3"],
                    "startsilent": true,
                    "volume": 0.7
                }
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());

    owe::fs::VFS                vfs;
    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "sound-script"_str,
        ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(parsed.is_ok());

    auto scene      = rstd::move(parsed).unwrap();
    auto controller = scene.scene->RootMut()->FindByName("BGM Controller"_str);
    auto target     = scene.scene->RootMut()->FindByName("BGM Target"_str);
    ASSERT_NE(controller, nullptr);
    ASSERT_NE(target, nullptr);
    EXPECT_FALSE(target->IsPlaying());

    auto property = rstd::json::from_str(R"({"type":"combo","value":"0"})"_str).unwrap();
    owe::script::SetSceneUserProperty(*scene.scene, "song_selection"_str, property);
    EXPECT_TRUE(target->IsPlaying());

    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    EXPECT_FLOAT_EQ(controller->Volume(), 0.35f);
}

TEST(SceneParserBindings, OwnsKeysAndNamesAfterDocumentDestruction) {
    auto document = owe::wpscene::ParseSceneDocumentJson(R"({
        "camera":{},
        "general":{
            "clearcolor":{"value":"0 0 0","user":"background"},
            "cameraparallaxamount":{"value":0.5,"user":"amount"},
            "camerashakeamplitude":{"value":0.5,"user":"shake"}
        },
        "objects":[
            {"id":1,"name":"parent","visible":{"value":false,"user":"enabled"}},
            {"id":2,"name":"child","parent":1,"text":""}
        ]
    })"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    owe::fs::VFS                vfs;
    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "binding-lifetime"_str,
        ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(parsed.is_ok());
    auto scene  = rstd::move(parsed).unwrap();
    document    = None();
    auto parent = scene.scene->RootMut()->FindByName("parent"_str);
    auto child  = scene.scene->RootMut()->FindByName("child"_str);
    ASSERT_NE(parent, nullptr);
    ASSERT_NE(child, nullptr);
    EXPECT_EQ(parent->VisibleUserBinding().key, "enabled"_str);
    EXPECT_FALSE(parent->Visible());
    EXPECT_EQ(scene.scene->ClearColorUserKey(), "background"_str);
    auto value = owe::ParseJson("0.75"_str).unwrap();
    EXPECT_TRUE(scene.scene->ApplyUserPropertyBindings("amount"_str, value));
    EXPECT_TRUE(scene.scene->ApplyUserPropertyBindings("shake"_str, value));
    EXPECT_FALSE(scene.scene->ApplyUserPropertyBindings("missing"_str, value));
    scene.scene->ApplyUserNodeVisibilityBindings("enabled"_str,
                                                 owe::ParseJson("true"_str).unwrap());
    EXPECT_TRUE(parent->Visible());
}

namespace
{
void CheckScriptMusicSelector(ref<str> initial_selection) {
    // Reduced from workshop 3672671570: the selector script lives on a
    // container whose visibility condition only matches the default track.
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {}, "general": {},
            "objects": [
                {
                    "id": 1, "name": "Music selector",
                    "visible": {
                        "value": true,
                        "user": {"name": "bgmselect", "condition": "0"},
                        "script": "const tracks = {'0': 'First', '1': 'Second'}; export function applyUserProperties(changed) { if ('bgmselect' in changed) Object.keys(tracks).forEach(value => { const track = thisScene.getLayer(tracks[value]); if (changed.bgmselect === value) track.play(); else track.stop(); }); }"
                    }
                },
                {"id": 2, "parent": 1, "name": "First", "sound": ["sounds/first.mp3"]},
                {"id": 3, "parent": 1, "name": "Second", "sound": ["sounds/second.mp3"]}
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    auto schema     = owe::ParseJson(R"({
        "type":"combo", "value":"0",
        "options":[{"value":"0"},{"value":"1"},{"value":"2"}]
    })"_str)
                          .unwrap();
    auto property   = initial_selection == "0"_str
                          ? schema.clone()
                          : owe::MergeUserPropertyDescriptor(
                                schema, owe::MakeUserPropertyWirePatch(initial_selection));
    auto properties = rstd::json::Map::make();
    properties.insert(String::make("bgmselect"_str), property.clone());

    owe::fs::VFS                vfs;
    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "script-music-selector"_str,
        ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)),
        owe::SceneParseOptions {
            .user_properties =
                Some(ref<rstd::json::Map>::from_raw_parts(rstd::addressof(properties))),
        });
    ASSERT_TRUE(parsed.is_ok());
    auto scene  = rstd::move(parsed).unwrap();
    auto first  = scene.scene->RootMut()->FindByName("First"_str);
    auto second = scene.scene->RootMut()->FindByName("Second"_str);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    ASSERT_TRUE(first->SoundControl().is_some());
    ASSERT_TRUE(second->SoundControl().is_some());
    EXPECT_EQ(first->IsPlaying(), initial_selection == "0"_str);
    EXPECT_EQ(second->IsPlaying(), initial_selection == "1"_str);

    owe::SceneUserPropertyApplier::ApplyInitialBindings(*scene.scene, properties);
    EXPECT_EQ(first->IsPlaying(), initial_selection == "0"_str);
    EXPECT_EQ(second->IsPlaying(), initial_selection == "1"_str);
    for (auto selection : { "1"_str, "2"_str, "0"_str, "1"_str }) {
        property =
            owe::MergeUserPropertyDescriptor(property, owe::MakeUserPropertyWirePatch(selection));
        owe::SceneUserPropertyApplier::Apply(*scene.scene, "bgmselect"_str, property);
        owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
        EXPECT_EQ(first->IsPlaying(), selection == "0"_str);
        EXPECT_EQ(second->IsPlaying(), selection == "1"_str);
    }
}
} // namespace

TEST(SceneParserSoundScript, MusicSelectorSwitchesTracksAndBackFromNone) {
    CheckScriptMusicSelector("0"_str);
}

TEST(SceneParserSoundScript, MusicSelectorRestoresNonDefaultAndNoneSelections) {
    CheckScriptMusicSelector("1"_str);
    CheckScriptMusicSelector("2"_str);
}

TEST(SceneParserScript, FractionSliderPreservesAuthoredValue) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {},
            "objects": [{
                "id": 1,
                "name": "Clock Group",
                "scale": {
                    "script": "export var scriptProperties = createScriptProperties().addSlider({name: 'clock_size', value: 0.4, min: 0, max: 1}).finish(); export function update(value) { value.x = scriptProperties.clock_size / 10000; value.y = scriptProperties.clock_size / 10000; return value; }",
                    "scriptproperties": {
                        "clock_size": {"user": "clocksize", "value": 0.4}
                    },
                    "value": "0.00004 0.00004 0.00004"
                }
            }]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());

    auto user_properties = rstd::json::Map::make();
    user_properties.insert(
        String::make("clocksize"_str),
        owe::ParseJson(R"({"type":"slider","fraction":true,"value":0.4})"_str).unwrap());

    owe::fs::VFS                vfs;
    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "fraction-slider-scale"_str,
        ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)),
        owe::SceneParseOptions {
            .user_properties =
                Some(ref<rstd::json::Map>::from_raw_parts(rstd::addressof(user_properties))),
        });
    ASSERT_TRUE(parsed.is_ok());

    auto scene = rstd::move(parsed).unwrap();
    auto group = scene.scene->RootMut()->FindByName("Clock Group"_str);
    ASSERT_NE(group, nullptr);

    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    EXPECT_FLOAT_EQ(group->Scale().x(), 0.00004f);
    EXPECT_FLOAT_EQ(group->Scale().y(), 0.00004f);
}

TEST(SceneParserScript, DynamicObjectsUseSceneIdentity) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {},
            "objects": [
                {
                    "id": 90,
                    "name": "Controller",
                    "visible": {
                        "value": true,
                        "script": "let created; export function init(value) { created = thisScene.createLayer({size: '2 2'}); created.visible = false; return value; } export function update(value) { return value; }"
                    }
                },
                {"id": 7, "name": "Low"}
            ]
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
        "dynamic-object-id"_str,
        ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(parsed.is_ok());

    auto scene      = rstd::move(parsed).unwrap();
    auto controller = scene.scene->RootMut()->FindByName("Controller"_str);
    auto dynamic    = scene.scene->RootMut()->FindByName("__createLayer"_str);
    ASSERT_NE(controller, nullptr);
    ASSERT_NE(dynamic, nullptr);
    EXPECT_TRUE(dynamic->Identity().Valid());
    EXPECT_NE(dynamic->Identity().index, controller->Identity().index);
    EXPECT_TRUE(dynamic->WallpaperIdentity().is_none());
    EXPECT_EQ(dynamic->ID(), i32(-1));
    EXPECT_FALSE(dynamic->Visible());
    EXPECT_TRUE(scene.scene->ConsumeRenderGraphDirty());

    EXPECT_TRUE(scene.scene->SetNodeVisible(*dynamic, true));
    EXPECT_TRUE(scene.scene->SetNodeVisible(*dynamic, false));
    EXPECT_FALSE(scene.scene->ConsumeRenderGraphDirty());

    EXPECT_TRUE(scene.scene->SetNodeVisible(*dynamic, true));
    EXPECT_TRUE(scene.scene->ConsumeRenderGraphDirty());
}

TEST(SceneParserText, EmptyStaticTextPreservesLayerHierarchy) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {},
            "objects": [
                {
                    "id": 1,
                    "name": "Empty Text Parent",
                    "text": "",
                    "origin": [100, 200, 0],
                    "scale": [2, 3, 1],
                    "size": [400, 300]
                },
                {
                    "id": 2,
                    "name": "Authored Child",
                    "parent": 1,
                    "origin": [10, 20, 0]
                }
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());

    owe::fs::VFS                vfs;
    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "empty-text-parent"_str,
        ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(parsed.is_ok());

    auto scene  = rstd::move(parsed).unwrap();
    auto parent = scene.scene->RootMut()->FindByName("Empty Text Parent"_str);
    auto child  = scene.scene->RootMut()->FindByName("Authored Child"_str);
    ASSERT_NE(parent, nullptr);
    ASSERT_NE(child, nullptr);
    EXPECT_EQ(child->Parent(), parent);
}

TEST(SceneParserText, ScriptSceneExposesTextWritesWithoutSourceInspection) {
    auto document = owe::wpscene::ParseSceneDocumentJson(
        R"JSON({
            "camera": {},
            "general": {},
            "objects": [
                {
                    "id": 1,
                    "name": "Controller",
                    "text": "controller",
                    "font": "systemfont_arial",
                    "visible": {
                        "value": false,
                        "script": "let target; export function init(value) { target = thisScene['get' + 'Layer']('Value'); return value; } export function update(value) { target['te' + 'xt'] = '31'; return value; }"
                    }
                },
                {
                    "id": 2,
                    "name": "Value",
                    "text": "00",
                    "font": "systemfont_arial"
                }
            ]
        })JSON"_str,
        owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());

    owe::fs::VFS                vfs;
    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed = parser.Parse(
        "runtime-text-write"_str,
        ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
        mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
        mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
    ASSERT_TRUE(parsed.is_ok());

    auto scene = rstd::move(parsed).unwrap();
    auto value = scene.scene->RootMut()->FindByName("Value"_str);
    ASSERT_NE(value, nullptr);
    ASSERT_NE(value->Mesh(), nullptr);
    value->Mesh()->ConsumeDirtyFlags();

    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    EXPECT_NE(value->Mesh()->DirtyFlags(), owe::SceneMeshDirtyNone);
}

TEST(SceneParserText, AlignmentDoesNotMoveChildFrames) {
    for (auto blend_mode : { "0"_str, "11"_str }) {
        auto document = owe::wpscene::ParseSceneDocumentJson(
            R"JSON({
                "camera": {},
                "general": {"orthogonalprojection": {"width": 1920, "height": 1080}},
                "objects": [
                    {"id": 1, "name": "Parent",
                     "text": {"value": "12:34", "user": "caption"},
                     "font": "systemfont_DejaVu Sans", "pointsize": 12,
                     "horizontalalign": "right", "verticalalign": "top",
                     "origin": {"value": "1000 600 0", "script": "export function update() { return new Vec3(1200, 700, 0); }"},
                     "scale": {"value": "2 3 1", "script": "export function update() { return new Vec3(4, 5, 1); }"},
                     "visible": {"value": true, "script": "export function update(value) { thisLayer.pointsize = 24; thisLayer.horizontalalign = 'left'; thisLayer.verticalalign = 'bottom'; return value; }"}},
                    {"id": 2, "name": "Child", "parent": 1, "text": "12:34",
                     "font": "systemfont_DejaVu Sans", "pointsize": 12,
                     "horizontalalign": "right", "verticalalign": "top",
                     "origin": "-3 4 0"}
                ]
            })JSON"_str,
            owe::wpscene::kSceneVersionUnknown);
        ASSERT_TRUE(document.is_some());
        for (auto& object : document->objects) {
            object.authored.as_object_mut().unwrap()->insert("colorBlendMode"_Str,
                                                             owe::ParseJson(blend_mode).unwrap());
        }
        auto assets = owe::fs::make_physical_fs(
            owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
        ASSERT_TRUE(assets.is_ok());
        owe::fs::VFS vfs;
        ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()).is_ok());
        wavsen::audio::SoundManager sound_manager;
        owe::SceneParser            parser;
        auto                        parsed = parser.Parse(
            "text-parent-alignment"_str,
            ref<owe::wpscene::SceneDocument>::from_raw_parts(rstd::addressof(*document)),
            mut_ref<owe::fs::VFS>::from_raw_parts(rstd::addressof(vfs)),
            mut_ref<wavsen::audio::SoundManager>::from_raw_parts(rstd::addressof(sound_manager)));
        ASSERT_TRUE(parsed.is_ok());
        auto  scene  = rstd::move(parsed).unwrap();
        auto* parent = scene.scene->RootMut()->FindByName("Parent"_str);
        auto* child  = scene.scene->RootMut()->FindByName("Child"_str);
        ASSERT_NE(parent, nullptr);
        ASSERT_NE(child, nullptr);
        EXPECT_EQ(child->Parent(), parent);
        EXPECT_TRUE(parent->Translate().isApprox(Eigen::Vector3f(1000, 600, 0)));
        child->UpdateTrans();
        EXPECT_NEAR(child->ModelTrans()(0, 3), 994.0, 1e-5);
        EXPECT_NEAR(child->ModelTrans()(1, 3), 612.0, 1e-5);
        const Eigen::Matrix4d initial_anchor = parent->GeometryTransform();
        EXPECT_LT(initial_anchor(0, 3), 0.0);
        EXPECT_LT(initial_anchor(1, 3), 0.0);
        EXPECT_TRUE(child->GeometryTransform().isApprox(initial_anchor));

        auto caption = owe::ParseJson(R"({"value":"12:3456789"})"_str).unwrap();
        ASSERT_TRUE(scene.scene->ApplyUserTextBindings("caption"_str, caption));
        EXPECT_LT(parent->GeometryTransform()(0, 3), initial_anchor(0, 3));
        EXPECT_TRUE(child->GeometryTransform().isApprox(initial_anchor));
        child->UpdateTrans();
        EXPECT_NEAR(child->ModelTrans()(0, 3), 994.0, 1e-5);
        EXPECT_NEAR(child->ModelTrans()(1, 3), 612.0, 1e-5);
        EXPECT_EQ(scene.scene->RemoveNodeUserBindings(parent->Identity()), usize(1));
        EXPECT_FALSE(scene.scene->ApplyUserTextBindings("caption"_str, caption));

        owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
        EXPECT_TRUE(parent->Translate().isApprox(Eigen::Vector3f(1200, 700, 0)));
        EXPECT_TRUE(parent->Scale().isApprox(Eigen::Vector3f(4, 5, 1)));
        EXPECT_GT(parent->GeometryTransform()(0, 3), -initial_anchor(0, 3));
        EXPECT_GT(parent->GeometryTransform()(1, 3), -initial_anchor(1, 3));
        child->UpdateTrans();
        EXPECT_NEAR(child->ModelTrans()(0, 3), 1188.0, 1e-5);
        EXPECT_NEAR(child->ModelTrans()(1, 3), 720.0, 1e-5);

        parent->SetRotation({ 0.0f, 0.0f, f32::consts::FRAC_PI_2.to_primitive() });
        child->UpdateTrans();
        EXPECT_NEAR(child->ModelTrans()(0, 3), 1180.0, 1e-4);
        EXPECT_NEAR(child->ModelTrans()(1, 3), 688.0, 1e-4);
        const Eigen::Matrix4d draw = parent->ModelTrans() * parent->GeometryTransform();
        EXPECT_NEAR(draw(0, 3), 1200.0 - 5.0 * parent->GeometryTransform()(1, 3), 1e-3);
        EXPECT_NEAR(draw(1, 3), 700.0 + 4.0 * parent->GeometryTransform()(0, 3), 1e-3);
    }
}

TEST(SceneParserText, VerticalAlignmentUsesAscentBoundsAt300Dpi) {
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection":{"width":1920,"height":1080}},
        "objects": [
            {"id":1,"name":"Top","text":{"value":"02","user":"caption"},
             "font":"systemfont_DejaVu Sans","pointsize":24,"verticalalign":"top"},
            {"id":2,"name":"Center","text":{"value":"02","user":"caption"},
             "font":"systemfont_DejaVu Sans","pointsize":24,"verticalalign":"center"},
            {"id":3,"name":"Bottom","text":{"value":"02","user":"caption"},
             "font":"systemfont_DejaVu Sans","pointsize":24,"verticalalign":"bottom"},
            {"id":4,"name":"Offscreen","text":{"value":"02","user":"caption"},
             "font":"systemfont_DejaVu Sans","pointsize":24,"verticalalign":"center",
             "colorBlendMode":11}
        ]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document);
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets);
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()));
    wavsen::audio::SoundManager sound;
    auto                        parsed =
        owe::SceneParser().Parse("text-ascent-alignment"_str,
                                 ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                                 mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                                 mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed);
    owe::text::TextResources resources;
    for (auto json : { R"({"value":"02"})"_str, R"({"value":"Ag\n10"})"_str }) {
        auto property = owe::ParseJson(json).unwrap();
        auto text     = property.get("value"_str).unwrap()->as_str().unwrap();
        ASSERT_TRUE(parsed->scene->ApplyUserTextBindings("caption"_str, property));
        auto layout = resources.Layout({ .text         = text,
                                         .family       = "DejaVu Sans"_str,
                                         .size         = 100,
                                         .line_metrics = vectext::TextLineMetrics::PrimaryFont,
                                         .line_advance = vectext::TextLineAdvance::FontHeight });
        ASSERT_TRUE(layout);
        const auto  bounds  = layout->typographic_bounds();
        const float descent = float(layout->lines().last().unwrap()->descent);
        for (auto name : { "Top"_str, "Center"_str, "Bottom"_str, "Offscreen"_str }) {
            auto node = parsed->scene->RootMut()->FindByName(name);
            ASSERT_NE(node, nullptr);
            double expected = -descent * .5;
            if (name == "Top"_str) expected -= (bounds.height - descent) * .5;
            if (name == "Bottom"_str) expected += (bounds.height - descent) * .5;
            EXPECT_NEAR(node->GeometryTransform()(1, 3), expected, 1e-5);
        }
    }
}

TEST(SceneParserText, SurfaceOriginPreservesGlyphLayoutAcrossUpdates) {
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {"orthogonalprojection":{"width":1920,"height":1080}},
        "objects": [
            {"id":1,"name":"Direct","text":{"value":"02","user":"caption"},
             "font":"systemfont_DejaVu Sans","pointsize":24,"verticalalign":"center"},
            {"id":2,"name":"Effect","text":{"value":"02","user":"caption"},
             "font":"systemfont_DejaVu Sans","pointsize":24,"verticalalign":"center",
             "effects":[{"file":"effects/blur/effect.json"}]},
            {"id":3,"name":"Tight","text":{"value":"02","user":"caption"},
             "font":"systemfont_DejaVu Sans","pointsize":24,"verticalalign":"center",
             "colorBlendMode":11},
            {"id":4,"name":"Copy","text":{"value":"02","user":"caption"},
             "font":"systemfont_DejaVu Sans","pointsize":24,"verticalalign":"center",
             "copybackground":true},
            {"id":5,"name":"Opaque","text":{"value":"02","user":"caption"},
             "font":"systemfont_DejaVu Sans","pointsize":24,"verticalalign":"center",
             "opaquebackground":true}
        ]
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document);
    for (auto& object : document->objects) {
        object.authored.as_object_mut().unwrap()->insert(
            "visible"_Str,
            owe::ParseJson(R"JSON({"value":true,"script":
                "let frame = 0; export function update(v) { frame++; thisLayer.pointsize = frame === 1 ? 36 : 12; thisLayer.verticalalign = frame === 1 ? 'bottom' : 'top'; return v; }"
            })JSON"_str)
                .unwrap());
    }
    auto assets = owe::fs::make_physical_fs(
        owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
    ASSERT_TRUE(assets);
    owe::fs::VFS vfs;
    ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()));
    wavsen::audio::SoundManager sound;
    auto                        parsed =
        owe::SceneParser().Parse("text-surface-origin"_str,
                                 ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                                 mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                                 mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
    ASSERT_TRUE(parsed);
    auto&                    scene = *parsed->scene;
    owe::text::TextResources resources;
    auto                     verify = [&](ref<str> text, double size, ref<str> alignment) {
        SCOPED_TRACE(to_string(text));
        SCOPED_TRACE(size);
        auto       layout = resources
                                .Layout({ .text         = text,
                                          .family       = "DejaVu Sans"_str,
                                          .size         = size,
                                          .line_metrics = vectext::TextLineMetrics::PrimaryFont,
                                          .line_advance = vectext::TextLineAdvance::FontHeight })
                                .unwrap();
        const auto bounds = layout.typographic_bounds();
        double     first_left {}, first_top {}, min_x {}, max_x {}, min_y {}, max_y {};
        bool       first = true;
        for (const auto& glyph : layout.glyphs()) {
            if (! glyph.drawable) continue;
            auto bitmap = layout.fonts()[usize(glyph.font)].rasterize(glyph.glyph, 1).unwrap();
            if (! bitmap.width || ! bitmap.height) continue;
            const double left = glyph.position.x + bitmap.origin.x - bounds.width / 2;
            const double top  = bounds.height / 2 - (glyph.position.y - bounds.y + bitmap.origin.y);
            const double right = left + bitmap.width, bottom = top - bitmap.height;
            if (first) {
                first_left = min_x = left;
                first_top = max_y = top;
                max_x             = right;
                min_y             = bottom;
                first             = false;
            } else {
                min_x = rstd::cmp::min(min_x, left);
                max_x = rstd::cmp::max(max_x, right);
                min_y = rstd::cmp::min(min_y, bottom);
                max_y = rstd::cmp::max(max_y, top);
            }
        }
        ASSERT_FALSE(first);
        const double descent = layout.lines().last().unwrap()->descent;
        double       anchor  = -descent / 2;
        if (alignment == "top"_str) anchor -= (bounds.height - descent) / 2;
        if (alignment == "bottom"_str) anchor += (bounds.height - descent) / 2;
        for (auto name : { "Direct"_str, "Effect"_str, "Tight"_str, "Copy"_str, "Opaque"_str }) {
            SCOPED_TRACE(to_string(name));
            auto* node = scene.RootMut()->FindByName(name);
            ASSERT_NE(node, nullptr);
            EXPECT_NEAR(node->GeometryTransform()(1, 3), anchor, 1e-5);
            auto*                                 source = node;
            Option<owe::SceneRef<owe::SceneNode>> source_hold;
            if (name != "Direct"_str) {
                auto key    = scene.NodeResourceKey(node->Identity(), "text_camera"_str);
                auto camera = scene.CameraHandle(key.as_str());
                ASSERT_TRUE(camera);
                source_hold = (**camera).AttachedNodeHandle();
                ASSERT_TRUE(source_hold);
                source = source_hold->as_ptr().as_raw_ptr();
                ASSERT_TRUE(source->HasLayer());
                for (const auto& prefill : source->Layer()->PrefillNodes()) {
                    EXPECT_TRUE(prefill.sceneNode->GeometryTransform().isIdentity());
                    EXPECT_TRUE(prefill.sceneNode->Translate().isZero());
                }
            }
            ASSERT_NE(source->Mesh(), nullptr);
            const auto&  vertices = source->Mesh()->GetVertexArray(usize());
            const auto   base = name == "Opaque"_str ? vertices.OneSize().to_primitive() * 4 : 0;
            const double offset_x = name == "Tight"_str ? (min_x + max_x) / 2 : 0;
            const double offset_y = name == "Tight"_str ? (min_y + max_y) / 2 : 0;
            EXPECT_NEAR(vertices.Data()[base], first_left - offset_x, 1e-4);
            EXPECT_NEAR(vertices.Data()[base + 1], first_top - offset_y, 1e-4);
        }
    };
    verify("02"_str, 100, "center"_str);
    auto caption = owe::ParseJson(R"({"value":"Ag\n10"})"_str).unwrap();
    ASSERT_TRUE(scene.ApplyUserTextBindings("caption"_str, caption));
    owe::script::TickSceneScripts(scene, owe::script::FrameInputs {});
    verify("Ag\n10"_str, 150, "bottom"_str);
    caption = owe::ParseJson(R"({"value":"g"})"_str).unwrap();
    ASSERT_TRUE(scene.ApplyUserTextBindings("caption"_str, caption));
    owe::script::TickSceneScripts(scene, owe::script::FrameInputs {});
    verify("g"_str, 50, "top"_str);
}

TEST(SceneParserText, LinkedSurfaceResizesAllTargetsAcrossUpdates) {
    for (bool effect : { false, true }) {
        SCOPED_TRACE(effect);
        auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
            "camera":{},"general":{"orthogonalprojection":{"width":1920,"height":1080}},
            "objects":[
                {"id":1,"name":"Source","text":{"value":"02","user":"caption"},
                 "font":"systemfont_DejaVu Sans","pointsize":24,"size":"8 8",
                 "padding":{"value":"1 2","script":"let frame=0; export function update(v){ return ++frame === 1 ? new Vec2(5,7) : new Vec2(1,2); }"},
                 "visible":{"value":true,"script":"let frame=0; export function update(v){ thisLayer.pointsize = ++frame === 1 ? 36 : 12; return v; }"}},
                {"id":2,"name":"Consumer","image":"models/util/solidlayer.json","size":"32 32","dependencies":[1]}
            ]
        })JSON"_str,
                                                             owe::wpscene::kSceneVersionUnknown);
        ASSERT_TRUE(document);
        if (effect) {
            document->objects[usize()].authored.as_object_mut().unwrap()->insert(
                "effects"_Str,
                owe::ParseJson(R"([{"file":"effects/blur/effect.json"}])"_str).unwrap());
        }
        auto assets = owe::fs::make_physical_fs(
            owe::fs::Path(rstd::cppstd::as_str(WAYWALLEN_ASSETS_DIR).unwrap()));
        ASSERT_TRUE(assets);
        owe::fs::VFS vfs;
        ASSERT_TRUE(vfs.mount("/assets"_str, rstd::move(assets).unwrap()));
        wavsen::audio::SoundManager sound;
        auto                        parsed =
            owe::SceneParser().Parse("linked-text-surface"_str,
                                     ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                                     mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound));
        ASSERT_TRUE(parsed);
        auto&      scene  = *parsed->scene;
        const auto link   = owe::WallpaperLayerId { .value = i32(1) };
        auto*      source = scene.RegisteredLayerLinkSource(link);
        ASSERT_NE(source, nullptr);
        auto  identity = source->Identity();
        auto* node     = scene.RootMut()->FindByName("Source"_str);
        ASSERT_NE(node, nullptr);
        auto* consumer = scene.RootMut()->FindByName("Consumer"_str);
        ASSERT_NE(consumer, nullptr);
        ASSERT_NE(consumer->Mesh(), nullptr);
        ASSERT_NE(consumer->Mesh()->Material(), nullptr);
        auto link_key = scene.EnsureLinkRenderTarget(link, *source);
        (void)scene.SetMaterialTextureSlot(*consumer->Mesh()->Material(), u32(), link_key.as_str());
        auto verify = [&](ref<str> text, double size, array<float, 2> padding) {
            SCOPED_TRACE(to_string(text));
            auto                       resources = owe::SceneRef<owe::text::TextResources>::make();
            auto                       mesh      = owe::SceneRef<owe::SceneMesh>::make();
            owe::text::TextLayoutStyle style;
            style.mesh_origin = owe::text::TextMeshOrigin::Layout;
            style.padding     = padding;
            owe::text::TextLayouter reference(resources.clone(),
                                              { .family = "DejaVu Sans"_Str, .size = size },
                                              mesh.clone(),
                                              rstd::move(style),
                                              64);
            ASSERT_TRUE(reference.SetText(text).is_ok());
            auto geometry = owe::text::ResolveTextGeometry({ .frame_width   = 8,
                                                             .frame_height  = 8,
                                                             .dynamic       = true,
                                                             .has_effect    = effect,
                                                             .linked_source = true },
                                                           reference.Metrics());
            auto width =
                i32(static_cast<rstd::int32_t>(f32(geometry.rt_width).ceil().to_primitive()));
            auto height =
                i32(static_cast<rstd::int32_t>(f32(geometry.rt_height).ceil().to_primitive()));
            auto check = [&](ref<str> key) {
                auto target = scene.RenderTarget(key);
                ASSERT_TRUE(target);
                EXPECT_EQ((**target).width, width);
                EXPECT_EQ((**target).height, height);
            };
            check(scene.EnsureLinkRenderTarget(link, *source).as_str());
            check(scene.NodeResourceKey(node->Identity(), "text_composite"_str).as_str());
            if (effect)
                check(scene.NodeResourceKey(node->Identity(), "text_effect_final"_str).as_str());
            auto camera = scene.CameraHandle(source->Camera());
            ASSERT_TRUE(camera);
            EXPECT_DOUBLE_EQ((**camera).Width(), width.to_primitive());
            EXPECT_DOUBLE_EQ((**camera).Height(), height.to_primitive());
            EXPECT_EQ(scene.RegisteredLayerLinkSourceId(link).unwrap(), identity);
            auto  snapshot  = owe::ExtractRenderSceneSnapshot(scene);
            auto* published = snapshot.linkSource(link);
            ASSERT_NE(published, nullptr);
            auto* descriptor = snapshot.renderTargetDesc(published->render_target);
            ASSERT_NE(descriptor, nullptr);
            EXPECT_EQ(descriptor->desc.width, width);
            EXPECT_EQ(descriptor->desc.height, height);
            auto* actual = source->Mesh();
            ASSERT_NE(actual, nullptr);
            const auto& vertices = actual->GetVertexArray(usize());
            auto count  = actual->GetIndexArray(usize()).RenderDataCount().to_primitive() / 6 * 4;
            auto stride = vertices.OneSize().to_primitive();
            for (rstd::size_t i = 0; i < count; ++i) {
                EXPECT_GE(vertices.Data()[i * stride],
                          -width.to_primitive() / 2.f + padding[usize()] - 1e-4f);
                EXPECT_LE(vertices.Data()[i * stride],
                          width.to_primitive() / 2.f - padding[usize()] + 1e-4f);
                EXPECT_GE(vertices.Data()[i * stride + 1],
                          -height.to_primitive() / 2.f + padding[usize(1)] - 1e-4f);
                EXPECT_LE(vertices.Data()[i * stride + 1],
                          height.to_primitive() / 2.f - padding[usize(1)] + 1e-4f);
            }
        };
        verify("02"_str, 100, { 1.f, 2.f });
        auto caption = owe::ParseJson(R"({"value":"Ag\n10"})"_str).unwrap();
        ASSERT_TRUE(scene.ApplyUserTextBindings("caption"_str, caption));
        owe::script::TickSceneScripts(scene, owe::script::FrameInputs {});
        verify("Ag\n10"_str, 150, { 5.f, 7.f });
        caption = owe::ParseJson(R"({"value":"g"})"_str).unwrap();
        ASSERT_TRUE(scene.ApplyUserTextBindings("caption"_str, caption));
        owe::script::TickSceneScripts(scene, owe::script::FrameInputs {});
        verify("g"_str, 50, { 1.f, 2.f });
    }
}

TEST(SceneUserTextBinding, AppliesDescriptorPayloadToMatchingBindings) {
    owe::Scene  scene;
    std::string first;
    std::string second;
    scene.RegisterUserTextBinding(String::make("title"_str),
                                  Box<dyn<FnMut<void(ref<str>)>>>::make([&](ref<str> value) {
                                      first = to_string(value);
                                  }));
    scene.RegisterUserTextBinding(String::make("title"_str),
                                  Box<dyn<FnMut<void(ref<str>)>>>::make([&](ref<str> value) {
                                      second = to_string(value);
                                  }));

    auto property = owe::ParseJson(R"({"type":"textinput","value":"updated"})"_str).unwrap();
    EXPECT_TRUE(scene.ApplyUserTextBindings("title"_str, property));
    EXPECT_EQ(first, "updated");
    EXPECT_EQ(second, "updated");
    EXPECT_FALSE(scene.ApplyUserTextBindings("other"_str, property));
}

TEST(SceneUserTextBinding, AppliesEmptyString) {
    owe::Scene  scene;
    std::string value = "default";
    scene.RegisterUserTextBinding(String::make("title"_str),
                                  Box<dyn<FnMut<void(ref<str>)>>>::make([&](ref<str> next) {
                                      value = to_string(next);
                                  }));

    auto property = owe::ParseJson(R"({"type":"textinput","value":""})"_str).unwrap();
    EXPECT_TRUE(scene.ApplyUserTextBindings("title"_str, property));
    EXPECT_TRUE(value.empty());
}

TEST(SceneUserPropertyBinding, AppliesJsonPayloadToOwnedCallback) {
    owe::Scene scene;
    bool       called = false;
    scene.RegisterUserPropertyBinding(
        String::make("camera"_str),
        Box<dyn<FnMut<void(ref<owe::Json>)>>>::make([&](ref<owe::Json> property) {
            called = property->is_object();
        }));

    auto property = owe::ParseJson(R"({"value":true})"_str).unwrap();
    EXPECT_TRUE(scene.ApplyUserPropertyBindings("camera"_str, property));
    EXPECT_TRUE(called);
    EXPECT_FALSE(scene.ApplyUserPropertyBindings("other"_str, property));
}

TEST(SceneUserPropertyBinding, RemovesOnlyBindingsOwnedByNode) {
    owe::Scene scene;
    auto       first        = owe::SceneRef<owe::SceneNode>::make();
    auto       second       = owe::SceneRef<owe::SceneNode>::make();
    auto       first_id     = scene.RegisterNode(*first);
    auto       second_id    = scene.RegisterNode(*second);
    int        first_calls  = 0;
    int        second_calls = 0;
    int        global_calls = 0;
    scene.RegisterUserTextBinding("title"_Str,
                                  Box<dyn<FnMut<void(ref<str>)>>>::make([&](ref<str>) {
                                      ++first_calls;
                                  }),
                                  first_id);
    scene.RegisterUserTextBinding("title"_Str,
                                  Box<dyn<FnMut<void(ref<str>)>>>::make([&](ref<str>) {
                                      ++second_calls;
                                  }),
                                  second_id);
    scene.RegisterUserTextBinding("title"_Str, Box<dyn<FnMut<void(ref<str>)>>>::make([&](ref<str>) {
                                      ++global_calls;
                                  }));
    scene.RegisterUserPropertyBinding(
        "other"_Str,
        Box<dyn<FnMut<void(ref<owe::Json>)>>>::make([&](ref<owe::Json>) {
            ++first_calls;
        }),
        first_id);
    EXPECT_EQ(scene.RemoveNodeUserBindings(first_id), usize(2));
    EXPECT_EQ(scene.RemoveNodeUserBindings(first_id), usize());
    auto value = owe::ParseJson(R"({"value":"updated"})"_str).unwrap();
    EXPECT_TRUE(scene.ApplyUserTextBindings("title"_str, value));
    EXPECT_FALSE(scene.ApplyUserPropertyBindings("other"_str, value));
    EXPECT_EQ(first_calls, 0);
    EXPECT_EQ(second_calls, 1);
    EXPECT_EQ(global_calls, 1);
}

TEST(SceneUserPropertyBinding, DispatchHandlesReentrantRemovalAndRegistration) {
    owe::Scene scene;
    auto       node    = owe::SceneRef<owe::SceneNode>::make();
    auto       owner   = scene.RegisterNode(*node);
    int        first   = 0;
    int        removed = 0;
    int        added   = 0;
    scene.RegisterUserPropertyBinding(
        "setting"_Str,
        Box<dyn<FnMut<void(ref<owe::Json>)>>>::make([&](ref<owe::Json>) {
            ++first;
            EXPECT_EQ(scene.RemoveNodeUserBindings(owner), usize(2));
            scene.RegisterUserPropertyBinding(
                "setting"_Str, Box<dyn<FnMut<void(ref<owe::Json>)>>>::make([&](ref<owe::Json>) {
                    ++added;
                }));
        }),
        owner);
    scene.RegisterUserPropertyBinding(
        "setting"_Str,
        Box<dyn<FnMut<void(ref<owe::Json>)>>>::make([&](ref<owe::Json>) {
            ++removed;
        }),
        owner);
    auto value = owe::ParseJson(R"({"value":true})"_str).unwrap();
    EXPECT_TRUE(scene.ApplyUserPropertyBindings("setting"_str, value));
    EXPECT_EQ(first, 1);
    EXPECT_EQ(removed, 0);
    EXPECT_EQ(added, 0);
    EXPECT_TRUE(scene.ApplyUserPropertyBindings("setting"_str, value));
    EXPECT_EQ(added, 1);
}

TEST(SceneTransformUpdater, ReceivesRuntimeElapsedTime) {
    owe::Scene scene;
    f64        observed;
    scene.RegisterTransformUpdater(Box<dyn<FnMut<void(f64)>>>::make([&](f64 elapsed) {
        observed = elapsed;
    }));

    scene.PassFrameTime(0.25);
    scene.TickTransformUpdaters();
    EXPECT_DOUBLE_EQ(observed.to_primitive(), 0.25);
}

TEST(TextUniformSource, OwnsTextProjectionOutputs) {
    owe::Scene scene;
    auto       node   = owe::SceneRef<owe::SceneNode>::make();
    auto       camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(1920, 1080, -1.0, 1.0));
    auto state                       = Arc<owe::text::TextUniformState>::make(node.clone());
    state.get_mut().unwrap()->camera = Some(camera.clone());

    owe::text::TextUniformSource source(state.clone());
    auto                         value = scene_test::Capture(
        scene.Runtime().Frame(), source, owe::text::TextUniformOutput::ModelViewProjection);

    EXPECT_EQ(value.size().to_primitive(), 16u);
}

TEST(TextOpacityUniformSource, UsesNodeAlphaForDirectText) {
    auto node = owe::SceneRef<owe::SceneNode>::make();
    node->SetBaseColor(Eigen::Vector3f::Ones(), 0.6f);
    owe::text::TextOpacityUniformSource source(Some(node.clone()));
    auto                                value =
        scene_test::Capture(owe::SceneFrame {}, source, owe::text::TextOpacityOutput::Opacity);
    EXPECT_FLOAT_EQ(value[usize()], 0.6f);

    node->SetUserAlpha(0.0f);
    value = scene_test::Capture(owe::SceneFrame {}, source, owe::text::TextOpacityOutput::Opacity);
    EXPECT_FLOAT_EQ(value[usize()], 0.0f);

    owe::text::TextOpacityUniformSource intermediate(None());
    value = scene_test::Capture(
        owe::SceneFrame {}, intermediate, owe::text::TextOpacityOutput::Opacity);
    EXPECT_FLOAT_EQ(value[usize()], 1.0f);
}

TEST(TextUniformSource, EffectProjectionIncludesGeometryAlignment) {
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(200, 100, -1.0, 1.0));
    auto node  = owe::SceneRef<owe::SceneNode>::make();
    auto layer = owe::SceneRef<owe::SceneNode>::make();
    layer->SetTranslate({ 100, 50, 0 });
    layer->SetScale({ 2, 3, 1 });
    layer->SetGeometryTransform(Eigen::Affine3d(Eigen::Translation3d(-20, -10, 0)).matrix());
    auto state                       = Arc<owe::text::TextUniformState>::make(node.clone());
    state.get_mut().unwrap()->camera = Some(camera.clone());
    state.get_mut().unwrap()->effect_projection =
        Some(owe::SceneRef<owe::text::TextEffectProjectionState>::make(
            owe::text::TextEffectProjectionState { .node = layer.clone(),
                                                   .size = { 40.0f, 20.0f } }));
    owe::text::TextUniformSource source(state.clone());
    auto                         projected = scene_test::Capture(
        owe::SceneFrame {}, source, owe::text::TextUniformOutput::EffectModelViewProjection);
    ASSERT_EQ(projected.size(), usize(16));
    EXPECT_FLOAT_EQ(projected[usize()], 0.4f);
    EXPECT_FLOAT_EQ(projected[usize(5)], 0.6f);
    EXPECT_FLOAT_EQ(projected[usize(12)], 0.6f);
    EXPECT_FLOAT_EQ(projected[usize(13)], 0.4f);

    auto uniform_state =
        owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    auto resolver   = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    auto node_state = owe::SceneRef<owe::UniformNodeState>::make(node.clone(), resolver.clone());
    node_state->effect_projection_node = Some(layer.clone());
    node_state->effect_projection_size = { 40.0f, 20.0f };
    owe::TransformUniformSource transform_source(uniform_state.clone(), node_state.clone());
    auto effect = scene_test::Capture(owe::SceneFrame {},
                                      transform_source,
                                      owe::TransformUniformOutput::EffectModelViewProjection);
    ASSERT_EQ(effect.size(), projected.size());
    for (usize i {}; i < effect.size(); ++i) EXPECT_FLOAT_EQ(effect[i], projected[i]);
    auto model = scene_test::Capture(
        owe::SceneFrame {}, transform_source, owe::TransformUniformOutput::LayerModel);
    ASSERT_EQ(model.size(), usize(16));
    EXPECT_FLOAT_EQ(model[usize(12)], 60.0f);
    EXPECT_FLOAT_EQ(model[usize(13)], 20.0f);
}

TEST(SceneCameraProjection, UsesExplicitProjectionFactories) {
    auto orthographic = owe::SceneCamera::MakeOrthographic(1920.5, 1080.25, -1.0, 1.0);
    EXPECT_FALSE(orthographic.IsPerspective());
    EXPECT_DOUBLE_EQ(orthographic.Width(), 1920.5);
    EXPECT_DOUBLE_EQ(orthographic.Height(), 1080.25);

    auto perspective = owe::SceneCamera::MakePerspective(16.0 / 9.0, 0.01, 1000.0, 45.0);
    EXPECT_TRUE(perspective.IsPerspective());
    EXPECT_DOUBLE_EQ(perspective.Aspect(), 16.0 / 9.0);
    EXPECT_DOUBLE_EQ(perspective.Fov(), 45.0);
}

TEST(SceneCameraProjection, AppliesViewportScaleToOrthographicExtent) {
    owe::Scene scene;
    scene.SetOrtho({ i32(1920), i32(1080) });
    scene.SetViewportScale(f32(1.5f));

    auto extent = scene.OrthographicProjectionExtent();
    EXPECT_DOUBLE_EQ(extent[usize()], 1280.0);
    EXPECT_DOUBLE_EQ(extent[usize(1)], 720.0);

    scene.SetViewportScale(f32());
    extent = scene.OrthographicProjectionExtent();
    EXPECT_DOUBLE_EQ(extent[usize()], 1920.0);
    EXPECT_DOUBLE_EQ(extent[usize(1)], 1080.0);
}

TEST(SceneCameraProjection, FillModePreservesAuthoredFovAcrossCameraAttachment) {
    owe::Scene scene;
    scene.SetOrtho({ i32(1920), i32(1080) });
    auto global = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(1920, 1080, -1.0, 1.0));
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(16.0 / 9.0, 0.01, 10000.0, 50.0));
    auto node = owe::SceneRef<owe::SceneNode>::make();
    scene.RegisterCamera("global"_Str, global.clone());
    scene.RegisterCamera("global_perspective"_Str, camera.clone());
    camera->SetLookAt({ 0, 0, 6 }, { 0, 0, 0 }, Eigen::Vector3d::UnitY());
    scene.UpdateCameraFillMode(u32(1280), u32(720), owe::FillMode::ASPECTCROP);
    EXPECT_DOUBLE_EQ(camera->Fov(), 50.0);
    camera->AttachOwnedNode(node.clone());
    for (int i = 0; i < 3; ++i) {
        scene.UpdateCameraFillMode(u32(1280), u32(720), owe::FillMode::ASPECTCROP);
        EXPECT_DOUBLE_EQ(camera->Fov(), 50.0);
    }

    camera->SetFovPolicy(owe::SceneCameraFovPolicy::OrthographicProjection);
    camera->SetLookAt({ 0, 0, 6 }, { 0, 0, 0 }, Eigen::Vector3d::UnitY());
    scene.UpdateCameraFillMode(u32(1280), u32(720), owe::FillMode::ASPECTCROP);
    EXPECT_NEAR(camera->Fov(), 56.738092586, 0.0001);
    camera->AttachOwnedNode(node.clone());
    camera->SetFov(30.0);
    scene.UpdateCameraFillMode(u32(1280), u32(720), owe::FillMode::ASPECTCROP);
    EXPECT_NEAR(camera->Fov(), 56.738092586, 0.0001);
    auto cloned = owe::SceneCamera(*camera);
    EXPECT_TRUE(cloned.FovPolicy() == owe::SceneCameraFovPolicy::OrthographicProjection);
}

TEST(SceneCameraState, PublishesStableOwnedMatricesAndProjectionChanges) {
    auto       camera = owe::SceneCamera::MakeOrthographic(200, 100, -1, 1);
    const auto first  = camera.CameraSnapshot();
    EXPECT_TRUE(first.view.isIdentity());
    EXPECT_TRUE(first.view_projection.isApprox(first.projection * first.view));
    EXPECT_EQ(camera.CameraSnapshot().revision, first.revision);
    camera.SetWidth(400);
    const auto changed = camera.CameraSnapshot();
    EXPECT_EQ(changed.revision, first.revision + u64(1));
    EXPECT_DOUBLE_EQ(first.projection(0, 0), 0.01);
    EXPECT_DOUBLE_EQ(changed.projection(0, 0), 0.005);
    auto clone = camera;
    clone.SetHeight(50);
    EXPECT_FALSE(clone.CameraSnapshot().projection.isApprox(changed.projection));
    EXPECT_EQ(camera.CameraSnapshot().revision, changed.revision);
    camera.Clone(clone);
    EXPECT_EQ(camera.CameraSnapshot().revision, changed.revision + u64(1));
}

TEST(SceneCameraState, SharedRegistryTracksRuntimeCamerasAndRetainsNodes) {
    owe::Scene scene;
    auto       global =
        owe::SceneRef<owe::SceneCamera>::make(owe::SceneCamera::MakeOrthographic(200, 100, -1, 1));
    scene.RegisterCamera("global"_Str, global.clone());
    ASSERT_TRUE(scene.SetActiveCamera("global"_str));
    auto resolver =
        owe::SceneRef<owe::UniformCameraResolver>::make(global.clone(), scene.CameraRegistry());
    auto updated_global =
        owe::SceneRef<owe::SceneCamera>::make(owe::SceneCamera::MakeOrthographic(300, 150, -1, 1));
    scene.RegisterCamera("global"_Str, updated_global.clone());
    EXPECT_EQ(resolver->Active().as_raw_ptr(), updated_global.as_ptr().as_raw_ptr());
    scene.RegisterCamera("global"_Str, global.clone());
    auto node  = owe::SceneRef<owe::SceneNode>::make();
    auto owner = scene.RegisterNode(*node);
    node->SetCamera("private"_str);
    EXPECT_TRUE(resolver->Resolve(*node).is_none());
    auto                                    weak_node = node.downgrade();
    Option<owe::SceneRef<owe::SceneCamera>> retained;
    {
        auto camera = owe::SceneRef<owe::SceneCamera>::make(
            owe::SceneCamera::MakeOrthographic(80, 40, -1, 1));
        camera->AttachOwnedNode(node.clone());
        retained = Some(camera.clone());
        ASSERT_TRUE(scene.RegisterNodeCamera(owner, "private"_Str, camera.clone()));
        EXPECT_FALSE(scene.RegisterNodeCamera(owner, "global"_Str, camera.clone()));
        ASSERT_TRUE(resolver->Resolve(*node).is_some());
        EXPECT_EQ((*resolver->Resolve(*node)).as_raw_ptr(), camera.as_ptr().as_raw_ptr());
        ASSERT_TRUE(scene.SetActiveCamera("private"_str));
        EXPECT_EQ(resolver->Active().as_raw_ptr(), camera.as_ptr().as_raw_ptr());
        scene.RegisterLinkedCamera("global"_Str, "private"_Str);
        scene.RegisterRenderGroup(owe::WallpaperLayerId { .value = i32(3) }, "private"_Str);
        rstd::array<owe::SceneNodeId, 2> owners { owner, owner };
        EXPECT_EQ(scene.RemoveNodeCameras(owners.as_slice()).len(), usize(1));
        EXPECT_TRUE(resolver->Resolve(*node).is_none());
        EXPECT_TRUE(scene.ActiveCamera().is_none());
        EXPECT_EQ(resolver->Active().as_raw_ptr(), global.as_ptr().as_raw_ptr());
        EXPECT_TRUE(scene.Camera("global"_str).is_some());
        EXPECT_TRUE(scene.RenderGroupCamera(owe::WallpaperLayerId { .value = i32(3) }).is_none());
        auto replacement = owe::SceneRef<owe::SceneCamera>::make(
            owe::SceneCamera::MakeOrthographic(50, 25, -1, 1));
        ASSERT_TRUE(scene.RegisterNodeCamera(owner, "private"_Str, replacement.clone()));
        scene.UpdateLinkedCamera("global"_str);
        EXPECT_DOUBLE_EQ(replacement->Width(), 50.0);
        EXPECT_EQ(scene.RemoveNodeCameras(owners.as_slice()).len(), usize(1));
    }
    node = owe::SceneRef<owe::SceneNode>::make();
    EXPECT_TRUE(static_cast<bool>(weak_node.upgrade()));
    EXPECT_TRUE((*retained)->CameraSnapshot().view.isIdentity());
    retained = None();
    EXPECT_FALSE(static_cast<bool>(weak_node.upgrade()));
}

TEST(SceneCameraState, TracksParentChangesAndPreservesNodeInverse) {
    auto parent = owe::SceneRef<owe::SceneNode>::make();
    auto child  = owe::SceneRef<owe::SceneNode>::make();
    parent->AppendChild(child.clone());
    parent->SetTranslate({ 20, 30, 0 });
    child->SetScale({ 9, 9, 1 });
    auto camera = owe::SceneCamera::MakeOrthographic(200, 100, -1, 1);
    camera.AttatchNode(child.as_ptr());
    const auto first = camera.CameraSnapshot();
    EXPECT_TRUE((first.view * child->ModelTrans()).isIdentity(1e-12));
    parent->SetTranslate({ 40, 30, 0 });
    EXPECT_TRUE(camera.GetPosition().isApprox(Eigen::Vector3d(40, 30, 0)));
    const auto changed = camera.CameraSnapshot();
    EXPECT_EQ(changed.revision, first.revision + u64(1));
    EXPECT_TRUE((changed.view * child->ModelTrans()).isIdentity(1e-12));
    EXPECT_FALSE(first.view.isApprox(changed.view));
    EXPECT_EQ(camera.CameraSnapshot().revision, changed.revision);
}

TEST(SceneCameraState, PreservesSmallInvertibleAttachment) {
    auto node = owe::SceneRef<owe::SceneNode>::make();
    node->SetTranslate({ 0.44792f, -0.09217f, 0.16818f });
    node->SetScale({ 0.00025f, 0.00025f, 0.00025f });
    auto camera = owe::SceneCamera::MakeOrthographic(2560, 1440, -1, 1);
    camera.AttachOwnedNode(node.clone());
    const auto frame = camera.CameraSnapshot();
    EXPECT_TRUE((frame.view * node->ModelTrans()).isIdentity(1e-12));
    EXPECT_TRUE((frame.view_projection * node->ModelTrans()).isApprox(frame.projection, 1e-12));
}

TEST(SceneCameraState, ReattachesNodesWithTheSameWorldRevision) {
    auto first  = owe::SceneRef<owe::SceneNode>::make();
    auto second = owe::SceneRef<owe::SceneNode>::make();
    first->SetTranslate({ 5, 10, 0 });
    second->SetTranslate({ 15, 20, 0 });
    auto camera = owe::SceneCamera::MakeOrthographic(200, 100, -1, 1);
    camera.AttachOwnedNode(first.clone());
    const auto primary    = camera.CameraSnapshot();
    const auto reflection = camera.CameraSnapshot(owe::SceneRenderViewKind::Reflection);

    auto replacement = owe::SceneCamera::MakeOrthographic(200, 100, -1, 1);
    replacement.AttachOwnedNode(second.clone());
    second->UpdateTrans();
    ASSERT_EQ(first->NodeState().WorldRevision(), second->NodeState().WorldRevision());
    camera.Clone(replacement);
    EXPECT_TRUE(camera.GetPosition().isApprox(Eigen::Vector3d(15, 20, 0)));
    EXPECT_TRUE(camera.GetPosition(owe::SceneRenderViewKind::Reflection)
                    .isApprox(Eigen::Vector3d(15, -20, 0)));
    EXPECT_EQ(camera.CameraSnapshot().revision, primary.revision + u64(1));
    EXPECT_EQ(camera.CameraSnapshot(owe::SceneRenderViewKind::Reflection).revision,
              reflection.revision + u64(1));
    EXPECT_TRUE((camera.GetViewMatrix() * second->ModelTrans()).isIdentity(1e-12));
}

TEST(SceneCameraState, ReflectionPreservesUpAndDoesNotReplacePrimary) {
    auto                  camera = owe::SceneCamera::MakePerspective(1.5, 0.1, 1000, 60);
    const Eigen::Vector3d eye(2, 4, 10), center(1, 2, 0), up(0, 1, 0);
    camera.SetLookAt(eye, center, up);
    const auto            primary   = camera.CameraSnapshot();
    const auto            reflected = camera.CameraSnapshot(owe::SceneRenderViewKind::Reflection);
    const Eigen::Vector3d reflected_eye(2, -4, 10), reflected_center(1, -2, 0);
    EXPECT_TRUE(reflected.view.isApprox(Eigen::LookAt(reflected_eye, reflected_center, up)));
    EXPECT_TRUE(primary.view.isApprox(Eigen::LookAt(eye, center, up)));
    EXPECT_TRUE(reflected.projection.isApprox(primary.projection));
    EXPECT_TRUE(reflected.view_projection.isApprox(reflected.projection * reflected.view));
    EXPECT_EQ(camera.CameraSnapshot().revision, primary.revision);
    EXPECT_EQ(camera.CameraSnapshot(owe::SceneRenderViewKind::Reflection).revision,
              reflected.revision);
    camera.SetFov(45);
    EXPECT_EQ(camera.CameraSnapshot().revision, primary.revision + u64(1));
    EXPECT_EQ(camera.CameraSnapshot(owe::SceneRenderViewKind::Reflection).revision,
              reflected.revision + u64(1));
}

TEST(FrameUniformSource, PublishesUpdatedAmbientAndSkylightColors) {
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    owe::FrameUniformSource source(state.clone());
    state->SetAmbientColor({ 0.85f, 0.85f, 0.85f });
    state->SetSkylightColor({ 0.69f, 0.69f, 0.69f });
    auto ambient =
        scene_test::Capture(owe::SceneFrame {}, source, owe::FrameUniformOutput::AmbientColor);
    ASSERT_EQ(ambient.size(), usize(3));
    EXPECT_FLOAT_EQ(ambient[usize()], 0.85f);
    state->SetAmbientColor({ 0.9f, 0.8f, 0.7f });
    state->SetSkylightColor({ 0.7f, 0.6f, 0.5f });
    ambient =
        scene_test::Capture(owe::SceneFrame {}, source, owe::FrameUniformOutput::AmbientColor);
    auto sky =
        scene_test::Capture(owe::SceneFrame {}, source, owe::FrameUniformOutput::SkylightColor);
    ASSERT_EQ(sky.size(), usize(3));
    EXPECT_FLOAT_EQ(ambient[usize()], 0.9f);
    EXPECT_FLOAT_EQ(ambient[usize(2)], 0.7f);
    EXPECT_FLOAT_EQ(sky[usize()], 0.7f);
    EXPECT_FLOAT_EQ(sky[usize(2)], 0.5f);
}

TEST(SceneParserScript, GeneralLightingPublishesFieldScriptResults) {
    auto document = owe::wpscene::ParseSceneDocumentJson(R"JSON({
        "camera": {},
        "general": {
            "ambientcolor": {"value":"0.85 0.85 0.85", "script": "export function update(value) { return new Vec3(0.9, 0.8, 0.7); }"},
            "skylightcolor": {"value":"0.69 0.69 0.69", "script": "export function update(value) { return new Vec3(0.7, 0.6, 0.5); }"},
            "fogdistancecolor": {"value":"0.1 0.2 0.3", "script":"export function update(value) { return new Vec3(0.2, 0.3, 0.4); }"},
            "fogheightcolor": {"value":"0.3 0.2 0.1", "script":"export function update(value) { return new Vec3(0.4, 0.3, 0.2); }"}
        }, "objects": []
    })JSON"_str,
                                                         owe::wpscene::kSceneVersionUnknown);
    ASSERT_TRUE(document.is_some());
    owe::fs::VFS                vfs;
    wavsen::audio::SoundManager sound_manager;
    owe::SceneParser            parser;
    auto                        parsed =
        parser.Parse("general-lighting"_str,
                     ref<owe::wpscene::SceneDocument>::from_raw_parts(&*document),
                     mut_ref<owe::fs::VFS>::from_raw_parts(&vfs),
                     mut_ref<wavsen::audio::SoundManager>::from_raw_parts(&sound_manager));
    ASSERT_TRUE(parsed.is_ok());
    auto scene = rstd::move(parsed).unwrap();
    ASSERT_EQ(scene.scene->GlobalSources().len(), usize(1));
    auto source  = scene.scene->Resolve(scene.scene->GlobalSources()[usize()].source).unwrap();
    auto capture = [&](owe::FrameUniformOutput output) {
        owe::SceneFrame            frame;
        scene_test::EmptyResources resources;
        scene_test::UpdateContext  context_impl(frame, resources);
        scene_test::UniformSink    sink_impl(owe::ToUniformOutput(output));
        auto                       context = dyn<owe::UniformUpdateContext>::from_ref(context_impl);
        auto                       sink    = dyn<owe::UniformValueSink>::from_ref(sink_impl);
        EXPECT_TRUE(source->Evaluate(context.as_ref(), sink.as_mut_ref()).is_ok());
        EXPECT_TRUE(sink_impl.Written());
        return sink_impl.Value();
    };
    EXPECT_FLOAT_EQ(capture(owe::FrameUniformOutput::AmbientColor)[usize()], 0.85f);
    owe::script::TickSceneScripts(*scene.scene, owe::script::FrameInputs {});
    auto ambient = capture(owe::FrameUniformOutput::AmbientColor);
    auto sky     = capture(owe::FrameUniformOutput::SkylightColor);
    ASSERT_EQ(ambient.size(), usize(3));
    ASSERT_EQ(sky.size(), usize(3));
    EXPECT_FLOAT_EQ(ambient[usize()], 0.9f);
    EXPECT_FLOAT_EQ(ambient[usize(2)], 0.7f);
    EXPECT_FLOAT_EQ(sky[usize()], 0.7f);
    EXPECT_FLOAT_EQ(sky[usize(2)], 0.5f);
    auto distance = capture(owe::FrameUniformOutput::FogDistanceColor);
    auto height   = capture(owe::FrameUniformOutput::FogHeightColor);
    EXPECT_FLOAT_EQ(distance[usize()], 0.2f);
    EXPECT_FLOAT_EQ(distance[usize(2)], 0.4f);
    EXPECT_FLOAT_EQ(height[usize()], 0.4f);
    EXPECT_FLOAT_EQ(height[usize(2)], 0.2f);
}

TEST(CameraShake, SamplesThreeAxesAndVectorLengthRoughness) {
    owe::UniformCameraShake shake { true, 3.0f, 0.5f, 0.0f };
    const Eigen::Vector3d   expected(0.162090692, 0.291557827, 0.252441295);
    EXPECT_TRUE(shake.Sample(4.0f, false, 1080).isApprox(expected, 1e-6));
    EXPECT_TRUE(shake.Sample(0.0f, false, 1080).isApprox(Eigen::Vector3d(0.3, 0, 0), 1e-6));
    EXPECT_TRUE(shake.Sample(1.1951633f, false, 1080)
                    .isApprox(Eigen::Vector3d(0.286707908, 0.116352516, 0.088309434), 2e-6));
    EXPECT_TRUE(shake.Sample(15.430774f, false, 1080)
                    .isApprox(Eigen::Vector3d(-0.226311371, -0.272700263, -0.196934554), 2e-6));
    shake.roughness = 0.5f;
    EXPECT_TRUE(shake.Sample(4.0f, false, 1080)
                    .isApprox(Eigen::Vector3d(0.121172355, 0.217956677, 0.188714762), 1e-6));
    shake.roughness = 1.0f;
    EXPECT_TRUE(shake.Sample(4.0f, false, 1080).isApprox(expected, 1e-6));
    shake.roughness = 2.0f;
    EXPECT_TRUE(shake.Sample(4.0f, false, 1080)
                    .isApprox(Eigen::Vector3d(1.66185942, 2.98924088, 2.58819270), 2e-6));
}

TEST(CameraShake, OrthographicHeightZeroSpeedAndDisabledState) {
    owe::UniformCameraShake shake { true, 3.0f, 0.0f, 0.0f };
    EXPECT_TRUE(shake.Sample(30.0f, false, 1920).isApprox(Eigen::Vector3d(0.3, 0, 0), 1e-6));
    EXPECT_TRUE(shake.Sample(30.0f, true, 1920).isApprox(Eigen::Vector3d(57.6, 0, 0), 1e-6));
    shake.speed = 0.5f;
    auto flat   = shake.Sample(4.0f, true, 1920);
    EXPECT_NEAR(flat.x(), 31.1214128, 1e-5);
    EXPECT_NEAR(flat.y(), 55.9791027, 1e-5);
    EXPECT_DOUBLE_EQ(flat.z(), 0.0);
    shake.roughness     = 0.5f;
    const double length = f64(flat.head<2>().norm() / 57.6).powf(f64(0.125)).to_primitive() * 57.6;
    EXPECT_NEAR(shake.Sample(4.0f, true, 1920).norm(), length, 1e-5);
    shake.amplitude = 0.0f;
    EXPECT_TRUE(shake.Sample(4.0f, true, 1920).isZero());
    shake.amplitude = 3.0f;
    shake.enable    = false;
    EXPECT_TRUE(shake.Sample(4.0f, false, 1920).isZero());
}

TEST(SceneCameraState, ViewOffsetPreservesBaseAndNodeAffineInverse) {
    auto parent = owe::SceneRef<owe::SceneNode>::make();
    auto child  = owe::SceneRef<owe::SceneNode>::make();
    parent->SetTranslate({ 20, 30, 40 });
    parent->SetRotation({ 0.2f, 0.3f, 0.4f });
    child->SetScale({ 9, 7, 2 });
    parent->AppendChild(child.clone());
    auto camera = owe::SceneCamera::MakeOrthographic(200, 100, -100, 100);
    camera.AttatchNode(child.as_ptr());
    const auto            base     = camera.Transforms();
    const auto            authored = camera.AuthoredTransforms();
    const Eigen::Vector3d offset(2, 3, 4);
    camera.SetViewOffset(offset);
    const Eigen::Matrix4d translated =
        Eigen::Affine3d(Eigen::Translation3d(offset)).matrix() * child->ModelTrans();
    const auto snapshot = camera.CameraSnapshot();
    EXPECT_TRUE((snapshot.view * translated).isIdentity(1e-12));
    EXPECT_TRUE(camera.GetPosition().isApprox(base.eye + offset));
    EXPECT_TRUE(camera.Transforms().eye.isApprox(base.eye));
    EXPECT_TRUE(camera.AuthoredTransforms().eye.isApprox(authored.eye));
    camera.SetViewOffset(offset);
    EXPECT_EQ(camera.CameraSnapshot().revision, snapshot.revision);
    EXPECT_TRUE(camera.GetViewMatrix().isApprox(snapshot.view));
    camera.SetViewOffset(Eigen::Vector3d::Zero());
    EXPECT_TRUE((camera.GetViewMatrix() * child->ModelTrans()).isIdentity(1e-12));
}

TEST(SceneCameraProjection, ExplicitDepthUnprojectsWithoutWorldPlaneIntersection) {
    owe::Scene scene;
    auto       camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(16.0 / 9.0, 0.1, 1000.0, 60.0));
    camera->SetLookAt({ 0.0, 2.0, 10.0 }, { 0.0, 2.0, 9.0 }, Eigen::Vector3d::UnitY());
    scene.RegisterCamera("perspective"_Str, camera.clone());
    ASSERT_TRUE(scene.SetActiveCamera("perspective"_str));
    for (double depth : { 0.0, 0.25, 0.75, 1.0 }) {
        const auto            world = scene.ScreenToWorld({ 0.75f, 0.25f }, Some(depth));
        const Eigen::Vector4d clip  = camera->GetViewProjectionMatrix() * world.homogeneous();
        EXPECT_NEAR(clip.x() / clip.w(), 0.5, 1e-8);
        EXPECT_NEAR(clip.y() / clip.w(), 0.5, 1e-8);
        EXPECT_NEAR(clip.z() / clip.w(), depth, 1e-8);
    }
    EXPECT_TRUE(scene.ScreenToWorld({ 0.5f, 0.5f }).isApprox(Eigen::Vector3d(0.0, 2.0, 0.0)));
    EXPECT_TRUE(
        scene.ScreenToWorld({ 0.5f, 0.5f }, Some(0.0)).isApprox(Eigen::Vector3d(0.0, 2.0, 9.9)));
}

TEST(SceneCameraState, ViewDeltaPreservesProjectionAndUpdatesEyeReflectionAndClones) {
    auto                  camera = owe::SceneCamera::MakePerspective(1.5, 15000, 5, 90);
    const Eigen::Vector3d eye(2, 4, 10), center(1, 2, 0), up(0, 1, 0), offset(3, 5, 7);
    camera.SetLookAt(eye, center, up);
    camera.SetViewOffset(offset);
    const auto            base = camera.CameraSnapshot();
    const Eigen::Matrix4d delta =
        (Eigen::Translation3d(2, -95, 4) * Eigen::AngleAxisd(0.2, Eigen::Vector3d::UnitZ()) *
         Eigen::Scaling(0.9, 1.1, 1.0))
            .matrix();
    const Eigen::Matrix4d inverse = delta.inverse();
    camera.SetViewDelta(delta);
    const auto current = camera.CameraSnapshot();
    EXPECT_TRUE(current.view.isApprox(base.view * delta));
    EXPECT_TRUE(current.projection.isApprox(base.projection));
    const Eigen::Vector3d moved_eye    = (inverse * (eye + offset).homogeneous()).head<3>();
    const Eigen::Vector3d moved_center = (inverse * (center + offset).homogeneous()).head<3>();
    const Eigen::Vector3d moved_up     = inverse.block<3, 3>(0, 0) * up;
    EXPECT_TRUE(camera.GetPosition().isApprox(moved_eye));
    EXPECT_TRUE(camera.GetDirection().isApprox((moved_center - moved_eye).normalized()));
    EXPECT_TRUE(camera.Transforms().eye.isApprox(eye));
    EXPECT_TRUE(camera.AuthoredTransforms().eye.isApprox(eye));
    auto reflected_eye    = moved_eye;
    auto reflected_center = moved_center;
    reflected_eye.y()     = -reflected_eye.y();
    reflected_center.y()  = -reflected_center.y();
    EXPECT_TRUE(camera.GetPosition(owe::SceneRenderViewKind::Reflection).isApprox(reflected_eye));
    EXPECT_TRUE(camera.GetViewMatrix(owe::SceneRenderViewKind::Reflection)
                    .isApprox(Eigen::LookAt(reflected_eye, reflected_center, moved_up)));
    camera.SetViewDelta(delta);
    EXPECT_EQ(camera.CameraSnapshot().revision, current.revision);
    auto clone = camera;
    EXPECT_TRUE(clone.GetViewMatrix().isApprox(current.view));
    EXPECT_TRUE(clone.GetPosition().isApprox(moved_eye));
    camera.SetViewDelta(Eigen::Matrix4d::Identity());
    EXPECT_TRUE(camera.GetViewMatrix().isApprox(base.view));
    EXPECT_TRUE(camera.GetPosition().isApprox(eye + offset));
    camera.SetViewDelta(Eigen::Matrix4d::Zero());
    EXPECT_TRUE(camera.GetViewMatrix().isApprox(base.view));
}

TEST(SceneCameraState, ViewOffsetMovesReflectionAndUniformEyeTogether) {
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(1.5, 0.1, 1000, 60));
    const Eigen::Vector3d eye(2, 4, 10), center(1, 2, 0), up(0, 1, 0), offset(3, 5, 7);
    camera->SetLookAt(eye, center, up);
    camera->SetViewOffset(offset);
    const auto snapshot = camera->CameraSnapshot();
    EXPECT_TRUE(snapshot.view.isApprox(Eigen::LookAt(eye + offset, center + offset, up)));
    EXPECT_TRUE(camera->CameraSnapshot(owe::SceneRenderViewKind::Reflection)
                    .view.isApprox(
                        Eigen::LookAt(Eigen::Vector3d(5, -9, 17), Eigen::Vector3d(4, -7, 7), up)));
    EXPECT_TRUE(camera->GetPosition(owe::SceneRenderViewKind::Reflection)
                    .isApprox(Eigen::Vector3d(5, -9, 17)));
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    auto resolver = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    auto node = owe::SceneRef<owe::UniformNodeState>::make(owe::SceneRef<owe::SceneNode>::make(),
                                                           resolver.clone());
    owe::TransformUniformSource source(state.clone(), node.clone());
    auto                        uniform_eye =
        scene_test::Capture(owe::SceneFrame {}, source, owe::TransformUniformOutput::EyePosition);
    ASSERT_EQ(uniform_eye.size(), usize(3));
    EXPECT_FLOAT_EQ(uniform_eye[usize()], 5.0f);
    EXPECT_FLOAT_EQ(uniform_eye[usize(1)], 9.0f);
    EXPECT_FLOAT_EQ(uniform_eye[usize(2)], 17.0f);
    auto vp = scene_test::Capture(
        owe::SceneFrame {}, source, owe::TransformUniformOutput::ViewProjection);
    ASSERT_EQ(vp.size(), usize(16));
    for (usize index {}; index < usize(16); ++index)
        EXPECT_NEAR(vp[index], snapshot.view_projection.data()[index.to_primitive()], 1e-5);
    EXPECT_TRUE(camera->AuthoredTransforms().eye.isApprox(eye));
}

TEST(CameraShake, RuntimeUpdatesLinkedViewAndClearsDisabledOrPreviousCamera) {
    owe::Scene scene;
    auto       camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(1080, 1920, -1, 1));
    auto linked = owe::SceneRef<owe::SceneCamera>::make(*camera);
    auto effect =
        owe::SceneRef<owe::SceneCamera>::make(owe::SceneCamera::MakeOrthographic(2, 2, -1, 1));
    scene.RegisterCamera("main"_Str, camera.clone());
    scene.RegisterCamera("linked"_Str, linked.clone());
    scene.RegisterCamera("effect"_Str, effect.clone());
    scene.RegisterLinkedCamera("main"_Str, "linked"_Str);
    ASSERT_TRUE(scene.SetActiveCamera("main"_str));
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    state->SetOrtho(1080, 1920);
    state->CameraShake() = { true, 3.0f, 0.5f, 0.0f };
    owe::UniformRuntimeSystem runtime(state.clone(), scene, true);
    owe::SceneFrame           frame;
    frame.elapsed  = f64(4.0);
    auto frame_ref = ref<owe::SceneFrame>::from_raw_parts(&frame);
    runtime.Update(frame_ref);
    const auto first = camera->CameraSnapshot();
    EXPECT_TRUE(linked->GetViewMatrix().isApprox(first.view));
    EXPECT_TRUE(effect->GetViewMatrix().isIdentity());
    EXPECT_NEAR(camera->GetPosition().y(), 55.9791027, 1e-5);
    EXPECT_TRUE(scene.ActiveCameraTransforms()->eye.isZero());
    runtime.Update(frame_ref);
    EXPECT_EQ(camera->CameraSnapshot().revision, first.revision);
    const Eigen::Vector3d origin(10, 20, 0);
    ASSERT_TRUE(scene.SetActiveCameraTransforms(
        { origin, origin - Eigen::Vector3d::UnitZ(), Eigen::Vector3d::UnitY() }));
    runtime.Update(frame_ref);
    EXPECT_TRUE(scene.ActiveCameraTransforms()->eye.isApprox(origin));
    EXPECT_TRUE(scene.ScreenToWorld({ 0.5f, 0.5f }).isApprox(camera->GetPosition(), 1e-6));
    state->ApplyUserProperty("camerashakespeed"_str, owe::ParseJson("0"_str).unwrap());
    runtime.Update(frame_ref);
    EXPECT_TRUE(camera->GetPosition().isApprox(origin + Eigen::Vector3d(57.6, 0, 0), 1e-6));
    state->ApplyUserProperty("camerashake"_str, owe::ParseJson("false"_str).unwrap());
    runtime.Update(frame_ref);
    EXPECT_TRUE(camera->GetPosition().isApprox(origin));
    EXPECT_TRUE(linked->GetPosition().isApprox(origin));
    state->CameraShake().enable = true;
    runtime.Update(frame_ref);
    ASSERT_TRUE(scene.SetActiveCamera("effect"_str));
    EXPECT_TRUE(camera->GetPosition().isApprox(origin));
    EXPECT_TRUE(linked->GetPosition().isApprox(origin));
    EXPECT_TRUE(effect->GetPosition().isZero());
}

TEST(ShadowUniformSource, CascadeCentersUseFinalCameraPosition) {
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(1.0, 0.1, 1000, 50));
    const Eigen::Vector3d origin(2, 4, 10), offset(3, 5, 7);
    camera->SetLookAt(origin, origin - Eigen::Vector3d::UnitZ(), Eigen::Vector3d::UnitY());
    camera->SetViewOffset(offset);
    auto                  light_node = owe::SceneRef<owe::SceneNode>::make();
    owe::SceneLight::Desc desc;
    desc.type        = owe::SceneLightType::Directional;
    desc.cast_shadow = true;
    owe::Scene scene;
    auto       light = Box<owe::SceneLight>::make(desc);
    light->setNode(light_node.as_ptr());
    (void)scene.RegisterLight(rstd::move(light));
    auto shadows = owe::SceneRef<owe::ShadowAtlasLayout>::make();
    ASSERT_TRUE(shadows->Add(light_node->ID(), owe::SceneLightType::Directional));
    owe::ShadowUniformSource source(
        camera.clone(), ref<owe::Scene>::from_raw_parts(&scene), rstd::move(shadows));
    owe::SceneFrame frame;
    auto            translated =
        scene_test::Capture(frame, source, owe::ShadowUniformOutput::ViewProjectionMatrices);
    camera->SetViewOffset(Eigen::Vector3d::Zero());
    camera->SetLookAt(
        origin + offset, origin + offset - Eigen::Vector3d::UnitZ(), Eigen::Vector3d::UnitY());
    ++frame.revision;
    auto explicit_camera =
        scene_test::Capture(frame, source, owe::ShadowUniformOutput::ViewProjectionMatrices);
    ASSERT_EQ(translated.size(), explicit_camera.size());
    for (usize index {}; index < translated.size(); ++index)
        EXPECT_FLOAT_EQ(translated[index], explicit_camera[index]);
}

TEST(SceneCameraPath, UserBindingMutatesRegisteredPath) {
    owe::Scene scene;
    auto       path                = owe::SceneRef<owe::SceneCameraPath>::make();
    path->visible_user_binding.key = String::make("camera-path"_str);
    scene.RegisterCameraPath(path.clone());
    scene.RegisterCameraPathUserBinding(String::make("camera-path"_str), path.clone());

    auto disabled = owe::ParseJson(R"({"value":false})"_str).unwrap();
    EXPECT_TRUE(scene.ApplyUserCameraPathVisibilityBindings("camera-path"_str, disabled));
    EXPECT_FALSE(path->enabled);

    auto enabled = owe::ParseJson(R"({"value":true})"_str).unwrap();
    EXPECT_TRUE(scene.ApplyUserCameraPathVisibilityBindings("camera-path"_str, enabled));
    EXPECT_TRUE(path->enabled);
}

TEST(SceneCameraPath, HiddenParentDoesNotOverrideCamera) {
    owe::Scene scene;
    auto       camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(16.0 / 9.0, 0.1, 1000.0, 45.0));
    camera->SetLookAt({ 0.0, 0.0, 5.0 }, { 0.0, 0.0, 0.0 }, { 0.0, 1.0, 0.0 });
    camera->Update();
    scene.RegisterCamera(String::make("default"_str), camera.clone());

    auto parent = owe::SceneRef<owe::SceneNode>::make();
    auto node   = owe::SceneRef<owe::SceneNode>::make();
    ASSERT_TRUE(parent->AppendChild(node.clone()));
    parent->SetVisible(false);

    auto path            = owe::SceneRef<owe::SceneCameraPath>::make();
    path->camera         = Some(camera.clone());
    path->camera_name    = String::make("default"_str);
    path->node           = node.as_ptr();
    path->perspective    = true;
    path->origin_base    = { 10.0f, 0.0f, 0.0f };
    path->default_lookat = true;
    path->default_eye    = { 0.0f, 0.0f, 5.0f };
    path->default_center = { 0.0f, 0.0f, 0.0f };
    path->default_up     = { 0.0f, 1.0f, 0.0f };
    path->CaptureViewport();
    scene.RegisterCameraPath(path.clone());

    scene.TickCameraPaths();
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.z(), 5.0);
    parent->SetVisible(true);
    scene.TickCameraPaths();
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.x(), 10.0);
    parent->SetVisible(false);
    scene.TickCameraPaths();
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.z(), 5.0);
    camera->SetLookAt({ 2.0, 0.0, 5.0 }, { 2.0, 0.0, 0.0 }, { 0.0, 1.0, 0.0 });
    camera->Update();
    scene.TickCameraPaths();
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.x(), 2.0);
}

TEST(SceneCameraPath, SequentialQueueSamplesClipAndHoldsEmptyClip) {
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(16.0 / 9.0, 0.01, 1000.0, 45.0));
    camera->SetLookAt({ 0.0, 0.0, 5.0 }, { 0.0, 0.0, 0.0 }, { 0.0, 1.0, 0.0 });
    camera->Update();

    auto eye = Arc<owe::SceneAnimationCurve>::make();
    eye.get_mut().unwrap()->c2.push({ .frame = i32(), .value = 5.0f });
    eye.get_mut().unwrap()->c2.push({ .frame = i32(30), .value = 7.0f });
    auto fov = Arc<owe::SceneAnimationCurve>::make();
    fov.get_mut().unwrap()->c0.push({ .frame = i32(), .value = 45.0f });
    fov.get_mut().unwrap()->c0.push({ .frame = i32(30), .value = 60.0f });

    owe::SceneCameraPath path;
    path.camera      = Some(camera.clone());
    path.perspective = true;
    path.CaptureViewport();
    path.queue.push(owe::SceneCameraPathClip {
        .fps    = 30.0f,
        .length = i32(30),
        .eye    = Some(rstd::move(eye)),
        .fov    = Some(rstd::move(fov)),
    });
    path.queue.push(owe::SceneCameraPathClip { .fps = 30.0f, .length = i32(30) });

    ASSERT_TRUE(path.Tick(0.0));
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.z(), 5.0);
    EXPECT_DOUBLE_EQ(camera->Fov(), 45.0);

    ASSERT_TRUE(path.Tick(0.5));
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.z(), 6.0);
    EXPECT_DOUBLE_EQ(camera->Fov(), 52.5);

    ASSERT_TRUE(path.Tick(1.0));
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.z(), 7.0);
    EXPECT_DOUBLE_EQ(camera->Fov(), 60.0);

    ASSERT_TRUE(path.Tick(1.5));
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.z(), 7.0);
    EXPECT_DOUBLE_EQ(camera->Fov(), 60.0);
}

TEST(SceneCameraPath, OrthographicQueueUsesAuthoredFrameAndLoopsHoldClip) {
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(1920.0, 1080.0, -5000.0, 5000.0));
    auto node = owe::SceneRef<owe::SceneNode>::make();
    node->SetTranslate({ 960.0f, 540.0f, 500.0f });
    camera->AttatchNode(node.as_ptr());
    camera->Update();

    auto eye = Arc<owe::SceneAnimationCurve>::make();
    eye.get_mut().unwrap()->c0.push({ .frame = i32(), .value = -320.0f });
    eye.get_mut().unwrap()->c0.push({ .frame = i32(120), .value = 0.0f });
    auto center = eye.clone();
    auto zoom   = Arc<owe::SceneAnimationCurve>::make();
    zoom.get_mut().unwrap()->c0.push({ .frame = i32(), .value = 4.0f });
    zoom.get_mut().unwrap()->c0.push({ .frame = i32(120), .value = 1.0f });

    owe::SceneCameraPath path;
    path.camera            = Some(camera.clone());
    path.node              = node.as_ptr();
    path.default_translate = node->Translate();
    path.CaptureViewport();
    path.queue.push(owe::SceneCameraPathClip {
        .fps    = 30.0f,
        .length = i32(120),
        .eye    = Some(rstd::move(eye)),
        .center = Some(rstd::move(center)),
        .zoom   = Some(rstd::move(zoom)),
    });
    path.queue.push(owe::SceneCameraPathClip {
        .fps    = 30.0f,
        .length = i32(60),
        .loop   = true,
    });

    ASSERT_TRUE(path.Tick(0.0));
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.x(), 640.0);
    EXPECT_DOUBLE_EQ(camera->Transforms().center.x(), 640.0);
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.y(), 540.0);
    EXPECT_DOUBLE_EQ(camera->Width(), 480.0);
    ASSERT_TRUE(path.Tick(2.0));
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.x(), 800.0);
    EXPECT_DOUBLE_EQ(camera->Width(), 768.0);
    ASSERT_TRUE(path.Tick(4.0));
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.x(), 960.0);
    EXPECT_DOUBLE_EQ(camera->Width(), 1920.0);
    ASSERT_TRUE(path.Tick(8.0));
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.x(), 960.0);
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.y(), 540.0);
    EXPECT_DOUBLE_EQ(camera->Width(), 1920.0);
    ASSERT_TRUE(path.Tick(100.0));
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.x(), 960.0);

    path.SetEnabled(false);
    ASSERT_TRUE(path.Tick(101.0));
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.x(), 960.0);
    EXPECT_DOUBLE_EQ(camera->Width(), 1920.0);
    path.SetEnabled(true);
    ASSERT_TRUE(path.Tick(102.0));
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.x(), 640.0);
    EXPECT_DOUBLE_EQ(camera->Width(), 480.0);
}

TEST(SceneCameraPath, LoopingClipWrapsWithoutAdvancingQueue) {
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(16.0 / 9.0, 0.01, 1000.0, 45.0));
    camera->SetLookAt({ 0.0, 0.0, 5.0 }, { 0.0, 0.0, 0.0 }, { 0.0, 1.0, 0.0 });
    camera->Update();
    auto eye = Arc<owe::SceneAnimationCurve>::make();
    eye.get_mut().unwrap()->c2.push({ .frame = i32(), .value = 5.0f });
    eye.get_mut().unwrap()->c2.push({ .frame = i32(30), .value = 9.0f });

    owe::SceneCameraPath path;
    path.camera      = Some(camera.clone());
    path.perspective = true;
    path.CaptureViewport();
    path.queue.push(owe::SceneCameraPathClip {
        .fps    = 30.0f,
        .length = i32(30),
        .loop   = true,
        .eye    = Some(rstd::move(eye)),
    });
    path.queue.push(owe::SceneCameraPathClip { .fps = 30.0f, .length = i32(300) });

    ASSERT_TRUE(path.Tick(0.0));
    ASSERT_TRUE(path.Tick(0.5));
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.z(), 7.0);
    ASSERT_TRUE(path.Tick(1.0));
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.z(), 5.0);
    ASSERT_TRUE(path.Tick(12.25));
    EXPECT_NEAR(camera->Transforms().eye.z(), 6.0, 0.0001);
    ASSERT_TRUE(path.Tick(0.0));
    EXPECT_DOUBLE_EQ(camera->Transforms().eye.z(), 5.0);
}

TEST(UniformSourceRuntimeAlpha, PassParametersDoNotBindLayerAlpha) {
    namespace vk = owe::vulkan;
    owe::Scene scene;
    auto       node    = owe::SceneRef<owe::SceneNode>::make();
    const auto node_id = scene.RegisterNode(*node);
    const auto color =
        scene.Register(Box<dyn<owe::UniformSource>>::make(owe::ColorUniformSource(node.clone())));
    ASSERT_TRUE(scene.AttachNode(node_id, color));

    owe::resource::ShaderArtifact             artifact;
    owe::resource::ShaderArtifactUniformBlock block { .name = "local"_Str, .size = usize(8) };
    block.members.push({ .name = "g_UserAlpha"_Str, .size = usize(4) });
    block.members.push({ .name = "g_Alpha"_Str, .offset = rstd::u32(4), .size = usize(4) });
    artifact.uniform_blocks.push(rstd::move(block));
    owe::resource_registry::PreparedShader shader {
        .physical =
            Arc<owe::resource_registry::ShaderPhysical>::make(rstd::move(artifact), rstd::u64(1))
    };
    vk::SceneUniformBindingPrepareContext prepare_impl(scene);
    auto prepare = dyn<vk::UniformBindingPrepareContext>::from_ref(prepare_impl);
    vk::SceneUniformPreparationCache cache;
    cache.begin(scene.ResourceGeneration());
    auto layer_plan = cache.prepare(prepare.as_ref(), node_id, shader, usize()).unwrap();
    rstd::array<String, 1> pass_parameters { "g_UserAlpha"_Str };
    auto                   pass_plan =
        cache.prepare(prepare.as_ref(), node_id, shader, usize(), pass_parameters.as_slice())
            .unwrap();
    ASSERT_EQ(layer_plan->sources.len(), usize(1));
    EXPECT_EQ(layer_plan->sources[usize()].outputs.len(), usize(2));
    ASSERT_EQ(pass_plan->sources.len(), usize(1));
    const auto& outputs = pass_plan->sources[usize()].outputs;
    ASSERT_EQ(outputs.len(), usize(1));
    EXPECT_EQ(outputs[usize()].output, owe::ToUniformOutput(owe::ColorUniformOutput::Alpha));
}

TEST(UniformSourceRuntimeAlpha, Color4UsesBaseColorAndRuntimeAlpha) {
    owe::Scene scene;
    auto       node = owe::SceneRef<owe::SceneNode>::make();
    node->SetBaseColor({ 0.25f, 0.5f, 0.75f }, 0.8f);
    node->SetUserAlpha(0.125f);

    owe::ColorUniformSource source(node.clone());
    const auto              color =
        scene_test::Capture(scene.Runtime().Frame(), source, owe::ColorUniformOutput::Color4);
    ASSERT_EQ(color.size().to_primitive(), 4u);
    EXPECT_FLOAT_EQ(color[rstd::usize()], 0.25f);
    EXPECT_FLOAT_EQ(color[rstd::usize(1)], 0.5f);
    EXPECT_FLOAT_EQ(color[rstd::usize(2)], 0.75f);
    EXPECT_FLOAT_EQ(color[rstd::usize(3)], 0.125f);
}

TEST(UniformSourceRuntimeAlpha, VisibleTrueRestoresLayerAlpha) {
    owe::Scene scene;
    auto       node = owe::SceneRef<owe::SceneNode>::make();
    node->SetBaseColor({ 0.0f, 0.0f, 0.0f }, 0.35f);
    owe::ColorUniformSource source(node.clone());

    node->SetVisible(true);
    auto visible =
        scene_test::Capture(scene.Runtime().Frame(), source, owe::ColorUniformOutput::Color4);
    ASSERT_EQ(visible.size().to_primitive(), 4u);
    EXPECT_FLOAT_EQ(visible[rstd::usize(3)], 0.35f);

    node->SetVisible(false);
    auto hidden =
        scene_test::Capture(scene.Runtime().Frame(), source, owe::ColorUniformOutput::Color4);
    ASSERT_EQ(hidden.size().to_primitive(), 4u);
    EXPECT_FLOAT_EQ(hidden[rstd::usize(3)], 0.0f);

    node->SetVisible(true);
    auto restored =
        scene_test::Capture(scene.Runtime().Frame(), source, owe::ColorUniformOutput::Color4);
    ASSERT_EQ(restored.size().to_primitive(), 4u);
    EXPECT_FLOAT_EQ(restored[rstd::usize(3)], 0.35f);
}

TEST(UniformSourceParallax, HostSwitchOnlyRemovesMouseContribution) {
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    state->CameraParallax() = { true, 0.5f, 0.0f, 0.25f };
    state->SetOrtho(100.0f, 80.0f);
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(100, 80, -1.0, 1.0));
    auto camera_node = owe::SceneRef<owe::SceneNode>::make(
        Eigen::Vector3f { 10.0f, 20.0f, 0.0f }, Eigen::Vector3f::Ones(), Eigen::Vector3f::Zero());
    camera->AttatchNode(camera_node.as_ptr());
    auto node = owe::SceneRef<owe::SceneNode>::make(
        Eigen::Vector3f { 30.0f, 50.0f, 0.0f }, Eigen::Vector3f::Ones(), Eigen::Vector3f::Zero());
    auto resolver = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    owe::UniformNodeState node_state(node.clone(), resolver.clone());
    node_state.parallax.authored = true;
    node_state.parallax.depth    = { 1.0f, 1.0f };
    owe::UniformRuntimeInput input(state.clone());
    owe::FrameUniformSource  frame_source(state.clone());
    auto                     offset = [&] {
        return state->ComputeParallaxOffset(node_state, *camera, owe::SceneRenderViewKind::Primary);
    };
    auto capture = [&](owe::FrameUniformOutput output) {
        return scene_test::Capture(owe::SceneFrame {}, frame_source, output);
    };
    input.SetPointerInput(0.0, 1.0);
    state->Advance(owe::SceneFrame {});
    auto enabled = offset();
    EXPECT_FLOAT_EQ(enabled[usize()], 16.25f);
    EXPECT_FLOAT_EQ(enabled[usize(1)], 20.0f);
    input.SetMouseParallax(false);
    auto disabled = offset();
    EXPECT_FLOAT_EQ(disabled[usize()], 10.0f);
    EXPECT_FLOAT_EQ(disabled[usize(1)], 15.0f);
    auto position = capture(owe::FrameUniformOutput::ParallaxPosition);
    EXPECT_FLOAT_EQ(position[usize()], 0.5f);
    EXPECT_FLOAT_EQ(position[usize(1)], 0.5f);
    input.SetPointerInput(1.0, 0.0);
    state->Advance(owe::SceneFrame {});
    EXPECT_FLOAT_EQ(offset()[usize()], disabled[usize()]);
    EXPECT_FLOAT_EQ(offset()[usize(1)], disabled[usize(1)]);
    auto pointer = capture(owe::FrameUniformOutput::PointerPosition);
    EXPECT_FLOAT_EQ(pointer[usize()], 1.0f);
    EXPECT_FLOAT_EQ(pointer[usize(1)], 0.0f);
    camera_node->SetTranslate(Eigen::Vector3f { 20.0f, 30.0f, 0.0f });
    EXPECT_FLOAT_EQ(offset()[usize()], 5.0f);
    EXPECT_FLOAT_EQ(offset()[usize(1)], 10.0f);
    auto property = owe::ParseJson("0.5"_str).unwrap();
    state->ApplyUserProperty("cameraparallaxmouseinfluence"_str, property);
    EXPECT_FLOAT_EQ(state->MouseParallaxInfluence(), 0.0f);
    EXPECT_FLOAT_EQ(state->CameraParallax().mouse_influence, 0.5f);
    input.SetMouseParallax(true);
    EXPECT_FLOAT_EQ(state->MouseParallaxInfluence(), 0.5f);
    position = capture(owe::FrameUniformOutput::ParallaxPosition);
    EXPECT_FLOAT_EQ(position[usize()], 0.75f);
    EXPECT_FLOAT_EQ(position[usize(1)], 0.75f);
    state->CameraParallax().enable = false;
    position                       = capture(owe::FrameUniformOutput::ParallaxPosition);
    EXPECT_FLOAT_EQ(position[usize()], 0.5f);
    EXPECT_FLOAT_EQ(position[usize(1)], 0.5f);
}

TEST(UniformSourceParallax, UserPropertiesDriveEveryParallaxField) {
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    state->CameraParallax() = { true, 0.03f, 0.1f, 0.36f };

    auto disable = owe::ParseJson(R"({"value":false})"_str).unwrap();
    state->ApplyUserProperty("cameraparallax"_str, disable);
    EXPECT_FALSE(state->CameraParallax().enable);

    auto enable = owe::ParseJson(R"({"value":true})"_str).unwrap();
    state->ApplyUserProperty("cameraparallax"_str, enable);
    EXPECT_TRUE(state->CameraParallax().enable);

    auto amount = owe::ParseJson(R"({"value":0.25})"_str).unwrap();
    state->ApplyUserProperty("cameraparallaxamount"_str, amount);
    EXPECT_FLOAT_EQ(state->CameraParallax().amount, 0.25f);

    for (auto source : { R"({"value":"0.5tail"})"_str, R"({"value":"1e999"})"_str }) {
        auto invalid = owe::ParseJson(source).unwrap();
        state->ApplyUserProperty("cameraparallaxamount"_str, invalid);
        EXPECT_FLOAT_EQ(state->CameraParallax().amount, 0.25f);
    }
    auto numeric_text = owe::ParseJson(R"({"value":"0.5"})"_str).unwrap();
    state->ApplyUserProperty("cameraparallaxamount"_str, numeric_text);
    EXPECT_FLOAT_EQ(state->CameraParallax().amount, 0.5f);

    auto delay = owe::ParseJson(R"({"value":0.5})"_str).unwrap();
    state->ApplyUserProperty("cameraparallaxdelay"_str, delay);
    EXPECT_FLOAT_EQ(state->CameraParallax().delay, 0.5f);

    auto influence = owe::ParseJson(R"({"value":0.75})"_str).unwrap();
    state->ApplyUserProperty("cameraparallaxmouseinfluence"_str, influence);
    EXPECT_FLOAT_EQ(state->CameraParallax().mouse_influence, 0.75f);
}

TEST(UniformSourceParallax, ParentPropagationSelectsAncestorConfiguration) {
    owe::Scene scene;
    scene.SetOrtho({ i32(3840), i32(2160) });

    auto camera_node =
        owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 1920.0f, 1080.0f, 0.0f },
                                            Eigen::Vector3f { 1.0f, 1.0f, 1.0f },
                                            Eigen::Vector3f::Zero());
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(3840, 2160, -1.0, 1.0));
    camera->AttatchNode(camera_node.as_ptr());
    scene.RegisterCamera(String::make("default"_str), camera.clone());
    ASSERT_TRUE(scene.SetActiveCamera("default"_str));

    auto parent = owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 1982.0f, 1053.0f, 0.0f },
                                                      Eigen::Vector3f { 1.0f, 1.0f, 1.0f },
                                                      Eigen::Vector3f::Zero());
    auto child  = owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { -76.0f, -3.0f, 0.0f },
                                                      Eigen::Vector3f { 1.0f, 1.0f, 1.0f },
                                                      Eigen::Vector3f::Zero());
    auto effect = owe::SceneRef<owe::SceneNode>::make();
    auto mesh   = owe::SceneRef<owe::SceneMesh>::make();
    mesh->AddMaterial(owe::SceneMaterial {});
    owe::SceneMesh::Submesh submesh;
    submesh.material_slot = u32();
    mesh->Submeshes().push(std::move(submesh));
    child->AddMesh(mesh.clone());
    parent->AppendChild(child.clone());
    scene.RootMut()->AppendChild(parent.clone());
    scene.RebuildResourceIndex();
    effect->SetParentAnchor(child.as_ptr());

    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    state->SetOrthographicImplicitParallax(true);
    state->CameraParallax() = { true, 0.03f, 0.0f, 0.36f };
    state->SetOrtho(3840.0f, 2160.0f);
    state->SetPointerInput(0.0, 1.0);
    state->Advance(owe::SceneFrame {});

    auto camera_resolver = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    camera_resolver->Add(String::make("default"_str), camera.clone());

    auto parent_state =
        owe::SceneRef<owe::UniformNodeState>::make(parent.clone(), camera_resolver.clone());
    parent_state->object_id         = i32(1);
    parent_state->parallax.depth    = { -1.56f, -0.79f };
    parent_state->parallax.authored = true;
    auto child_state =
        owe::SceneRef<owe::UniformNodeState>::make(child.clone(), camera_resolver.clone());
    child_state->object_id         = i32(2);
    child_state->parallax.depth    = { 1.0f, 1.0f };
    child_state->parallax.authored = true;
    auto effect_state =
        owe::SceneRef<owe::UniformNodeState>::make(effect.clone(), camera_resolver.clone());
    effect_state->object_id              = i32(2);
    effect_state->parallax.depth         = { 1.0f, 1.0f };
    effect_state->parallax.authored      = true;
    effect_state->effect_projection_node = Some(child.clone());
    state->SetNodeState({ .index = rstd::u32(1), .generation = rstd::u32(1) },
                        parent_state.clone());
    state->SetNodeState({ .index = rstd::u32(2), .generation = rstd::u32(1) }, child_state.clone());
    state->SetNodeState({ .index = rstd::u32(3), .generation = rstd::u32(1) },
                        effect_state.clone());
    owe::TransformUniformSource source(state.clone(), effect_state.clone());

    auto capture_mvp = [&]() {
        return scene_test::Capture(
            scene.Runtime().Frame(), source, owe::TransformUniformOutput::ModelViewProjection);
    };
    auto expected_translation = [](Eigen::Vector2f base, Eigen::Vector2f depth) {
        const Eigen::Vector2f camera_pos { 1920.0f, 1080.0f };
        const Eigen::Vector2f mouse_vec { 691.2f, 388.8f };
        Eigen::Vector2f       offset = (base - camera_pos + mouse_vec).cwiseProduct(depth) * 0.03f;
        Eigen::Vector2f       final_pos = Eigen::Vector2f { 1906.0f, 1050.0f } + offset;
        return Eigen::Vector2f {
            (final_pos.x() - 1920.0f) / 1920.0f,
            (final_pos.y() - 1080.0f) / 1080.0f,
        };
    };

    auto mvp                = capture_mvp();
    auto expected_inherited = expected_translation({ 1982.0f, 1053.0f }, { -1.56f, -0.79f });
    ASSERT_GT(mvp.size().to_primitive(), 13u);
    EXPECT_NEAR(mvp[rstd::usize(12)], expected_inherited.x(), 1e-5f);
    EXPECT_NEAR(mvp[rstd::usize(13)], expected_inherited.y(), 1e-5f);

    child_state->parallax.depth = { 0.0f, 0.0f };
    mvp                         = capture_mvp();
    EXPECT_NEAR(mvp[rstd::usize(12)], expected_inherited.x(), 1e-5f);
    EXPECT_NEAR(mvp[rstd::usize(13)], expected_inherited.y(), 1e-5f);

    child_state->parallax.depth = { 0.5f, 0.5f };
    mvp                         = capture_mvp();
    EXPECT_NEAR(mvp[rstd::usize(12)], expected_inherited.x(), 1e-5f);
    EXPECT_NEAR(mvp[rstd::usize(13)], expected_inherited.y(), 1e-5f);

    parent_state->parallax.depth = { 0.0f, 0.0f };
    child_state->parallax.depth  = { -0.7f, -0.7f };
    mvp                          = capture_mvp();
    auto expected_frozen         = expected_translation({ 1982.0f, 1053.0f }, { 0.0f, 0.0f });
    EXPECT_NEAR(mvp[rstd::usize(12)], expected_frozen.x(), 1e-5f);
    EXPECT_NEAR(mvp[rstd::usize(13)], expected_frozen.y(), 1e-5f);

    parent_state->parallax.depth  = { 0.321f, 0.321f };
    child_state->parallax.depth   = { 0.321f, 0.321f };
    mvp                           = capture_mvp();
    auto expected_parent_authored = expected_translation({ 1982.0f, 1053.0f }, { 0.321f, 0.321f });
    EXPECT_NEAR(mvp[rstd::usize(12)], expected_parent_authored.x(), 1e-5f);
    EXPECT_NEAR(mvp[rstd::usize(13)], expected_parent_authored.y(), 1e-5f);

    auto layer_camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(3840, 2160, -1.0, 1.0));
    layer_camera->AttatchNode(effect.as_ptr());
    effect->AttachLayer(owe::SceneRef<owe::SceneNodeLayer>::make(
        child.as_ptr(), 3840.0f, 2160.0f, "_rt_effect_composite_test"_str));
    scene.RegisterCamera(String::make("layer"_str), layer_camera.clone());
    camera_resolver->Add(String::make("layer"_str), layer_camera.clone());
    effect->SetCamera("layer"_str);
    mvp = capture_mvp();
    EXPECT_NEAR(mvp[rstd::usize(12)], 0.0f, 1e-5f);
    EXPECT_NEAR(mvp[rstd::usize(13)], 0.0f, 1e-5f);
    child->SetCamera("layer"_str);
    owe::TransformUniformSource child_source(state.clone(), child_state.clone());
    for (bool authored : { false, true }) {
        child_state->parallax.authored = authored;
        state->CameraParallax().enable = false;
        const auto without_parallax =
            scene_test::Capture(scene.Runtime().Frame(),
                                child_source,
                                owe::TransformUniformOutput::ModelViewProjection);
        state->CameraParallax().enable = true;
        const auto with_parallax =
            scene_test::Capture(scene.Runtime().Frame(),
                                child_source,
                                owe::TransformUniformOutput::ModelViewProjection);
        ASSERT_EQ(with_parallax.size(), without_parallax.size());
        for (rstd::usize i {}; i < with_parallax.size(); ++i)
            EXPECT_NEAR(with_parallax[i], without_parallax[i], 1e-5f);
    }
}

TEST(UniformSourceParallax, InactiveEffectDoesNotReplaceLayerOrigin) {
    auto camera_node =
        owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 1920.0f, 1080.0f, 0.0f },
                                            Eigen::Vector3f::Ones(),
                                            Eigen::Vector3f::Zero());
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(3840, 2160, -1.0, 1.0));
    camera->AttatchNode(camera_node.as_ptr());
    auto resolver = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    state->SetOrtho(3840.0f, 2160.0f);
    state->CameraParallax() = { true, 0.13f, 0.0f, 0.5f };
    state->SetPointerInput(0.5, 0.5);
    state->Advance(owe::SceneFrame {});

    auto layer =
        owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 2667.97363f, 1349.58765f, 0.0f },
                                            Eigen::Vector3f::Ones(),
                                            Eigen::Vector3f::Zero());
    auto effect      = owe::SceneRef<owe::SceneNode>::make();
    auto layer_state = owe::SceneRef<owe::UniformNodeState>::make(layer.clone(), resolver.clone());
    auto effect_state =
        owe::SceneRef<owe::UniformNodeState>::make(effect.clone(), resolver.clone());
    layer_state->object_id = effect_state->object_id = i32(887);
    layer_state->parallax = effect_state->parallax = { { 0.6f, 0.6f }, true };
    effect_state->effect_projection_node           = Some(layer.clone());
    state->SetNodeState({ .index = u32(1), .generation = u32(1) }, effect_state.clone());
    state->SetNodeState({ .index = u32(2), .generation = u32(1) }, layer_state.clone());

    for (auto effect_camera : { ""_str, "effect"_str }) {
        effect->SetCamera(effect_camera);
        for (auto layer_camera : { ""_str, "global_perspective"_str }) {
            layer->SetCamera(layer_camera);
            for (const auto source : { layer_state.as_ptr(), effect_state.as_ptr() }) {
                const auto offset = state->ComputeParallaxOffset(
                    *source, *camera, owe::SceneRenderViewKind::Primary);
                EXPECT_NEAR(offset[usize()], (2667.97363f - 1920.0f) * 0.6f * 0.13f, 1e-4f);
                EXPECT_NEAR(offset[usize(1)], (1349.58765f - 1080.0f) * 0.6f * 0.13f, 1e-4f);
            }
        }
    }
}

// Wallpaper 3430271967 blends a framebuffer sample back through a child effect.
// Its implicit parallax origin must match the photo, including after effect toggles.
TEST(UniformSourceParallax, ComposeLayerCameraSharesParentParallaxOrigin) {
    auto camera_node =
        owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 1920.0f, 1080.0f, 0.0f },
                                            Eigen::Vector3f::Ones(),
                                            Eigen::Vector3f::Zero());
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(3840, 2160, -1.0, 1.0));
    camera->AttatchNode(camera_node.as_ptr());
    auto resolver = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    state->SetOrthographicImplicitParallax(true);
    state->SetOrtho(3840.0f, 2160.0f);
    state->CameraParallax() = { true, 0.07f, 0.0f, 1.0f };
    state->SetPointerInput(0.5, 0.5);
    state->Advance(owe::SceneFrame {});

    auto photo = owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 1920.0f, 1080.0f, 0.0f },
                                                     Eigen::Vector3f { 0.54125f, 0.54125f, 1.0f },
                                                     Eigen::Vector3f::Zero());
    auto compose =
        owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 1680.87378f, 730.31299f, 0.0f },
                                            Eigen::Vector3f { 5.48290f, 5.48290f, 1.0f },
                                            Eigen::Vector3f::Zero());
    auto effect = owe::SceneRef<owe::SceneNode>::make();
    photo->AppendChild(compose.clone());
    effect->SetParentAnchor(compose.as_ptr());
    compose->SetCamera("_rt_node_8_layer_camera"_str);
    auto layer = owe::SceneRef<owe::SceneNodeLayer>::make(
        compose.as_ptr(), 3840.0f, 2160.0f, "_rt_composite"_str);
    compose->AttachLayer(layer.clone());

    auto photo_state = owe::SceneRef<owe::UniformNodeState>::make(photo.clone(), resolver.clone());
    auto compose_state =
        owe::SceneRef<owe::UniformNodeState>::make(compose.clone(), resolver.clone());
    auto effect_state =
        owe::SceneRef<owe::UniformNodeState>::make(effect.clone(), resolver.clone());
    photo_state->object_id   = i32(16);
    compose_state->object_id = effect_state->object_id = i32(94);
    effect_state->effect_projection_node               = Some(compose.clone());
    state->SetNodeState({ .index = u32(1), .generation = u32(1) }, photo_state.clone());
    state->SetNodeState({ .index = u32(2), .generation = u32(1) }, compose_state.clone());
    state->SetNodeState({ .index = u32(3), .generation = u32(1) }, effect_state.clone());

    const auto photo_offset =
        state->ComputeParallaxOffset(*photo_state, *camera, owe::SceneRenderViewKind::Primary);
    for (double pointer : { 0.5, 0.9 }) {
        state->SetPointerInput(pointer, pointer);
        state->Advance(owe::SceneFrame {});
        const auto expected_offset =
            state->ComputeParallaxOffset(*photo_state, *camera, owe::SceneRenderViewKind::Primary);
        for (bool intermediate : { true, false, true }) {
            layer->ConfigureSourceDraw(intermediate);
            const auto compose_offset = state->ComputeParallaxOffset(
                *compose_state, *camera, owe::SceneRenderViewKind::Primary);
            const auto effect_offset = state->ComputeParallaxOffset(
                *effect_state, *camera, owe::SceneRenderViewKind::Primary);
            EXPECT_NEAR(compose_offset[usize()], expected_offset[usize()], 1e-4f);
            EXPECT_NEAR(compose_offset[usize(1)], expected_offset[usize(1)], 1e-4f);
            EXPECT_NEAR(effect_offset[usize()], expected_offset[usize()], 1e-4f);
            EXPECT_NEAR(effect_offset[usize(1)], expected_offset[usize(1)], 1e-4f);
        }
    }

    // Fixture must still discriminate the old bug: origin at compose world
    // position (not photo) yields a clearly different shift at amount 0.07.
    compose->UpdateTrans();
    const Eigen::Vector2f compose_world =
        compose->ModelTrans().block<3, 1>(0, 3).head<2>().cast<float>();
    const Eigen::Vector2f camera_pos = camera->GetPosition().head<2>().cast<float>();
    const Eigen::Vector2f buggy_offset =
        (compose_world - camera_pos).cwiseProduct(Eigen::Vector2f { 1.0f, 1.0f }) * 0.07f;
    const float buggy_delta = std::hypot(buggy_offset.x() - photo_offset[usize()],
                                         buggy_offset.y() - photo_offset[usize(1)]);
    EXPECT_GT(buggy_delta, 1.0f);
}

TEST(UniformSourceParallax, ComposedOriginRespectsPropagationAndAuthoredDepth) {
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(3840, 2160, -1.0, 1.0));
    auto resolver = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    state->SetOrthographicImplicitParallax(true);
    state->CameraParallax() = { true, 0.1f, 0.0f, 0.0f };
    auto parent             = owe::SceneRef<owe::SceneNode>::make(
        Eigen::Vector3f { 100.0f, 200.0f, 0.0f }, Eigen::Vector3f::Ones(), Eigen::Vector3f::Zero());
    auto child = owe::SceneRef<owe::SceneNode>::make(
        Eigen::Vector3f { 30.0f, 40.0f, 0.0f }, Eigen::Vector3f::Ones(), Eigen::Vector3f::Zero());
    child->SetParentAnchor(parent.as_ptr());
    child->SetCamera("layer"_str);
    auto layer = owe::SceneRef<owe::SceneNodeLayer>::make(
        child.as_ptr(), 3840.0f, 2160.0f, "_rt_composite"_str);
    child->AttachLayer(layer.clone());
    auto effect = owe::SceneRef<owe::SceneNode>::make();
    auto parent_state =
        owe::SceneRef<owe::UniformNodeState>::make(parent.clone(), resolver.clone());
    auto child_state = owe::SceneRef<owe::UniformNodeState>::make(child.clone(), resolver.clone());
    auto effect_state =
        owe::SceneRef<owe::UniformNodeState>::make(effect.clone(), resolver.clone());
    parent_state->object_id = i32(1);
    child_state->object_id = effect_state->object_id = i32(2);
    effect_state->effect_projection_node             = Some(child.clone());
    state->SetNodeState({ .index = u32(1), .generation = u32(1) }, parent_state.clone());
    state->SetNodeState({ .index = u32(2), .generation = u32(1) }, child_state.clone());
    state->SetNodeState({ .index = u32(3), .generation = u32(1) }, effect_state.clone());
    auto expect_offset = [&](float x, float y) {
        for (bool intermediate : { true, false, true }) {
            layer->ConfigureSourceDraw(intermediate);
            for (auto source : { child_state.as_ptr(), effect_state.as_ptr() }) {
                const auto offset = state->ComputeParallaxOffset(
                    *source, *camera, owe::SceneRenderViewKind::Primary);
                EXPECT_NEAR(offset[usize()], x, 1e-4f);
                EXPECT_NEAR(offset[usize(1)], y, 1e-4f);
            }
        }
    };
    parent_state->parallax                       = { { 1.0f, 1.0f }, true };
    parent_state->propagate_parallax_to_children = false;
    child_state->parallax                        = { { 0.0f, 0.0f }, true };
    expect_offset(0.0f, 0.0f);
    child_state->parallax.depth = { 0.5f, 0.5f };
    expect_offset(6.5f, 12.0f);
    child_state->parallax.authored = false;
    expect_offset(13.0f, 24.0f);
    parent_state->propagate_parallax_to_children = true;
    child_state->parallax.authored               = true;
    expect_offset(10.0f, 20.0f);
    parent_state->parallax.authored = false;
    expect_offset(6.5f, 12.0f);
    child_state->parallax.depth = { 0.0f, 0.0f };
    expect_offset(0.0f, 0.0f);
    child_state->parallax.authored = false;
    expect_offset(10.0f, 20.0f);
    child->SetPerspective(true);
    expect_offset(13.0f, 24.0f);
    child->SetPerspective(false);
    parent->SetPerspective(true);
    expect_offset(13.0f, 24.0f);
    parent->SetPerspective(false);

    auto ancestor = owe::SceneRef<owe::SceneNode>::make();
    auto ancestor_state =
        owe::SceneRef<owe::UniformNodeState>::make(ancestor.clone(), resolver.clone());
    ancestor_state->parallax = { { 2.0f, 2.0f }, true };
    state->SetNodeState({ .index = u32(4), .generation = u32(1) }, ancestor_state.clone());
    parent->SetParentAnchor(ancestor.as_ptr());
    parent->SetCamera("parent_layer"_str);
    parent->AttachLayer(owe::SceneRef<owe::SceneNodeLayer>::make(
        parent.as_ptr(), 3840.0f, 2160.0f, "_rt_parent"_str));
    parent_state->propagate_parallax_to_children = false;
    expect_offset(13.0f, 24.0f);
    parent_state->propagate_parallax_to_children = true;
    expect_offset(0.0f, 0.0f);
    ancestor_state->parallax.authored = false;
    expect_offset(0.0f, 0.0f);
    child->SetParentAnchor(nullptr);
    expect_offset(3.0f, 4.0f);
    child->SetParentAnchor(parent.as_ptr());
    expect_offset(0.0f, 0.0f);
}

TEST(UniformSourceParallax, OrthographicOmittedDepthUsesImplicitParallax) {
    owe::Scene scene;
    scene.SetOrtho({ i32(1920), i32(1080) });

    auto camera_node = owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 960.0f, 540.0f, 0.0f },
                                                           Eigen::Vector3f { 1.0f, 1.0f, 1.0f },
                                                           Eigen::Vector3f::Zero());
    auto camera      = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(1920, 1080, -1.0, 1.0));
    camera->AttatchNode(camera_node.as_ptr());
    scene.RegisterCamera(String::make("default"_str), camera.clone());
    ASSERT_TRUE(scene.SetActiveCamera("default"_str));

    auto layer = owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 1200.0f, 700.0f, 0.0f },
                                                     Eigen::Vector3f { 1.0f, 1.0f, 1.0f },
                                                     Eigen::Vector3f::Zero());
    auto mesh  = owe::SceneRef<owe::SceneMesh>::make();
    mesh->AddMaterial(owe::SceneMaterial {});
    owe::SceneMesh::Submesh submesh;
    submesh.material_slot = u32();
    mesh->Submeshes().push(std::move(submesh));
    layer->AddMesh(mesh.clone());
    scene.RootMut()->AppendChild(layer.clone());
    scene.RebuildResourceIndex();

    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    state->SetOrthographicImplicitParallax(true);
    state->CameraParallax() = { true, 0.5f, 0.0f, 0.36f };
    state->SetOrtho(1920.0f, 1080.0f);
    state->SetPointerInput(0.0, 1.0);
    state->Advance(owe::SceneFrame {});

    auto camera_resolver = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    camera_resolver->Add(String::make("default"_str), camera.clone());

    auto layer_state =
        owe::SceneRef<owe::UniformNodeState>::make(layer.clone(), camera_resolver.clone());
    layer_state->object_id         = i32(1);
    layer_state->parallax.depth    = { 0.0f, 0.0f };
    layer_state->parallax.authored = false;
    state->SetNodeState({ .index = rstd::u32(1), .generation = rstd::u32(1) }, layer_state.clone());

    owe::TransformUniformSource source(state.clone(), layer_state.clone());
    state->CameraParallax().enable = false;
    auto mvp_without_parallax      = scene_test::Capture(
        scene.Runtime().Frame(), source, owe::TransformUniformOutput::ModelViewProjection);
    state->CameraParallax().enable = true;
    auto mvp_with_parallax         = scene_test::Capture(
        scene.Runtime().Frame(), source, owe::TransformUniformOutput::ModelViewProjection);
    ASSERT_GT(mvp_without_parallax.size().to_primitive(), 13u);
    ASSERT_GT(mvp_with_parallax.size().to_primitive(), 13u);
    EXPECT_TRUE(std::abs(mvp_without_parallax[rstd::usize(12)] -
                         mvp_with_parallax[rstd::usize(12)]) > 1e-5f ||
                std::abs(mvp_without_parallax[rstd::usize(13)] -
                         mvp_with_parallax[rstd::usize(13)]) > 1e-5f);
}

TEST(UniformSourceParallax, UnregisteredContainerRootDoesNotPoisonChildren) {
    owe::Scene scene;
    scene.SetOrtho({ i32(3840), i32(2160) });

    auto camera_node =
        owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 1920.0f, 1080.0f, 0.0f },
                                            Eigen::Vector3f { 1.0f, 1.0f, 1.0f },
                                            Eigen::Vector3f::Zero());
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(3840, 2160, -1.0, 1.0));
    camera->AttatchNode(camera_node.as_ptr());
    scene.RegisterCamera(String::make("default"_str), camera.clone());
    ASSERT_TRUE(scene.SetActiveCamera("default"_str));

    auto container = owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 1982.0f, 1053.0f, 0.0f },
                                                         Eigen::Vector3f { 1.0f, 1.0f, 1.0f },
                                                         Eigen::Vector3f::Zero());
    auto child     = owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { -76.0f, -3.0f, 0.0f },
                                                         Eigen::Vector3f { 1.0f, 1.0f, 1.0f },
                                                         Eigen::Vector3f::Zero());
    auto mesh      = owe::SceneRef<owe::SceneMesh>::make();
    mesh->AddMaterial(owe::SceneMaterial {});
    owe::SceneMesh::Submesh submesh;
    submesh.material_slot = u32();
    mesh->Submeshes().push(std::move(submesh));
    child->AddMesh(mesh.clone());
    container->AppendChild(child.clone());
    scene.RootMut()->AppendChild(container.clone());
    scene.RebuildResourceIndex();

    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    state->SetOrthographicImplicitParallax(true);
    state->CameraParallax() = { true, 0.03f, 0.0f, 0.36f };
    state->SetOrtho(3840.0f, 2160.0f);
    state->SetPointerInput(0.0, 1.0);
    state->Advance(owe::SceneFrame {});

    auto camera_resolver = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    camera_resolver->Add(String::make("default"_str), camera.clone());

    auto child_state =
        owe::SceneRef<owe::UniformNodeState>::make(child.clone(), camera_resolver.clone());
    child_state->object_id         = i32(2);
    child_state->parallax.depth    = { -1.12f, -1.36f };
    child_state->parallax.authored = true;
    state->SetNodeState({ .index = rstd::u32(2), .generation = rstd::u32(1) }, child_state.clone());

    owe::TransformUniformSource source(state.clone(), child_state.clone());
    auto                        mvp = scene_test::Capture(
        scene.Runtime().Frame(), source, owe::TransformUniformOutput::ModelViewProjection);

    const Eigen::Vector2f camera_pos { 1920.0f, 1080.0f };
    const Eigen::Vector2f mouse_vec { 691.2f, 388.8f };
    const Eigen::Vector2f depth { -1.12f, -1.36f };
    const Eigen::Vector2f base { 1906.0f, 1050.0f };
    const Eigen::Vector2f offset    = (base - camera_pos + mouse_vec).cwiseProduct(depth) * 0.03f;
    const Eigen::Vector2f final_pos = base + offset;
    const Eigen::Vector2f expected {
        (final_pos.x() - 1920.0f) / 1920.0f,
        (final_pos.y() - 1080.0f) / 1080.0f,
    };

    ASSERT_GT(mvp.size().to_primitive(), 13u);
    EXPECT_NEAR(mvp[rstd::usize(12)], expected.x(), 1e-5f);
    EXPECT_NEAR(mvp[rstd::usize(13)], expected.y(), 1e-5f);
}

TEST(UniformSourceParallax, DisablePropagationBlocksInheritance) {
    owe::Scene scene;
    scene.SetOrtho({ i32(3840), i32(2160) });

    auto camera_node =
        owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 1920.0f, 1080.0f, 0.0f },
                                            Eigen::Vector3f { 1.0f, 1.0f, 1.0f },
                                            Eigen::Vector3f::Zero());
    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakeOrthographic(3840, 2160, -1.0, 1.0));
    camera->AttatchNode(camera_node.as_ptr());
    scene.RegisterCamera(String::make("default"_str), camera.clone());
    ASSERT_TRUE(scene.SetActiveCamera("default"_str));

    auto parent = owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 1982.0f, 1053.0f, 0.0f },
                                                      Eigen::Vector3f { 1.0f, 1.0f, 1.0f },
                                                      Eigen::Vector3f::Zero());
    auto child  = owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { -76.0f, -3.0f, 0.0f },
                                                      Eigen::Vector3f { 1.0f, 1.0f, 1.0f },
                                                      Eigen::Vector3f::Zero());
    auto mesh   = owe::SceneRef<owe::SceneMesh>::make();
    mesh->AddMaterial(owe::SceneMaterial {});
    owe::SceneMesh::Submesh submesh;
    submesh.material_slot = u32();
    mesh->Submeshes().push(std::move(submesh));
    child->AddMesh(mesh.clone());
    parent->AppendChild(child.clone());
    scene.RootMut()->AppendChild(parent.clone());
    scene.RebuildResourceIndex();

    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    state->SetOrthographicImplicitParallax(true);
    state->CameraParallax() = { true, 0.03f, 0.0f, 0.36f };
    state->SetOrtho(3840.0f, 2160.0f);
    state->SetPointerInput(0.0, 1.0);
    state->Advance(owe::SceneFrame {});

    auto camera_resolver = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    camera_resolver->Add(String::make("default"_str), camera.clone());

    auto parent_state =
        owe::SceneRef<owe::UniformNodeState>::make(parent.clone(), camera_resolver.clone());
    parent_state->object_id                      = i32(1);
    parent_state->parallax.depth                 = { -1.56f, -0.79f };
    parent_state->parallax.authored              = true;
    parent_state->propagate_parallax_to_children = false;
    auto child_state =
        owe::SceneRef<owe::UniformNodeState>::make(child.clone(), camera_resolver.clone());
    child_state->object_id         = i32(2);
    child_state->parallax.depth    = { 0.0f, 0.0f };
    child_state->parallax.authored = false;
    state->SetNodeState({ .index = rstd::u32(1), .generation = rstd::u32(1) },
                        parent_state.clone());
    state->SetNodeState({ .index = rstd::u32(2), .generation = rstd::u32(1) }, child_state.clone());

    owe::TransformUniformSource source(state.clone(), child_state.clone());
    auto                        capture_mvp = [&]() {
        return scene_test::Capture(
            scene.Runtime().Frame(), source, owe::TransformUniformOutput::ModelViewProjection);
    };

    parent_state->propagate_parallax_to_children = true;
    auto mvp_inherited                           = capture_mvp();

    parent_state->propagate_parallax_to_children = false;
    auto mvp_blocked                             = capture_mvp();

    ASSERT_GT(mvp_inherited.size().to_primitive(), 13u);
    ASSERT_GT(mvp_blocked.size().to_primitive(), 13u);
    EXPECT_TRUE(std::abs(mvp_inherited[rstd::usize(12)] - mvp_blocked[rstd::usize(12)]) > 1e-5f ||
                std::abs(mvp_inherited[rstd::usize(13)] - mvp_blocked[rstd::usize(13)]) > 1e-5f);
}

TEST(UniformSourceParallax, PerspectiveWithoutAuthoredParallaxDepthSkipsShift) {
    owe::Scene scene;
    scene.SetOrtho({ i32(1920), i32(1080) });

    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(16.0 / 9.0, 0.1, 10000.0, 60.0));
    camera->SetLookAt(Eigen::Vector3d { -1.69, 0.62, 9.29 },
                      Eigen::Vector3d { -1.58, 0.60, 8.30 },
                      Eigen::Vector3d::UnitY());
    scene.RegisterCamera(String::make("default"_str), camera.clone());
    ASSERT_TRUE(scene.SetActiveCamera("default"_str));

    auto layer = owe::SceneRef<owe::SceneNode>::make(Eigen::Vector3f { 0.0f, 0.0f, 3.0f },
                                                     Eigen::Vector3f { 0.0025f, 0.0025f, 5.0f },
                                                     Eigen::Vector3f::Zero());
    auto mesh  = owe::SceneRef<owe::SceneMesh>::make();
    mesh->AddMaterial(owe::SceneMaterial {});
    owe::SceneMesh::Submesh submesh;
    submesh.material_slot = u32();
    mesh->Submeshes().push(std::move(submesh));
    layer->AddMesh(mesh.clone());
    scene.RootMut()->AppendChild(layer.clone());
    scene.RebuildResourceIndex();

    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    state->SetOrthographicImplicitParallax(false);
    state->CameraParallax() = { true, 2.0f, 0.0f, 1.0f };
    state->SetOrtho(1920.0f, 1080.0f);
    state->SetPointerInput(0.0, 1.0);
    state->Advance(owe::SceneFrame {});

    auto camera_resolver = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    camera_resolver->Add(String::make("default"_str), camera.clone());

    auto layer_state =
        owe::SceneRef<owe::UniformNodeState>::make(layer.clone(), camera_resolver.clone());
    layer_state->object_id         = i32(31);
    layer_state->parallax.depth    = { 0.0f, 0.0f };
    layer_state->parallax.authored = false;
    state->SetNodeState({ .index = rstd::u32(1), .generation = rstd::u32(1) }, layer_state.clone());

    owe::TransformUniformSource source(state.clone(), layer_state.clone());
    state->CameraParallax().enable = false;
    auto mvp_without_parallax      = scene_test::Capture(
        scene.Runtime().Frame(), source, owe::TransformUniformOutput::ModelViewProjection);
    state->CameraParallax().enable = true;
    auto mvp_with_parallax         = scene_test::Capture(
        scene.Runtime().Frame(), source, owe::TransformUniformOutput::ModelViewProjection);
    ASSERT_GT(mvp_without_parallax.size().to_primitive(), 13u);
    ASSERT_GT(mvp_with_parallax.size().to_primitive(), 13u);
    EXPECT_NEAR(mvp_without_parallax[rstd::usize(12)], mvp_with_parallax[rstd::usize(12)], 1e-5f);
    EXPECT_NEAR(mvp_without_parallax[rstd::usize(13)], mvp_with_parallax[rstd::usize(13)], 1e-5f);
}

TEST(UniformSourceParallax, PerspectiveWithAuthoredParallaxDepthAppliesShift) {
    owe::Scene scene;
    scene.SetOrtho({ i32(1920), i32(1080) });

    auto camera = owe::SceneRef<owe::SceneCamera>::make(
        owe::SceneCamera::MakePerspective(16.0 / 9.0, 0.1, 10000.0, 60.0));
    camera->SetLookAt(
        Eigen::Vector3d { 0.0, 0.0, 5.0 }, Eigen::Vector3d::Zero(), Eigen::Vector3d::UnitY());
    scene.RegisterCamera(String::make("default"_str), camera.clone());
    ASSERT_TRUE(scene.SetActiveCamera("default"_str));

    auto layer = owe::SceneRef<owe::SceneNode>::make(
        Eigen::Vector3f { 1.0f, 2.0f, -3.0f }, Eigen::Vector3f::Ones(), Eigen::Vector3f::Zero());
    auto mesh = owe::SceneRef<owe::SceneMesh>::make();
    mesh->AddMaterial(owe::SceneMaterial {});
    owe::SceneMesh::Submesh submesh;
    submesh.material_slot = u32();
    mesh->Submeshes().push(std::move(submesh));
    layer->AddMesh(mesh.clone());
    scene.RootMut()->AppendChild(layer.clone());
    scene.RebuildResourceIndex();

    auto state = owe::SceneRef<owe::UniformSceneState>::make(Arc<owe::AudioResponseDemand>::make());
    state->SetOrthographicImplicitParallax(false);
    state->CameraParallax() = { true, 0.5f, 0.0f, 1.0f };
    state->SetOrtho(1920.0f, 1080.0f);
    state->SetPointerInput(0.0, 1.0);
    state->Advance(owe::SceneFrame {});

    auto camera_resolver = owe::SceneRef<owe::UniformCameraResolver>::make(camera.clone());
    camera_resolver->Add(String::make("default"_str), camera.clone());

    auto layer_state =
        owe::SceneRef<owe::UniformNodeState>::make(layer.clone(), camera_resolver.clone());
    layer_state->object_id         = i32(1);
    layer_state->parallax.depth    = { 1.0f, 1.0f };
    layer_state->parallax.authored = true;
    state->SetNodeState({ .index = rstd::u32(1), .generation = rstd::u32(1) }, layer_state.clone());

    owe::TransformUniformSource source(state.clone(), layer_state.clone());
    state->CameraParallax().enable = false;
    auto mvp_without_parallax      = scene_test::Capture(
        scene.Runtime().Frame(), source, owe::TransformUniformOutput::ModelViewProjection);
    state->CameraParallax().enable = true;
    auto mvp_with_parallax         = scene_test::Capture(
        scene.Runtime().Frame(), source, owe::TransformUniformOutput::ModelViewProjection);
    ASSERT_GT(mvp_without_parallax.size().to_primitive(), 13u);
    ASSERT_GT(mvp_with_parallax.size().to_primitive(), 13u);
    EXPECT_TRUE(std::abs(mvp_without_parallax[rstd::usize(12)] -
                         mvp_with_parallax[rstd::usize(12)]) > 1e-5f ||
                std::abs(mvp_without_parallax[rstd::usize(13)] -
                         mvp_with_parallax[rstd::usize(13)]) > 1e-5f);
}
