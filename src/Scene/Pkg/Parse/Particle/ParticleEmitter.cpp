module wescene.pkg.parse;

import eigen;
import rstd;
import rstd.cppstd;
import wescene.core;
import wescene.particle;
import wescene.particle.program;
import wescene.utils;

using namespace rstd::prelude;
using namespace owe;

namespace
{

auto EmitCount(f64 timer, float speed) -> u32 {
    if (speed <= 0.0f) return u32();
    if (! f32(speed).is_finite()) return u32::MAX;

    const double elapsed  = timer.to_primitive();
    const double duration = static_cast<double>(1.0f / speed);
    if (elapsed < duration) return u32();

    const double count = f64(elapsed / duration).floor().to_primitive();
    if (count >= static_cast<double>(u32::MAX.to_primitive())) return u32::MAX;
    return u32(static_cast<rstd::uint32_t>(count));
}

auto ResolveEmitCount(f64 timer, float speed, u32 instantaneous, bool one_per_frame, bool empty)
    -> u32 {
    if (instantaneous > u32() && empty) return instantaneous;
    if (speed <= 0.0f) return u32();
    auto count = EmitCount(timer, speed);
    return one_per_frame && count > u32(1) ? u32(1) : count;
}

void CommitEmitCount(f64& timer, float speed, u32 requested, u32 emitted, bool one_per_frame) {
    if (requested == u32() || speed <= 0.0f) return;
    if (! f32(speed).is_finite()) {
        timer = f64();
        return;
    }

    const double duration  = static_cast<double>(1.0f / speed);
    double       remaining = rstd::cmp::max(
        timer.to_primitive() - duration * static_cast<double>(emitted.to_primitive()), 0.0);
    if (emitted < requested) {
        remaining = rstd::cmp::min(duration, remaining);
    } else if (one_per_frame) {
        remaining = (f64(remaining) % f64(duration)).to_primitive();
    }
    timer = f64(remaining);
}

auto EmitDuration(float speed) noexcept -> f64 {
    return speed > 0.0f ? f64(static_cast<double>(1.0f / speed)) : f64();
}

auto AudioResponseScale(slice<float> audio, const ParticleAudioResponse& response) -> float {
    if (! response.enable || audio.is_empty()) return 1.0f;

    auto clamp_index = [audio](float value) {
        auto index = static_cast<rstd::int32_t>(f32(value).round().to_primitive());
        index      = rstd::cmp::max<rstd::int32_t>(
            rstd::cmp::min(static_cast<rstd::int32_t>(audio.len().to_primitive()) - 1, index), 0);
        return usize(static_cast<rstd::size_t>(index));
    };
    auto first = clamp_index(response.frequency[usize()]);
    auto last  = clamp_index(response.frequency[usize(1)]);
    if (last < first) rstd::swap(first, last);

    float sum = 0.0f;
    for (auto index = first; index <= last; ++index) sum += rstd::cmp::max(audio[index], 0.0f);
    float level = sum / static_cast<float>((last - first + usize(1)).to_primitive());
    float low   = rstd::cmp::min(response.bounds[usize(1)], response.bounds[usize()]);
    float high  = rstd::cmp::max(response.bounds[usize(1)], response.bounds[usize()]);
    if (high > low) level = (level - low) / (high - low);
    level = rstd::cmp::min(1.0f, rstd::cmp::max(0.0f, level));
    level = f32(level).powf(f32(rstd::cmp::max(response.exponent, 0.001f))).to_primitive();
    return rstd::cmp::max(1.0f + level * response.amount, 0.0f);
}

struct EmitterOrigin {
    Eigen::Vector3d local_offset { Eigen::Vector3d::Zero() };
    Eigen::Vector3d world_origin { Eigen::Vector3d::Zero() };
};

auto ResolveEmitterOrigin(ref<ParticleFrame> frame, i32 controlpoint,
                          const array<float, 3>& authored) -> EmitterOrigin {
    EmitterOrigin         origin;
    const Eigen::Vector3d offset        = Eigen::Vector3f { authored.data() }.cast<double>();
    auto                  controlpoints = frame->subsystem->Controlpoints();
    if (controlpoint >= i32() && rstd::as_cast<usize>(controlpoint) < controlpoints.len()) {
        origin.local_offset = controlpoints[rstd::as_cast<usize>(controlpoint)].offset;
    }
    // In world-space emission, the authored offset is not rotated or scaled with the scatter.
    if (frame->world_space)
        origin.world_origin = frame->world_from_spawn_space.block<3, 1>(0, 3) + offset;
    else
        origin.local_offset += offset;
    return origin;
}

void ApplySign(Eigen::Vector3d& value, i32 x, i32 y, i32 z) noexcept {
    if (x != i32())
        value.x() = f64(value.x()).abs().to_primitive() * static_cast<double>(x.to_primitive());
    if (y != i32())
        value.y() = f64(value.y()).abs().to_primitive() * static_cast<double>(y.to_primitive());
    if (z != i32())
        value.z() = f64(value.z()).abs().to_primitive() * static_cast<double>(z.to_primitive());
}

struct SphereSampling {
    explicit SphereSampling(const Eigen::Vector3d& directions, double min_distance,
                            double max_distance) {
        for (usize index {}; index < usize(3); ++index) {
            if (f64(directions[index.to_primitive()]).abs().to_primitive() > 1e-6)
                axes[dimensions++] = index;
        }
        min_measure = Measure(min_distance);
        max_measure = Measure(max_distance);
        if (min_distance == 0.0)
            ball_radius = Some(max_distance);
        else if (max_distance == 0.0)
            ball_radius = Some(min_distance);
    }

    auto Offset() const -> Eigen::Vector3d {
        if (dimensions == usize()) return { Radius(), 0.0, 0.0 };
        Eigen::Vector3d unit = Eigen::Vector3d::Zero();
        if (dimensions == usize(1)) {
            const auto sign                    = Random::get(-1.0f, 1.0f) < 0.0f ? -1.0 : 1.0;
            unit[axes[usize()].to_primitive()] = sign * Radius();
            return unit;
        }

        // A ball with no inner radius needs neither normalization nor a second radius sample.
        for (;;) {
            for (usize index {}; index < dimensions; ++index)
                unit[axes[index].to_primitive()] = Random::get(-1.0f, 1.0f);
            const auto length_squared = unit.squaredNorm();
            if (length_squared > 1.0) continue;
            if (ball_radius) return unit * *ball_radius;
            if (length_squared > 1e-12)
                return unit * (Radius() / f64(length_squared).sqrt().to_primitive());
        }
    }

private:
    auto Radius() const -> double {
        auto value = f64(algorism::lerp(Random::get(0.0, 1.0), min_measure, max_measure));
        if (dimensions == usize(2)) return value.abs().sqrt().copysign(value).to_primitive();
        if (dimensions == usize(3)) return value.cbrt().to_primitive();
        return value.to_primitive();
    }

    auto Measure(double distance) const -> double {
        const auto magnitude = f64(distance).abs();
        if (dimensions == usize(2))
            return (magnitude * magnitude).copysign(f64(distance)).to_primitive();
        if (dimensions == usize(3)) return (distance * distance) * distance;
        return distance;
    }

    array<usize, 3> axes {};
    usize           dimensions {};
    double          min_measure {};
    double          max_measure {};
    Option<double>  ball_radius;
};

bool InstanceCanEmit(ref<ParticleFrame> frame) {
    return ! frame->subsystem->InstanceState(frame->instance_index).death;
}

bool TimedEmissionEnabled(ref<ParticleFrame> frame, i32 controlpoint) {
    auto points = frame->subsystem->Controlpoints();
    if (controlpoint >= i32() && rstd::as_cast<usize>(controlpoint) < points.len() &&
        points[rstd::as_cast<usize>(controlpoint)].mouse_driven) {
        return frame->mouse_in_window;
    }
    return true;
}

} // namespace

void BoxEmitterProgram::Compile(particle::ParticleViewCompiler& compiler) {
    m_pipeline->Compile(compiler);
}

void BoxEmitterProgram::Emit(particle::ParticleEmitterContext& context) {
    auto frame = ParticleFrameFrom(context.Frame());
    if (! InstanceCanEmit(frame)) return;

    auto pending_count = m_index == usize() ? frame->subsystem->TakePendingEmitCount() : u32();

    auto& emitter = frame->subsystem->InstanceStateMut(frame->instance_index).Emitter(m_index);
    emitter.elapsed += frame->emitter_delta;
    if (m_args.duration > 0.0f && emitter.elapsed > f64(m_args.duration) && pending_count == u32())
        return;
    // Cursor-bound emitters run even while stationary, but must not accrue
    // an emission backlog while the cursor is outside this output.
    const bool timed_emission = TimedEmissionEnabled(frame, m_args.controlpoint);
    if (timed_emission) emitter.timer += frame->emitter_delta;

    auto  origin     = ResolveEmitterOrigin(frame, m_args.controlpoint, m_args.origin);
    float emit_speed = m_args.emit_speed *
                       AudioResponseScale(frame->audio_average.as_slice(), m_args.audio_response);
    auto  timed_emit_count = timed_emission ? ResolveEmitCount(emitter.timer,
                                                               emit_speed,
                                                               m_args.instantaneous,
                                                               m_args.one_per_frame,
                                                               context.Empty())
                                            : u32();
    auto  emit_count       = timed_emit_count.saturating_add(pending_count);
    auto  requests = context.Acquire(rstd::as_cast<usize>(emit_count), EmitDuration(emit_speed));
    auto  columns  = m_pipeline->Bind(context.View());
    for (auto request : requests) {
        Eigen::Vector3d position;
        for (usize component {}; component < usize(3); ++component) {
            position[component.to_primitive()] = algorism::lerp(Random::get(-1.0, 1.0),
                                                                m_args.min_distance[component],
                                                                m_args.max_distance[component]);
        }
        position =
            position.cwiseProduct(Eigen::Vector3f { m_args.directions.data() }.cast<double>());
        columns.positions.Set(
            request.slot.index,
            (position.cast<float>().cast<double>() + origin.local_offset).cast<float>());
        double speed = m_args.min_speed == m_args.max_speed
                           ? m_args.min_speed
                           : Random::get(m_args.min_speed, m_args.max_speed);
        if (speed != 0.0 && position.squaredNorm() > 1e-12) {
            columns.velocities.Set(request.slot.index,
                                   (columns.velocities[request.slot.index].cast<double>() +
                                    speed * position.normalized())
                                       .cast<float>());
        }
        m_pipeline->Initialize(columns, request, origin.world_origin, context.Frame());
    }
    auto emitted       = rstd::as_cast<u32>(requests.len());
    auto timed_emitted = emitted.saturating_sub(pending_count);
    CommitEmitCount(
        emitter.timer, emit_speed, timed_emit_count, timed_emitted, m_args.one_per_frame);
}

void SphereEmitterProgram::Compile(particle::ParticleViewCompiler& compiler) {
    m_pipeline->Compile(compiler);
}

void SphereEmitterProgram::Emit(particle::ParticleEmitterContext& context) {
    auto frame = ParticleFrameFrom(context.Frame());
    if (! InstanceCanEmit(frame)) return;

    auto pending_count = m_index == usize() ? frame->subsystem->TakePendingEmitCount() : u32();

    auto& emitter = frame->subsystem->InstanceStateMut(frame->instance_index).Emitter(m_index);
    emitter.elapsed += frame->emitter_delta;
    if (m_args.duration > 0.0f && emitter.elapsed > f64(m_args.duration) && pending_count == u32())
        return;
    const bool timed_emission = TimedEmissionEnabled(frame, m_args.controlpoint);
    if (timed_emission) emitter.timer += frame->emitter_delta;

    auto            origin     = ResolveEmitterOrigin(frame, m_args.controlpoint, m_args.origin);
    Eigen::Vector3d directions = Eigen::Vector3f { m_args.directions.data() }.cast<double>();
    auto            sampling = SphereSampling(directions, m_args.min_distance, m_args.max_distance);
    float emit_speed = m_args.emit_speed *
                       AudioResponseScale(frame->audio_average.as_slice(), m_args.audio_response);
    auto  timed_emit_count = timed_emission ? ResolveEmitCount(emitter.timer,
                                                               emit_speed,
                                                               m_args.instantaneous,
                                                               m_args.one_per_frame,
                                                               context.Empty())
                                            : u32();
    auto  emit_count       = timed_emit_count.saturating_add(pending_count);
    auto  requests   = context.Acquire(rstd::as_cast<usize>(emit_count), EmitDuration(emit_speed));
    auto  columns    = m_pipeline->Bind(context.View());
    const auto scale = directions.cwiseAbs().eval();
    for (auto request : requests) {
        Eigen::Vector3d position = sampling.Offset().cwiseProduct(scale);
        ApplySign(position, m_args.sign[usize()], m_args.sign[usize(1)], m_args.sign[usize(2)]);

        columns.positions.Set(
            request.slot.index,
            (position.cast<float>().cast<double>() + origin.local_offset).cast<float>());
        double speed = m_args.min_speed == m_args.max_speed
                           ? m_args.min_speed
                           : Random::get(m_args.min_speed, m_args.max_speed);
        if (speed != 0.0 && position.squaredNorm() > 1e-12) {
            columns.velocities.Set(request.slot.index,
                                   (columns.velocities[request.slot.index].cast<double>() +
                                    speed * position.normalized())
                                       .cast<float>());
        }
        m_pipeline->Initialize(columns, request, origin.world_origin, context.Frame());
    }
    auto emitted       = rstd::as_cast<u32>(requests.len());
    auto timed_emitted = emitted.saturating_sub(pending_count);
    CommitEmitCount(
        emitter.timer, emit_speed, timed_emit_count, timed_emitted, m_args.one_per_frame);
}
