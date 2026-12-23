export module wescene.media;
export import owe.media_control;
import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;

export namespace owe
{

inline constexpr auto MediaShortcutPrefix = "waywallen.media_shortcut."_str;
using MediaControlCallback                = rstd::sync::Arc<dyn<Fn<bool(MediaControl)>>>;

struct MediaTimeline {
    f64 position {};
    f64 duration {};

    static auto from_seconds(f64 position, f64 duration) -> Option<MediaTimeline> {
        if (! position.is_finite() || ! duration.is_finite() || position < f64() ||
            duration <= f64())
            return None();
        return Some(MediaTimeline { rstd::min(position, duration), duration });
    }

    friend bool operator==(const MediaTimeline&, const MediaTimeline&) = default;
};

struct MediaStatus {
    rstd::uint32_t        state {};
    String                title;
    String                artist;
    String                album;
    String                album_artist;
    String                art_url;
    String                previous_art_url;
    Option<MediaTimeline> timeline;

    auto clone() const -> MediaStatus {
        return { state,
                 title.clone(),
                 artist.clone(),
                 album.clone(),
                 album_artist.clone(),
                 art_url.clone(),
                 previous_art_url.clone(),
                 timeline };
    }
};

} // namespace owe
