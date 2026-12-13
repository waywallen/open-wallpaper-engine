module;
#include <rstd/macro.hpp>

export module wescene.image_animation;
import rstd;
import vrento;
import wavsen.image;
import wescene.texture_memory;
import wescene.video_error;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;

export namespace owe
{
struct AnimationSource {
    wavsen::image::PreparedImage image;
    TextureMemoryOptions         memory;
};

class ImageAnimation {
    using Frame     = wavsen::image::DecodedImage;
    using Control   = Option<Arc<dyn<vrento::VideoPlayback>>>;
    using Error     = video::MediaError;
    using Operation = video::MediaOperation;

    enum class Position
    {
        InFrame,
        Seeking,
        PausedAtEnd,
        Ended
    };

public:
    static auto Open(const AnimationSource& source, Control control = None())
        -> Result<ImageAnimation, Error> {
        auto budget = wavsen::image::Budget::try_make(usize::MAX, source.memory.bytes.clone());
        if (budget.is_err()) return Err(Error::decoder(Operation::Open, "image budget"_Str));
        auto cancel = wavsen::image::Cancellation::make();
        if (cancel.is_err()) return Err(Failure(Operation::Open, cancel.unwrap_err()));
        auto session = source.image.open_animation(rstd::move(budget).unwrap(), *cancel);
        if (session.is_err()) return Err(Failure(Operation::Open, session.unwrap_err()));
        return Ok(ImageAnimation(rstd::move(session).unwrap(), rstd::move(control)));
    }

    auto Advance(double seconds) -> Result<Option<Frame>, Error> {
        const auto state = control_ ? (*control_)->Snapshot() : vrento::VideoPlaybackSnapshot {};
        if (state.seek_sequence != sequence_) {
            const bool initialized = end_us_ > f64();
            if (initialized && ! single_) rstd_try(Rewind());
            sequence_ = state.seek_sequence;
            time_us_  = state.seek_seconds.max(f64()) * f64(1e6);
            position_ = initialized ? Position::Seeking : Position::InFrame;
            due_      = None();
        }
        if (position_ == Position::Ended || (position_ == Position::PausedAtEnd && ! state.playing))
            return Ok(None<Frame>());
        if (state.playing && seconds > 0 && position_ != Position::Seeking)
            time_us_ += f64(seconds) * state.rate * f64(1e6);

        // Keep the last frame on screen until its own delay expires, including at EOF.
        int decoded = 0;
        while (decoded < 4 && time_us_ >= end_us_) {
            if (! single_ && position_ != Position::PausedAtEnd) {
                auto next = session_.next({ .output = wavsen::image::DecodeOutput::StraightRgba8 });
                if (next.is_err()) return Err(Failure(Operation::Decode, next.unwrap_err()));
                auto frame = rstd::move(next).unwrap();
                if (frame) {
                    ++decoded;
                    end_us_ += f64(frame->duration_us.to_primitive());
                    due_ = rstd::move(frame);
                    continue;
                }
                if (end_us_ <= f64())
                    return Err(Error::decoder(Operation::Decode, "empty animation"_Str));
                duration_ = Some(end_us_ / f64(1e6));
                single_   = session_.info().frame_count == u64(1);
            }
            if (state.playing && control_) (*control_)->PublishEnded(sequence_);
            if (! state.playing || ! state.loop || single_) {
                time_us_  = end_us_;
                position_ = state.playing ? Position::Ended : Position::PausedAtEnd;
                break;
            }
            time_us_ -= (time_us_ / end_us_).floor() * end_us_;
            if (position_ == Position::PausedAtEnd) position_ = Position::InFrame;
            rstd_try(Rewind());
        }
        // A seek may take several ticks. Publish only the requested frame.
        if (position_ == Position::Seeking) {
            if (time_us_ >= end_us_) return Ok(None<Frame>());
            position_ = Position::InFrame;
        }
        if (control_) (*control_)->PublishTime(time_us_ / f64(1e6), duration_);
        return Ok(due_.take());
    }

private:
    ImageAnimation(wavsen::image::ImageSession session, Control control)
        : session_(rstd::move(session)), control_(rstd::move(control)) {}
    static auto Failure(Operation operation, wavsen::image::Error error) -> Error {
        return Error::decoder(operation, rstd::format("animation error {}", int(error)));
    }
    auto Rewind() -> Result<empty, Error> {
        auto reset = session_.reset();
        if (reset.is_err()) return Err(Failure(Operation::Seek, reset.unwrap_err()));
        end_us_ = f64();
        return Ok(empty {});
    }

    wavsen::image::ImageSession session_;
    Control                     control_;
    Option<Frame>               due_;
    f64                         time_us_ {}, end_us_ {};
    Option<f64>                 duration_;
    u64                         sequence_ {};
    Position                    position_ { Position::InFrame };
    bool                        single_ {};
};
} // namespace owe
