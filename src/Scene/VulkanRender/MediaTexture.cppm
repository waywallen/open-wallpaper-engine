export module wescene.media_texture;
import rstd;
import vrento;
export import wescene.video_error;

using namespace rstd::prelude;
using rstd::sync::Arc;
using vrento::vulkan::TextureContext;
namespace tex = vrento::texture;

export namespace owe::video
{
enum class MediaSourceKind
{
    Unknown,
    Software,
    VulkanShared,
    VaapiDrm,
    VideoToolbox,
    Animation,
};

struct MediaTextureProducer {
    using Trait                  = MediaTextureProducer;
    static constexpr bool direct = false;
    template<typename Self, typename = void>
    struct Api {
        using Trait = MediaTextureProducer;
        auto Pump(TextureContext& context, double seconds) const -> Result<bool, MediaError> {
            return rstd::trait_call<0>(this, context, seconds);
        }
        auto ContentRevision() const -> u64 { return rstd::trait_call<1>(this); }
        auto SourceKind() const -> MediaSourceKind { return rstd::trait_call<2>(this); }
    };
    template<typename T>
    using Funcs = rstd::TraitFuncs<&T::Pump, &T::ContentRevision, &T::SourceKind>;
};

struct PreparedMediaTexture {
    tex::TextureViewRef            view;
    tex::SamplerRef                sampler;
    Vec<tex::TextureUpload>        uploads;
    Arc<dyn<MediaTextureProducer>> producer;
};
} // namespace owe::video
