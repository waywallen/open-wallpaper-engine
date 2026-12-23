#include <rstd/macro.hpp>
#include <rstd/test/gtest.hpp>
import rstd;
import rstd.test;
import vrento;
import wavsen.image;
import wescene.image_animation;
import wescene.animation_texture;
import wescene.video;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;
namespace tex   = vrento::texture;
namespace vk    = vrento::vulkan;
namespace media = owe::video;
namespace owe_test::video
{
struct Playback {
    struct State {
        vrento::VideoPlaybackSnapshot snapshot;
        f64                           current;
        Option<f64>                   duration;
        u64                           ended_count {};
    };
    mutable rstd::sync::Mutex<State> state;
    auto                             Snapshot() const -> vrento::VideoPlaybackSnapshot {
        return state.lock().unwrap()->snapshot;
    }
    void PublishTime(f64 time, Option<f64> length) const {
        auto locked      = state.lock().unwrap();
        locked->current  = time;
        locked->duration = length;
    }
    void PublishEnded(u64 sequence) const {
        auto locked = state.lock().unwrap();
        if (locked->snapshot.seek_sequence != sequence) return;
        ++locked->ended_count;
        if (! locked->snapshot.loop) locked->snapshot.playing = false;
    }
};
} // namespace owe_test::video
namespace rstd
{
template<>
struct Impl<vrento::VideoPlayback, Arc<owe_test::video::Playback>>
    : ImplBase<Arc<owe_test::video::Playback>> {
    auto Snapshot() const -> vrento::VideoPlaybackSnapshot { return self()->Snapshot(); }
    void PublishTime(f64 time, Option<f64> duration) const { self()->PublishTime(time, duration); }
    void PublishEnded(u64 sequence) const { self()->PublishEnded(sequence); }
};
} // namespace rstd

namespace owe_test::video
{
auto MakeAnimationSource(int frames = 2) -> owe::AnimationSource {
    // Alternate transparent (50 ms) and red (500 ms) frames on a 1x1 canvas.
    constexpr unsigned char header[] { 'G',  'I', 'F', '8', '9', 'a', 1,   0, 1, 0,
                                       0x80, 0,   0,   0,   0,   0,   255, 0, 0 };
    constexpr unsigned char transparent[] { 0x21, 0xf9, 4, 9, 5, 0, 0, 0, 0x2c, 0, 0, 0,
                                            0,    1,    0, 1, 0, 0, 2, 2, 0x44, 1, 0 };
    constexpr unsigned char red[] { 0x21, 0xf9, 4, 4, 50, 0, 0, 0, 0x2c, 0, 0, 0,
                                    0,    1,    0, 1, 0,  0, 2, 2, 0x4c, 1, 0 };
    Vec<u8>                 input;
    auto                    append = [&](const auto& bytes) {
        for (auto value : bytes) input.push(u8(value));
    };
    append(header);
    for (int i = 0; i < frames; ++i) append(i % 2 == 0 ? transparent : red);
    input.push(u8(0x3b));
    auto source =
        wavsen::image::Source::memory(rstd::bytes::Bytes::from_vec(rstd::move(input))).unwrap();
    auto prepared = wavsen::image::PreparedImage::open(rstd::move(source),
                                                       wavsen::image::Cancellation::make().unwrap())
                        .unwrap();
    return { rstd::move(prepared), {} };
}

TEST(ImageAnimation, FrameDelaysLoopAndSeekRespectPlaybackControls) {
    auto control = Arc<Playback>::make();
    auto player =
        owe::ImageAnimation::Open(MakeAnimationSource(),
                                  Some(Arc<dyn<vrento::VideoPlayback>>::make(control.clone())))
            .unwrap();
    auto first = player.Advance(0).unwrap().unwrap();
    EXPECT_EQ(first.pixels.data()[3], 0);
    EXPECT_TRUE(player.Advance(0.049).unwrap().is_none());
    auto second = player.Advance(0.001).unwrap().unwrap();
    EXPECT_EQ(second.pixels.data()[0], 255);
    EXPECT_EQ(second.pixels.data()[3], 255);
    control->state.lock().unwrap()->snapshot.playing = false;
    EXPECT_TRUE(player.Advance(4.0).unwrap().is_none());
    EXPECT_EQ(control->state.lock().unwrap()->current, f64(0.05));
    {
        auto state              = control->state.lock().unwrap();
        state->snapshot.playing = true;
        state->snapshot.rate    = f64(2);
    }
    EXPECT_TRUE(player.Advance(0.249).unwrap().is_none());
    EXPECT_EQ(player.Advance(0.001).unwrap().unwrap().index, u64());
    {
        auto state = control->state.lock().unwrap();
        EXPECT_EQ(state->ended_count, u64(1));
        EXPECT_EQ(*state->duration, f64(0.55));
        EXPECT_EQ(state->current, f64());
        state->snapshot.playing      = false;
        state->snapshot.seek_seconds = f64(0.2);
        ++state->snapshot.seek_sequence;
    }
    EXPECT_EQ(player.Advance(0).unwrap().unwrap().index, u64(1));
    {
        auto state = control->state.lock().unwrap();
        EXPECT_EQ(state->current, f64(0.2));
        state->snapshot.loop    = false;
        state->snapshot.playing = true;
    }
    EXPECT_TRUE(player.Advance(0.2).unwrap().is_none());
    EXPECT_TRUE(player.Advance(1.0).unwrap().is_none());
    auto state = control->state.lock().unwrap();
    EXPECT_EQ(state->current, *state->duration);
    EXPECT_EQ(state->ended_count, u64(2));
    EXPECT_FALSE(state->snapshot.playing);
}

TEST(ImageAnimation, PausedSeekSkipsIntermediateFramesAndClampsAtEnd) {
    auto control = Arc<Playback>::make();
    auto player =
        owe::ImageAnimation::Open(MakeAnimationSource(8),
                                  Some(Arc<dyn<vrento::VideoPlayback>>::make(control.clone())))
            .unwrap();
    EXPECT_EQ(player.Advance(0).unwrap().unwrap().index, u64());
    {
        auto state                   = control->state.lock().unwrap();
        state->snapshot.playing      = false;
        state->snapshot.seek_seconds = f64(1.2);
        ++state->snapshot.seek_sequence;
    }
    EXPECT_TRUE(player.Advance(0).unwrap().is_none());
    EXPECT_EQ(player.Advance(0).unwrap().unwrap().index, u64(5));
    {
        auto state                   = control->state.lock().unwrap();
        state->snapshot.seek_seconds = f64(3.0);
        ++state->snapshot.seek_sequence;
    }
    EXPECT_TRUE(player.Advance(0).unwrap().is_none());
    EXPECT_TRUE(player.Advance(0).unwrap().is_none());
    EXPECT_EQ(player.Advance(0).unwrap().unwrap().index, u64(7));
    EXPECT_TRUE(player.Advance(0).unwrap().is_none());
    {
        auto state = control->state.lock().unwrap();
        EXPECT_EQ(state->current, f64(2.2));
        EXPECT_EQ(state->ended_count, u64());
        state->snapshot.playing = true;
    }
    EXPECT_EQ(player.Advance(0).unwrap().unwrap().index, u64());
    EXPECT_EQ(control->state.lock().unwrap()->ended_count, u64(1));
}

TEST(ImageAnimation, LoopBoundaryDoesNotSpendAFrameOnEof) {
    auto player = owe::ImageAnimation::Open(MakeAnimationSource(4)).unwrap();
    EXPECT_EQ(player.Advance(0).unwrap().unwrap().index, u64());
    EXPECT_EQ(player.Advance(1.1).unwrap().unwrap().index, u64());
}

TEST(ImageAnimation, SingleFrameIsNeverUploadedAgain) {
    auto player = owe::ImageAnimation::Open(MakeAnimationSource(1)).unwrap();
    EXPECT_TRUE(player.Advance(0).unwrap().is_some());
    EXPECT_TRUE(player.Advance(0.05).unwrap().is_none());
    EXPECT_TRUE(player.Advance(10.0).unwrap().is_none());
}

TEST(ImageAnimation, UpdatesOneRgbaTextureWithoutPaddingOrLosingBusyFrames) {
    auto session =
        vk::DeviceSession::create({ .api_version = VK_API_VERSION_1_3, .validation = true })
            .unwrap();
    auto          context = vk::TextureContext::create(session).unwrap();
    vrento::Image image;
    image.header.kind     = vrento::ImageKind::Dynamic;
    image.producer_source = Some(Box<dyn<rstd::any::Any>>::make(MakeAnimationSource()));
    vrento::Image::Slot slot;
    slot.width = slot.height = 1;
    slot.mipmaps.push(vrento::ImageData { .width = 1, .height = 1 });
    image.slots.push(rstd::move(slot));
    auto prepared = media::PrepareAnimation(context, image, None()).unwrap();
    auto identity = prepared.view.texture().identity();
    EXPECT_EQ(prepared.producer->SourceKind(), media::MediaSourceKind::Animation);
    EXPECT_EQ(prepared.view.texture().description().extent.width, 1u);
    EXPECT_EQ(prepared.view.texture().description().extent.height, 1u);
    auto& upload = prepared.uploads[usize()];
    EXPECT_EQ(upload.bytes[usize(3)], u8());
    auto initial = context.Begin().unwrap();
    initial.commands()->Upload(rstd::move(upload)).unwrap();
    initial.commands()
        ->UseSampledView(prepared.view, prepared.sampler, tex::Stages::Fragment)
        .unwrap();
    context.wait(context.Submit(rstd::move(initial)).unwrap()).unwrap();
    auto blocked = context
                       .BeginProducerWrite({
                           .view  = prepared.view,
                           .final = { tex::Access::Sampled, tex::Stages::Fragment },
                           .owner = Arc<dyn<rstd::any::Any>>::make(u32()),
                       })
                       .unwrap();
    EXPECT_FALSE(prepared.producer->Pump(context, 0.05).unwrap());
    blocked.cancel();
    EXPECT_TRUE(prepared.producer->Pump(context, 0.0).unwrap());
    EXPECT_FALSE(prepared.producer->Pump(context, 0.1).unwrap());
    EXPECT_TRUE(prepared.producer->Pump(context, 0.4).unwrap());
    EXPECT_EQ(prepared.producer->ContentRevision(), u64(3));
    EXPECT_TRUE(prepared.view.texture().identity() == identity);
    auto sample = context.Begin().unwrap();
    sample.commands()
        ->UseSampledView(prepared.view, prepared.sampler, tex::Stages::Fragment)
        .unwrap();
    context.wait(context.Submit(rstd::move(sample)).unwrap()).unwrap();
    context.Poll().unwrap();
    EXPECT_EQ(session.validation_errors(), 0);
}

TEST(MediaRegistry, ContinuousPlaybackKeepsStableTexture) {
    auto path = rstd::env::var("VR_TEST_VIDEO"_str);
    if (path.is_err()) GTEST_SKIP();
    auto                     width  = rstd::env::var("VR_TEST_VIDEO_WIDTH"_str).unwrap();
    auto                     height = rstd::env::var("VR_TEST_VIDEO_HEIGHT"_str).unwrap();
    auto                     hwdec  = rstd::env::var("VR_TEST_VIDEO_HWDEC"_str).unwrap();
    array<vk::Extension, 13> extensions {
        vk::Extension { true, "VK_KHR_external_memory_fd"_str },
        vk::Extension { true, "VK_KHR_external_semaphore_fd"_str },
        vk::Extension { false, "VK_KHR_synchronization2"_str },
        vk::Extension { false, "VK_EXT_external_memory_dma_buf"_str },
        vk::Extension { false, "VK_KHR_image_format_list"_str },
        vk::Extension { false, "VK_EXT_image_drm_format_modifier"_str },
        vk::Extension { false, "VK_EXT_queue_family_foreign"_str },
        vk::Extension { false, "VK_KHR_video_queue"_str },
        vk::Extension { false, "VK_KHR_video_decode_queue"_str },
        vk::Extension { false, "VK_KHR_video_decode_h264"_str },
        vk::Extension { false, "VK_KHR_video_decode_h265"_str },
        vk::Extension { false, "VK_EXT_descriptor_buffer"_str },
        vk::Extension { false, "VK_EXT_shader_object"_str },
    };
    auto session = vk::DeviceSession::create({ .device_extensions = extensions.as_slice(),
                                               .api_version       = VK_API_VERSION_1_3,
                                               .validation        = true })
                       .unwrap();
    auto context = vk::TextureContext::create(session).unwrap();
    media::MediaRegistry media(session, { hwdec.clone(), {} });
    auto                 physical_path = rstd::path::PathBuf::from(path->as_str());
    auto                 file          = rstd::fs::File::open(physical_path.as_path()).unwrap();
    auto                 size          = file.metadata().unwrap().len();
    auto                 source        = rstd::io::SharedReadAt::make(rstd::move(file));
    auto                 owned_image   = Arc<vrento::Image>::make();
    auto&                image         = *owned_image.get_mut().unwrap();
    image.header.kind                  = vrento::ImageKind::Video;
    image.key                          = "playback"_Str;
    vrento::Image::Slot slot;
    slot.width  = rstd::from_str<i32>(width.as_str()).unwrap().to_primitive();
    slot.height = rstd::from_str<i32>(height.as_str()).unwrap().to_primitive();
    vrento::ImageData data;
    data.width        = slot.width;
    data.height       = slot.height;
    data.video_source = Some(rstd::io::ReadRange::make(rstd::move(source), u64(), size).unwrap());
    slot.mipmaps.push(rstd::move(data));
    image.slots.push(rstd::move(slot));
    auto control                                     = Arc<Playback>::make();
    control->state.lock().unwrap()->snapshot.playing = false;
    auto playback    = Arc<dyn<vrento::VideoPlayback>>::make(control.clone());
    auto preparation = media.Prepare(context, image, Some(playback.clone()));
    if (preparation.is_err())
        rstd::io::eprintln("media preparation failed: {}", preparation.as_ref().unwrap_err());
    auto prepared = rstd::move(preparation).unwrap();
    auto identity = prepared.view.texture().identity();
    auto initial  = context.Begin().unwrap();
    for (auto& upload : prepared.uploads) initial.commands()->Upload(rstd::move(upload)).unwrap();
    initial.commands()
        ->UseSampledView(prepared.view, prepared.sampler, tex::Stages::Fragment)
        .unwrap();
    context.wait(context.Submit(rstd::move(initial)).unwrap()).unwrap();
    auto expected = hwdec.as_str() == "none"_str     ? media::MediaSourceKind::Software
                    : hwdec.as_str() == "vulkan"_str ? media::MediaSourceKind::VulkanShared
                                                     : media::MediaSourceKind::VaapiDrm;
    rstd_assert(prepared.producer->SourceKind() == expected);
    auto tick = [&] {
        prepared.producer->Pump(context, 1.0 / 30.0).unwrap();
        vrento::fg::FrameGraphBuilder builder(1);
        auto                          input = builder.import_resource({ .id = { 1, 1 } }).unwrap();
        auto                          id    = builder.add_pass({ 1 }, { 1 }).unwrap();
        auto                  use = builder.read(id, input, Some(vk::GraphRange {})).unwrap();
        vk::PassExecutionInfo pass { .id = id, .kind = vk::texture_sampled_kind, .queue = { 1 } };
        pass.uses.push({ input.resource,
                         input.version,
                         vk::GraphAccess::Read,
                         vk::PassUsage::Sampled,
                         vk::PassStages::Fragment,
                         {},
                         use });
        Vec<vk::PassExecutionInfo> passes;
        passes.push(rstd::move(pass));
        auto set =
            vk::VulkanPassSet::associate(rstd::move(builder).finish().unwrap(), rstd::move(passes))
                .unwrap();
        vk::GraphBindings bindings(set.binding_layout());
        bindings
            .bind({ set.frame_graph().version_index(input) },
                  Arc<dyn<vk::GraphBinding>>::make(vk::GraphTextureBinding(prepared.view)))
            .unwrap();
        vk::VulkanPassBackends backends;
        vk::register_texture_passes(backends).unwrap();
        auto graph   = vk::PreparedGraphProgram::prepare(
                           session, rstd::move(set), rstd::move(bindings), backends)
                           .unwrap();
        auto sampled = context.Begin().unwrap();
        graph.record(sampled).unwrap();
        context.wait(context.Submit(rstd::move(sampled)).unwrap()).unwrap();
        context.Poll().unwrap();
        rstd_assert(prepared.view.texture().identity() == identity);
    };
    auto blocked = context
                       .BeginProducerWrite({
                           .view  = prepared.view,
                           .final = { tex::Access::Sampled, tex::Stages::Fragment },
                           .owner = Arc<dyn<rstd::any::Any>>::make(control.clone()),
                       })
                       .unwrap();
    for (unsigned attempt {}; attempt < 2; ++attempt)
        rstd_assert(! prepared.producer->Pump(context, 1.0 / 30.0).unwrap());
    rstd_assert(prepared.producer->ContentRevision() == u64());
    blocked.cancel();
    tick();
    rstd_assert(prepared.producer->ContentRevision() != u64());
    auto first_frame = prepared.producer->ContentRevision();
    for (unsigned frame {}; frame < 4; ++frame) tick();
    rstd_assert(prepared.producer->ContentRevision() == first_frame);
    f64 seek_target;
    {
        auto state = control->state.lock().unwrap();
        rstd_assert(state->current == f64());
        seek_target = f64(0.5).min(*state->duration * f64(0.5));
        ++state->snapshot.seek_sequence;
        state->snapshot.seek_seconds = seek_target;
    }
    for (unsigned frame {}; frame < 60 && prepared.producer->ContentRevision() == first_frame;
         ++frame)
        tick();
    rstd_assert(prepared.producer->ContentRevision() != first_frame);
    rstd_assert(control->state.lock().unwrap()->current == seek_target);
    auto seek_frame = prepared.producer->ContentRevision();
    for (unsigned frame {}; frame < 4; ++frame) tick();
    rstd_assert(prepared.producer->ContentRevision() == seek_frame);
    rstd_assert(control->state.lock().unwrap()->ended_count == u64());
    control->state.lock().unwrap()->snapshot.playing = true;
    for (unsigned frame {}; frame < 12; ++frame) tick();
    rstd_assert(prepared.producer->ContentRevision() != u64());
    control->state.lock().unwrap()->snapshot.playing = false;
    auto paused                                      = prepared.producer->ContentRevision();
    for (unsigned frame {}; frame < 4; ++frame) tick();
    rstd_assert(prepared.producer->ContentRevision() == paused);
    {
        auto state              = control->state.lock().unwrap();
        state->snapshot.playing = true;
        ++state->snapshot.seek_sequence;
        state->snapshot.seek_seconds = *state->duration - f64(0.2);
    }
    bool looped {};
    for (unsigned frame {}; frame < 30; ++frame) {
        tick();
        if (control->state.lock().unwrap()->current < f64(1.0)) looped = true;
    }
    rstd_assert(looped);
    u64 before_end;
    {
        auto state = control->state.lock().unwrap();
        rstd_assert(state->ended_count > u64());
        before_end              = state->ended_count;
        state->snapshot.loop    = false;
        state->snapshot.playing = true;
        ++state->snapshot.seek_sequence;
        state->snapshot.seek_seconds = *state->duration - f64(0.15);
    }
    for (unsigned frame {}; frame < 30; ++frame) tick();
    {
        auto state = control->state.lock().unwrap();
        rstd_assert(! state->snapshot.playing);
        rstd_assert(state->ended_count == before_end + u64(1));
        rstd_assert(state->current == *state->duration);
    }
    auto last_frame = prepared.producer->ContentRevision();
    for (unsigned frame {}; frame < 4; ++frame) tick();
    rstd_assert(prepared.producer->ContentRevision() == last_frame);
    rstd_assert(control->state.lock().unwrap()->ended_count == before_end + u64(1));
    media.Drain(u64(5'000'000'000)).unwrap();
    media.Clear();
    vrento::resource_registry::ResourceRegistries registries;
    registries.TryInitialize(session).unwrap();
    auto& textures = registries.Textures();
    textures
        .SetProducerFactory(Arc<dyn<vrento::resource_registry::TextureProducerFactory>>::make(
            owe::video::WavsenTextureFactory(session, { hwdec.clone(), {} })))
        .unwrap();
    auto imported = textures.CreateImportedTexture(owned_image.clone(), None()).unwrap();
    textures.Flush().unwrap();
    textures.WaitForUploads(5'000'000'000).unwrap();
    for (unsigned frame {}; frame < 4; ++frame)
        imported.allocation->Pump(textures.Context(), 1.0 / 30.0).unwrap();
    textures.ClearProducers();
    imported.allocation->Pump(textures.Context(), 1.0 / 30.0).unwrap();
    textures.DrainProducers(u64(5'000'000'000)).unwrap();
    registries.Reset();
    imported.allocation.reset();
    context.Poll().unwrap();
    rstd_assert(session.validation_errors() == 0);
}
TEST(MediaRegistry, OpenFailureOwnsDecoderDiagnostic) {
    array<vk::Extension, 2> extensions { vk::Extension { true, "VK_KHR_external_memory_fd"_str },
                                         vk::Extension { true,
                                                         "VK_KHR_external_semaphore_fd"_str } };
    auto session = vk::DeviceSession::create({ .device_extensions = extensions.as_slice(),
                                               .api_version       = VK_API_VERSION_1_3,
                                               .validation        = true })
                       .unwrap();
    auto context = vk::TextureContext::create(session).unwrap();
    media::MediaRegistry media(session, { "none"_Str, {} });
    auto                 dir = rstd::fs::TempDir::make("vrento-invalid-video"_str).unwrap();
    auto                 path =
        rstd::path::PathBuf::from(dir.path().as_os_str().to_os_string()).join("invalid.bin"_str);
    rstd::fs::write(path.as_path(), "not a video"_str.as_bytes()).unwrap();
    auto          file = rstd::fs::File::open(path.as_path()).unwrap();
    auto          size = file.metadata().unwrap().len();
    vrento::Image input;
    input.header.kind = vrento::ImageKind::Video;
    input.key         = "invalid-video"_Str;
    vrento::Image::Slot slot;
    slot.width  = 16;
    slot.height = 16;
    vrento::ImageData data;
    data.width  = 16;
    data.height = 16;
    data.video_source =
        Some(rstd::io::ReadRange::make(rstd::io::SharedReadAt::make(rstd::move(file)), u64(), size)
                 .unwrap());
    slot.mipmaps.push(rstd::move(data));
    input.slots.push(rstd::move(slot));
    auto failed = media.Prepare(context, input);
    ASSERT_TRUE(failed.is_err());
    auto error = failed.unwrap_err();
    EXPECT_EQ(error.operation, media::MediaOperation::Open);
    ASSERT_TRUE(error.cause.is_Decoder());
    EXPECT_FALSE(error.cause.as_Decoder().message.is_empty());
    auto failure = media::ResourceFailure(rstd::move(error));
    media.Clear();
    auto source = failure.source->as_External().source.deref();
    auto saved  = rstd::error::downcast_ref<media::MediaError>(source);
    ASSERT_TRUE(saved.is_some());
    EXPECT_FALSE((*saved)->cause.as_Decoder().message.is_empty());
    EXPECT_EQ(session.validation_errors(), 0u);
}

} // namespace owe_test::video
