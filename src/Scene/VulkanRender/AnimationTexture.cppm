module;
#include <rstd/macro.hpp>

export module wescene.animation_texture;
import rstd;
import rstd.log;
import vrento;
import wavsen.image;
import wescene.image_animation;
import wescene.media_texture;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;
namespace tex = vrento::texture;
using vrento::vulkan::TextureContext;

namespace owe::video
{
auto FrameUpload(tex::TextureViewRef view, wavsen::image::DecodedImage frame)
    -> Result<tex::TextureUpload, MediaError> {
    const auto extent = view.texture().description().extent;
    if (frame.width != u32(extent.width) || frame.height != u32(extent.height))
        return Err(
            MediaError { MediaOperation::Decode, MediaCause::Invalid("animation extent"_Str) });

    // Keep the decoded allocation alive until the transfer has consumed its bytes.
    auto                image = Arc<vrento::Image>::make();
    vrento::Image::Slot slot;
    slot.width  = extent.width;
    slot.height = extent.height;
    vrento::ImageData mip { .width = slot.width, .height = slot.height };
    mip.size     = isize(frame.pixels.size().to_primitive());
    auto* pixels = frame.pixels.data_mut();
    mip.data     = vrento::ImageDataPtr(pixels, [owner = rstd::move(frame.pixels)](rstd::uint8_t*) {
    });
    slot.mipmaps.push(rstd::move(mip));
    image.get_mut().unwrap()->slots.push(rstd::move(slot));
    auto bytes = tex::TextureUploadPayload::FromImage(rstd::move(image), usize(), usize());
    if (bytes.is_err()) return Err(MediaError::texture(bytes.unwrap_err()));
    tex::TextureUpload upload;
    upload.target    = rstd::move(view);
    upload.width     = extent.width;
    upload.height    = extent.height;
    upload.row_pitch = frame.stride.to_primitive();
    upload.bytes     = rstd::move(bytes).unwrap();
    return Ok(rstd::move(upload));
}

struct AnimationTexture {
    ImageAnimation             animation;
    tex::TextureViewRef        view;
    tex::SamplerRef            sampler;
    Option<tex::TextureUpload> pending;
    u64                        revision { 1 };

    auto Submit(TextureContext& context) -> Result<empty, tex::Error> {
        auto work = rstd_try(context.Begin());
        rstd_try(work.commands()->Upload(pending->clone()));
        rstd_try(work.commands()->UseSampledView(view, sampler, tex::Stages::Fragment));
        rstd_try(context.Submit(rstd::move(work)));
        return Ok(empty {});
    }
    auto Pump(TextureContext& context, double seconds) -> Result<bool, MediaError> {
        auto frame = rstd_try(animation.Advance(seconds));
        if (frame) pending = Some(rstd_try(FrameUpload(view, rstd::move(*frame))));
        if (! pending) return Ok(false);
        auto result = Submit(context);
        if (result.is_err()) {
            auto error = result.unwrap_err();
            if (error.kind == tex::ErrorKind::Busy) return Ok(false);
            return Err(MediaError::texture(rstd::move(error)));
        }
        pending = None();
        ++revision;
        return Ok(true);
    }
};
} // namespace owe::video

namespace rstd
{
template<>
struct Impl<owe::video::MediaTextureProducer, Box<sync::Mutex<owe::video::AnimationTexture>>>
    : ImplBase<Box<sync::Mutex<owe::video::AnimationTexture>>> {
    auto Pump(TextureContext& context, double seconds) const
        -> Result<bool, owe::video::MediaError> {
        return self()->lock().unwrap()->Pump(context, seconds);
    }
    auto ContentRevision() const -> u64 { return self()->lock().unwrap()->revision; }
    auto SourceKind() const -> owe::video::MediaSourceKind {
        return owe::video::MediaSourceKind::Animation;
    }
};
} // namespace rstd

export namespace owe::video
{
auto PrepareAnimation(TextureContext& context, const vrento::Image& image,
                      Option<Arc<dyn<vrento::VideoPlayback>>> playback)
    -> Result<PreparedMediaTexture, MediaError> {
    auto source = image.ProducerSource<AnimationSource>();
    if (! source || image.slots.len() != usize(1))
        return Err(
            MediaError { MediaOperation::Open, MediaCause::Invalid("animation source"_Str) });
    auto animation = rstd_try(ImageAnimation::Open(**source, rstd::move(playback)));
    auto frame     = rstd_try(animation.Advance(0));
    if (! frame)
        return Err(MediaError { MediaOperation::Decode, MediaCause::Invalid("first frame"_Str) });
    auto descriptors = tex::describe_image(image);
    if (descriptors.is_err()) return Err(MediaError::texture(descriptors.unwrap_err()));
    auto texture = context.CreateTexture((*descriptors)[usize()]);
    if (texture.is_err()) return Err(MediaError::texture(texture.unwrap_err()));
    auto view = context.CreateView(texture.unwrap(), {});
    if (view.is_err()) return Err(MediaError::texture(view.unwrap_err()));
    auto sampler = context.CreateSampler({ image.header.sample });
    if (sampler.is_err()) return Err(MediaError::texture(sampler.unwrap_err()));
    Vec<tex::TextureUpload> uploads;
    uploads.push(rstd_try(FrameUpload(*view, rstd::move(*frame))));
    auto producer =
        Arc<dyn<MediaTextureProducer>>::make(Box<rstd::sync::Mutex<AnimationTexture>>::make(
            AnimationTexture { rstd::move(animation), *view, *sampler }));
    rstd_debug("prepared RGBA animation {}", image.key);
    return Ok(PreparedMediaTexture { *view, *sampler, rstd::move(uploads), rstd::move(producer) });
}
} // namespace owe::video
