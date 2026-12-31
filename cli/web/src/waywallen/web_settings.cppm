export module owe.cli.web.waywallen.web_settings;

import rstd;

namespace waywallen::web_settings
{
using namespace rstd::prelude;
using namespace rstd::literals;

export template<typename T>
auto Parse(ref<str> text, T fallback) -> T {
    auto parsed = rstd::from_str<T>(text);
    if (parsed.is_err()) return fallback;
    if constexpr (rstd::mtp::same_as<T, f32>) {
        if (! parsed->is_finite()) return fallback;
    }
    return parsed.unwrap();
}

export template<typename T>
auto Parse(const char* text, T fallback) -> T {
    if (! text) return fallback;
    auto value = rstd::ffi::CStr::from_ptr(text).to_str();
    return value.is_ok() ? Parse(*value, fallback) : fallback;
}

export struct AspectRatio {
    u32 width { 16 };
    u32 height { 9 };
};

// "W:H", either a ratio (21:9) or the size in pixels of the area to fill (1900:1010).
export auto ParseAspectRatio(const char* text) -> AspectRatio {
    if (! text) return {};
    auto value = rstd::ffi::CStr::from_ptr(text).to_str();
    if (value.is_err()) return {};
    auto parts = (*value).split_once(":"_str);
    if (! parts) return {};
    const AspectRatio ratio { Parse(parts->template get<0>(), u32()),
                              Parse(parts->template get<1>(), u32()) };
    const auto        valid = [](u32 edge) {
        return edge > u32() && edge <= u32(7680);
    };
    return valid(ratio.width) && valid(ratio.height) ? ratio : AspectRatio {};
}

} // namespace waywallen::web_settings
