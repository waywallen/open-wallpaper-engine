module wescene.core;
import rstd;

using namespace rstd::prelude;

namespace owe
{
namespace
{
using rstd::random::Mt19937;
using rstd::random::Standard;
using rstd::random::UniformInt;
using rstd::random::UniformReal;

thread_local Option<Mt19937> engine;

auto ThreadEngine() -> Mt19937& {
    if (engine.is_some()) return *engine;
    const auto seed = rstd::random::random(Standard<u32> {}).unwrap_or(u32(Mt19937::default_seed));
    return engine.insert(Mt19937::from_seed(seed));
}

template<typename T>
auto SampleInt(T first, T last) -> T {
    if (first == last) return first;
    const bool reversed = last < first;
    auto range = UniformInt<T>::make(reversed ? last : first, reversed ? first : last).unwrap();
    return rstd::random::sample(range, ThreadEngine()).unwrap();
}

template<typename T>
auto SampleReal(T first, T last) -> T {
    if (first == last && first.is_finite()) return first;
    const bool reversed = last < first;
    const auto low      = reversed ? last : first;
    const auto high     = reversed ? first : last;
    auto       range    = UniformReal<T>::make(low, high);
    // Invalid wallpaper bounds should not abort rendering.
    if (range.is_err()) return low.is_finite() ? low : (high.is_finite() ? high : T {});
    return rstd::random::sample(range.unwrap(), ThreadEngine()).unwrap();
}
} // namespace

void Random::seed(u64 value) {
    const auto seed = rstd::as_cast<u32>(value);
    if (engine.is_some())
        engine->seed(seed);
    else
        engine.insert(Mt19937::from_seed(seed));
}

auto Random::get(float first, float last) -> float {
    return SampleReal(f32(first), f32(last)).to_primitive();
}

auto Random::get(double first, double last) -> double {
    return SampleReal(f64(first), f64(last)).to_primitive();
}

auto Random::get(u32 first, u32 last) -> u32 { return SampleInt(first, last); }

auto Random::get(usize first, usize last) -> usize { return SampleInt(first, last); }
} // namespace owe
