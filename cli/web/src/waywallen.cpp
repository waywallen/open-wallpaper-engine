module;

#include <rstd/enum.hpp>

#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

#include <sys/prctl.h>
#include <sys/socket.h>

module owe.cli.web.waywallen;

import rstd;
import rstd.argparse;
import rstd.cppstd;
import rstd.log;
import owe.user_property;
import owe.audio_response;
import wescene.cli;
import wescene.json;
import vvk;
import weweb;
import owe.cli.waywallen.bridge;
import owe.cli.waywallen.bridge_audio;
import owe.cli.waywallen.bridge_producer_core;
import owe.cli.waywallen.render_resolution;
import owe.cli.web.waywallen.web_producer_device;

import owe.cli.web.waywallen.web_settings;

using rstd::sync::Mutex;
using rstd::time::Duration;
using rstd::time::Instant;

namespace
{

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::collections::BTreeSet;
using rstd::cppstd::as_str;
using rstd::ffi::CStr;
using rstd::ffi::CString;
using rstd::io::error::Error;
using rstd::os::unix::ffi::OsStrExt;
using rstd::path::Path;
using rstd::path::PathBuf;
using rstd::sync::Arc;
using rstd::sync::Weak;

struct Options {
    String          ipc_path;
    u32             width { 1920 };
    u32             height { 1080 };
    PathBuf         workshop_dir;
    String          workshop_id;
    u32             initial_fps { 60 };
    f32             initial_volume { 1.0f };
    i32             remote_debugging_port {};
    bool            enable_audio { true };
    bool            shared_texture_enabled { true };
    String          render_node;
    rstd::json::Map initial_user_properties;
};

[[noreturn]] void die(ref<str> msg) {
    rstd_error("waywallen-weweb-renderer: {}", msg);
    rstd::process::exit(i32(1));
}

template<typename T>
const T& ArgValue(const rstd::argparse::Matches& matches, const rstd::argparse::ArgKey<T>& key) {
    auto value = matches.get_one(key);
    if (value.is_err() || value->is_none()) rstd::unreachable();
    return ***value;
}

Options parse_args(int argc, char** argv) {
    using namespace rstd::argparse;

    auto command = Command::make("owe-web"_str);
    auto ipc     = command.add_arg(Arg<String>::value("ipc"_str, string_parser())
                                       .long_name("ipc"_str)
                                       .help("Unix-domain socket path for daemon IPC"_str)
                                       .required());
    auto path =
        command.add_arg(Arg<String>::value("path"_str, string_parser())
                            .long_name("path"_str)
                            .help("Workshop directory (containing project.json + index.html)"_str)
                            .default_value(""_str));
    auto workshop_id = command.add_arg(
        Arg<String>::value("workshop_id"_str, string_parser())
            .long_name("workshop_id"_str)
            .help("Optional Steam workshop id (informational; used for cache dir)"_str)
            .default_value(""_str));
    auto render_node =
        command.add_arg(Arg<String>::value("render-node"_str, string_parser())
                            .long_name("render-node"_str)
                            .help("DRM render-node path to pin Vulkan/CEF GPU selection to "
                                  "(empty => let the renderer pick the default)"_str)
                            .default_value(""_str));
    command.add_arg(Arg<String>::value("remaining"_str, string_parser())
                        .num_args(NumArgs::any())
                        .allow_hyphen_values());

    auto parsed = owe::cli::ParseArgs(rstd::move(command), argc, argv);
    if (parsed.is_err()) rstd::process::exit(i32(parsed.unwrap_err().code));
    auto matches = rstd::move(parsed).unwrap();

    Options options;
    options.ipc_path     = ArgValue(matches, ipc).clone();
    options.workshop_dir = PathBuf::from(ArgValue(matches, path).as_str());
    options.workshop_id  = ArgValue(matches, workshop_id).clone();
    options.render_node  = ArgValue(matches, render_node).clone();
    return options;
}

const char* kv_get(const ww_kv_list_t& kv, const char* key) {
    for (uint32_t i = 0; i < kv.count; ++i) {
        if (kv.data[i].key &&
            (CStr::from_ptr(kv.data[i].key).to_bytes() == CStr::from_ptr(key).to_bytes()))
            return kv.data[i].value;
    }
    return nullptr;
}

f32 parse_f32(const char* s, f32 fallback) { return waywallen::web_settings::Parse(s, fallback); }

// Daemon serializes bool settings as the literal "true"/"false".
bool parse_bool(const char* s, bool def) {
    if (! s || ! *s) return def;
    if ((CStr::from_ptr(s).to_bytes() == CStr::from_ptr("true").to_bytes())) return true;
    if ((CStr::from_ptr(s).to_bytes() == CStr::from_ptr("false").to_bytes())) return false;
    return def;
}

u32 parse_u32(const char* s, u32 fallback) { return waywallen::web_settings::Parse(s, fallback); }

i32 parse_i32(const char* s, i32 fallback) { return waywallen::web_settings::Parse(s, fallback); }

PathBuf derive_cache_dir(ref<str> workshop_id) {
    auto    cache = rstd::env::var_os("XDG_CACHE_HOME"_str);
    PathBuf base;
    if (cache && ! cache->is_empty()) {
        base = PathBuf::from(cache.unwrap());
    } else {
        auto home = rstd::env::var_os("HOME"_str);
        if (! home || home->is_empty()) return {};
        base = PathBuf::from(home.unwrap()).join(".cache"_str);
    }
    auto dir = base.join("waywallen-weweb-renderer"_str);
    if (! workshop_id.is_empty()) dir.push(workshop_id);

    return dir;
}

PathBuf executable_dir(const char* argv0) {
    auto executable = rstd::fs::read_link("/proc/self/exe"_str);
    if (executable.is_ok()) {
        auto path = executable.unwrap();
        if (auto parent = path.as_path().parent()) return PathBuf::from(*parent);
    }
    if (argv0) {
        ref<Path> path(OsStrExt::from_bytes(CStr::from_ptr(argv0).to_bytes()));
        auto      parent = path.parent();
        return parent ? PathBuf::from(*parent) : PathBuf {};
    }
    return rstd::fs::canonicalize("."_str).unwrap();
}

// --- Host event queue -------------------------------------------------------
// The reader thread decodes bridge events; the CEF UI thread applies them.
class HostMsg final {
    RSTD_ENUM(HostMsg, (Setting, (String key; String value;)), (SyncPauseVisibility),
              (OpenAudioGate), (RuntimeMute, (bool muted;)),
              (PointerMove, (i32 x; i32 y; bool left_down;)),
              (PointerButton, (i32 x; i32 y; i32 button; bool down;)),
              (PointerAxis, (i32 x; i32 y; i32 delta_x; i32 delta_y;)),
              (Media, (weweb::MediaInfo info;)))
};

using HostSender   = rstd::sync::mpmc::Sender<HostMsg>;
using HostReceiver = rstd::sync::mpmc::Receiver<HostMsg>;

using BridgeSubscriptions = Option<Arc<ww_wescene::BridgeSubscriptionController>>;

struct AudioState {
    owe::audio::ResponseEngine engine;
    owe::audio::ResponseFrame  response {};
    Instant                    received {};
    bool                       primed { false };
};

struct ReaderState {
    bool left_down { false };
    u64  last_audio_generation {};
    u64  last_audio_sequence {};
};

struct HostState {
    HostState(HostSender tx, HostReceiver rx)
        : control_tx(rstd::move(tx)), control_rx(rstd::move(rx)) {}

    int                             sock { -1 };
    ww_wescene::BridgeProducerCore* core { nullptr };
    weweb::BrowserHost*             host { nullptr };
    owe::Json*                      user_properties { nullptr };

    HostSender   control_tx;
    HostReceiver control_rx;

    rstd::sync::atomic::Atomic<bool> shutdown { false };
    rstd::sync::atomic::Atomic<bool> paused { false };
    rstd::sync::atomic::Atomic<bool> submitted_since_negotiate { false };
    rstd::sync::atomic::Atomic<u32>  target_fps { u32(60) };
    bool                             audio_enabled { true };
    f32                              base_volume { 1.0f };
    bool                             muted { false };
    bool                             audio_gate_open { false };
    // Paint callbacks seen; the main loop kicks CEF only when it stalls.
    usize painted {};

    Mutex<BridgeSubscriptions>       subscriptions { BridgeSubscriptions {} };
    rstd::sync::atomic::Atomic<bool> audio_response_demand { false };
    Mutex<AudioState>                audio { AudioState {} };
};

void set_audio_response_demand(HostState& s, bool active) {
    s.audio_response_demand.store(active, rstd::sync::atomic::Ordering::Release);
    {
        auto audio = s.audio.lock().unwrap();
        if (! active) {
            audio->engine.end();
            audio->primed = false;
        }
    }
    auto subscriptions = s.subscriptions.lock().unwrap()->clone();
    if (subscriptions && ! (*subscriptions)->set("audio"_str, active)) {
        rstd_warn("waywallen-weweb-renderer: failed to update audio subscription");
    }
}

String bridge_string(const char* value) {
    return value ? String::make(rstd::cppstd::as_str(value).unwrap()) : String {};
}

// Linux input-event-code → CEF cef_mouse_button_type_t. -1 for codes
// CEF can't represent (BTN_SIDE, BTN_EXTRA, …).
i32 cef_button_from_linux(u32 btn) {
    switch (btn.to_primitive()) {
    case 0x110: return i32();  // BTN_LEFT  -> MBT_LEFT
    case 0x111: return i32(2); // BTN_RIGHT -> MBT_RIGHT
    case 0x112: return i32(1); // BTN_MIDDLE-> MBT_MIDDLE
    default: return i32(-1);
    }
}

void enqueue_host_message(HostState& s, HostMsg msg) { (void)s.control_tx.send(rstd::move(msg)); }

void enqueue_setting(HostState& s, ref<str> key, ref<str> value) {
    enqueue_host_message(s, HostMsg::Setting(String::make(key), String::make(value)));
}

f32 effective_volume(const HostState& s) {
    if (! s.audio_gate_open || ! s.audio_enabled || s.muted) return f32();
    return s.base_volume.clamp(f32(), f32(1.0f));
}

void apply_effective_volume(HostState& s) {
    if (s.host) s.host->ApplyVolume(effective_volume(s).to_primitive());
}

void open_audio_gate(HostState& s) {
    s.audio_gate_open = true;
    apply_effective_volume(s);
}

void set_runtime_mute(HostState& s, bool muted) {
    s.muted = muted;
    if (! muted) s.audio_gate_open = true;
    apply_effective_volume(s);
}

ref<str> web_property_key(const owe::Json& properties, ref<str> key) {
    if (key == "waywallen.scheme_color"_str && properties.get("schemecolor"_str).is_some() &&
        properties.get(key).is_none()) {
        return "schemecolor"_str;
    }
    return key;
}

void merge_user_property_overrides(owe::Json& properties, const rstd::json::Map& overrides) {
    if (! properties.is_object()) properties = owe::Json::Object(rstd::json::Map::make());
    overrides.iter().for_each([&](auto entry) {
        auto [entry_key, entry_value] = entry;
        auto key                      = web_property_key(properties, entry_key->as_str());
        auto current                  = properties.get(key);
        auto descriptor =
            current.is_some()
                ? owe::MergeUserPropertyDescriptor(**current, *entry_value)
                : owe::MergeUserPropertyDescriptor(rstd::into<owe::Json>(""_Str), *entry_value);
        auto object = properties.as_object_mut();
        (*object)->insert(String::make(key), rstd::move(descriptor));
    });
}

void apply_setting(HostState& s, HostMsg::Setting_payload&& setting) {
    if (! s.host) return;
    if (setting.key.as_str() == "volume"_str) {
        // Wire format is u32 0..100; CEF host takes 0..1 ratio.
        s.base_volume =
            waywallen::web_settings::Parse(setting.value.as_str(), f32(100.0f)) / f32(100.0f);
        apply_effective_volume(s);
    } else if (setting.key.as_str() == "fps"_str) {
        auto fps = waywallen::web_settings::Parse(setting.value.as_str(), u32());
        if (fps > u32()) {
            s.target_fps.store(fps, rstd::sync::atomic::Ordering::Release);
            s.host->SetFrameRate(static_cast<int>(fps.to_primitive()));
        }
    } else {
        auto patch      = owe::MakeUserPropertyWirePatch(setting.value.as_str());
        auto descriptor = patch.clone();
        auto key        = setting.key.as_str();
        if (s.user_properties) {
            key          = web_property_key(*s.user_properties, key);
            auto current = s.user_properties->get(key);
            if (current.is_some()) {
                descriptor = owe::MergeUserPropertyDescriptor(**current, patch);
            }
            auto object = s.user_properties->as_object_mut();
            if (object.is_some()) {
                (*object)->insert(String::make(key), descriptor.clone());
            }
        }
        s.host->ApplyUserProperty(key, descriptor);
    }
}

void sync_pause_visibility(HostState& s) {
    if (! s.host) return;
    const bool hide = s.paused.load(rstd::sync::atomic::Ordering::Acquire) &&
                      s.submitted_since_negotiate.load(rstd::sync::atomic::Ordering::Acquire);
    s.host->SetPaused(hide);
    if (! hide) s.host->Invalidate();
}

void drain_host_messages(HostState& s) {
    while (true) {
        auto received = s.control_rx.try_recv();
        if (received.is_err()) break;
        auto message = rstd::move(received).unwrap_unchecked();
        RSTD_MATCH(rstd::move(message)) {
            RSTD_CASE_PAYLOAD(Setting, value) { apply_setting(s, rstd::move(value)); }
            RSTD_CASE(SyncPauseVisibility) { sync_pause_visibility(s); }
            RSTD_CASE(OpenAudioGate) { open_audio_gate(s); }
            RSTD_CASE_PAYLOAD(RuntimeMute, value) { set_runtime_mute(s, value.muted); }
            RSTD_CASE_PAYLOAD(PointerMove, value) {
                if (s.host) {
                    s.host->OnMouseMove(
                        value.x.to_primitive(), value.y.to_primitive(), value.left_down);
                }
            }
            RSTD_CASE_PAYLOAD(PointerButton, value) {
                if (s.host) {
                    s.host->OnMouseButton(value.x.to_primitive(),
                                          value.y.to_primitive(),
                                          value.button.to_primitive(),
                                          value.down,
                                          1);
                }
            }
            RSTD_CASE_PAYLOAD(PointerAxis, value) {
                if (s.host) {
                    s.host->OnMouseWheel(value.x.to_primitive(),
                                         value.y.to_primitive(),
                                         value.delta_x.to_primitive(),
                                         value.delta_y.to_primitive());
                }
            }
            RSTD_CASE_PAYLOAD(Media, value) {
                if (s.host) {
                    s.host->PushMedia(value.info);
                }
            }
        }
    }
}

Duration frame_delay(const HostState& s) {
    auto fps = s.target_fps.load(rstd::sync::atomic::Ordering::Acquire);
    if (fps == u32()) fps = u32(60);
    fps = fps.min(u32(240));
    return Duration::from_micros(u64(1'000'000u / fps.to_primitive()));
}

template<typename RenderToSlot>
void submit_bridge_slot(HostState& s, ww_wescene::BridgeProducerCore& core,
                        RenderToSlot&& render_to_slot) {
    VkImage  slot_image = VK_NULL_HANDLE;
    uint32_t slot_w = 0, slot_h = 0;
    if (! core.acquireSlot(&slot_image, &slot_w, &slot_h)) return;

    int sync_fd = render_to_slot(slot_image, VkExtent2D { slot_w, slot_h }, core.format());
    core.submitSlot(sync_fd);
    if (sync_fd < 0) return;

    s.submitted_since_negotiate.store(true, rstd::sync::atomic::Ordering::Release);
    if (s.paused.load(rstd::sync::atomic::Ordering::Acquire) && s.host) s.host->SetPaused(true);
}

// --- Reader thread ----------------------------------------------------------

weweb::MediaInfo media_info(const auto& media) {
    return weweb::MediaInfo {
        .title        = bridge_string(media.title),
        .artist       = bridge_string(media.artist),
        .album        = bridge_string(media.album),
        .album_artist = bridge_string(media.album_artist),
        .thumbnail    = bridge_string(media.art_url),
        .state        = static_cast<int>(media.state),
    };
}

void apply_control(HostState& s, ReaderState& reader, ww_bridge_control_t& msg) {
    switch (msg.op) {
    case WW_EVT_IN_INIT:
        rstd_warn("waywallen-weweb-renderer: unexpected late Init; ignoring");
        break;
    case WW_EVT_IN_SETTING_CHANGED: {
        const auto& settings = msg.u.setting_changed.settings;
        for (uint32_t i = 0; i < settings.count; ++i) {
            const char* key = settings.data[i].key;
            const char* val = settings.data[i].value;
            if (! key || ! val) continue;
            enqueue_setting(s, as_str(key).unwrap(), as_str(val).unwrap());
        }
        break;
    }
    case WW_EVT_IN_PLAY:
        s.paused.store(false, rstd::sync::atomic::Ordering::Release);
        enqueue_host_message(s, HostMsg::SyncPauseVisibility());
        enqueue_host_message(s, HostMsg::OpenAudioGate());
        break;
    case WW_EVT_IN_PAUSE:
        s.paused.store(true, rstd::sync::atomic::Ordering::Release);
        enqueue_host_message(s, HostMsg::SyncPauseVisibility());
        break;
    case WW_EVT_IN_MUTE: enqueue_host_message(s, HostMsg::RuntimeMute(true)); break;
    case WW_EVT_IN_UNMUTE: enqueue_host_message(s, HostMsg::RuntimeMute(false)); break;
    case WW_EVT_IN_POINTER_MOTION: {
        // Daemon transforms display-local coords into renderer-tex
        // pixel space before sending; CEF view rect is opened at the
        // same pixel size, so the values map 1:1.
        const auto& pm = msg.u.pointer_motion.event;
        enqueue_host_message(s, HostMsg::PointerMove(i32(pm.x), i32(pm.y), reader.left_down));
        break;
    }
    case WW_EVT_IN_POINTER_BUTTON: {
        const auto& pb      = msg.u.pointer_button.event;
        auto        cef_btn = cef_button_from_linux(u32(pb.button));
        if (cef_btn >= i32()) {
            bool down = pb.state != 0;
            if (cef_btn == i32()) reader.left_down = down;
            enqueue_host_message(s, HostMsg::PointerButton(i32(pb.x), i32(pb.y), cef_btn, down));
        }
        break;
    }
    case WW_EVT_IN_POINTER_AXIS: {
        const auto& pa = msg.u.pointer_axis.event;
        // The bridge sends wheel notches, while CEF expects pixel deltas.
        constexpr float kPxPerNotch = 40.0f;
        enqueue_host_message(
            s,
            HostMsg::PointerAxis(i32(pa.x),
                                 i32(pa.y),
                                 i32(static_cast<int32_t>(pa.delta_x * kPxPerNotch)),
                                 i32(static_cast<int32_t>(pa.delta_y * kPxPerNotch))));
        break;
    }
    case WW_EVT_IN_MPRIS: {
        enqueue_host_message(s, HostMsg::Media(media_info(msg.u.mpris.snapshot)));
        break;
    }
    case WW_EVT_IN_MPRIS_V2: {
        const auto& snapshot = msg.u.mpris_v2.snapshot;
        auto        media    = media_info(snapshot.media);
        media.timeline       = Some(weweb::MediaTimeline {
            .position = f64(static_cast<double>(snapshot.timeline.position_us) / 1'000'000.0),
            .duration = f64(static_cast<double>(snapshot.timeline.duration_us) / 1'000'000.0),
            .rate     = f64(snapshot.timeline.rate),
        });
        enqueue_host_message(s, HostMsg::Media(rstd::move(media)));
        break;
    }
    case WW_EVT_IN_EVENT_SUBSCRIPTIONS_APPLIED: {
        auto subscriptions = s.subscriptions.lock().unwrap()->clone();
        if (subscriptions) (*subscriptions)->applied(msg.u.event_subscriptions_applied.result);
        break;
    }
    case WW_EVT_IN_AUDIO_WINDOW: {
        owe::audio::PcmWindow audio {};
        bool                  ended = false;
        if (! ww_wescene::DecodeAudioWindow(msg, audio, ended)) break;
        if (! s.audio_response_demand.load(rstd::sync::atomic::Ordering::Acquire)) break;
        auto        subscriptions = s.subscriptions.lock().unwrap()->clone();
        const auto& wire          = msg.u.audio_window.window;
        if (! subscriptions || ! (*subscriptions)->acceptsAudio(wire.subscription_revision)) break;
        auto generation = u64(wire.generation);
        auto sequence   = u64(wire.sequence);
        if (generation < reader.last_audio_generation ||
            (generation == reader.last_audio_generation && sequence <= reader.last_audio_sequence))
            break;
        auto state = s.audio.lock().unwrap();
        if (ended) {
            state->engine.end();
            state->primed = false;
        } else if (state->engine.analyze(audio, state->response)) {
            state->received = Instant::now();
            state->primed   = true;
        }
        reader.last_audio_generation = generation;
        reader.last_audio_sequence   = sequence;
        break;
    }
    case WW_EVT_IN_SHUTDOWN: s.shutdown.store(true, rstd::sync::atomic::Ordering::Release); break;
    case WW_EVT_IN_NEGOTIATE_BUFFERS: {
        const auto& d = msg.u.negotiate_buffers.directive;
        if (s.core) s.core->queueDirective(d);
        s.submitted_since_negotiate.store(false, rstd::sync::atomic::Ordering::Release);
        enqueue_host_message(s, HostMsg::SyncPauseVisibility());
        break;
    }
    case WW_EVT_IN_REQUEST_FRAME:
        if (s.core) s.core->requestFrame();
        break;
    case WW_EVT_IN_CONFIGURE_RENDER_TARGET:
        if (s.core) s.core->queueRenderTarget(msg.u.configure_render_target.config);
        break;
    case WW_EVT_IN_SET_LOG_LEVEL: ww_renderer_log_set_level(msg.u.set_log_level.level); break;
    default:
        rstd_warn("waywallen-weweb-renderer: unknown control op {}", static_cast<int>(msg.op));
        break;
    }
}

void reader_loop(HostState& s) {
    ReaderState reader;
    while (! s.shutdown.load(rstd::sync::atomic::Ordering::Acquire)) {
        ww_bridge_control_t msg {};
        int                 rc = ww_bridge_recv_control(s.sock, &msg);
        if (rc != 0) {
            if (! s.shutdown.load(rstd::sync::atomic::Ordering::Acquire)) {
                rstd_error("waywallen-weweb-renderer: recv_control failed: {}", rc);
            }
            s.shutdown.store(true, rstd::sync::atomic::Ordering::Release);
            return;
        }
        apply_control(s, reader, msg);
        ww_bridge_control_free(&msg);
    }
}

} // namespace

namespace waywallen
{
int run(int argc, char** argv) {
    // Keep the profile leased through BrowserHost destruction and CEF shutdown.
    Option<weweb::CefProfileLease> profile;
    // CRITICAL: CEF re-execs this binary as helper procs. Must run
    // before argparse / logging / anything with side effects.
    weweb::BrowserHost host;
    if (int helper_exit = host.RunOrExitIfHelper(argc, argv); helper_exit >= 0) {
        return helper_exit;
    }

    ww_renderer_log_init();

    Options                      opts                 = parse_args(argc, argv);
    bool                         automatic_resolution = false;
    ww_wescene::RenderResolution render_resolution {};

    ::prctl(PR_SET_PDEATHSIG, SIGTERM);

    auto metadata = rstd::fs::metadata(opts.workshop_dir.as_path());
    if (opts.workshop_dir.is_empty() || metadata.is_err() || ! metadata->is_dir()) {
        die("--path must be an existing workshop directory"_str);
    }

    auto [control_tx, control_rx] = rstd::sync::mpmc::channel<HostMsg>();
    HostState state(rstd::move(control_tx), rstd::move(control_rx));
    state.sock = ww_bridge_connect(
        CString::make(Vec<u8>::from(opts.ipc_path.as_str().as_bytes())).unwrap().as_ptr());
    if (state.sock < 0)
        die(rstd::format("ww_bridge_connect: {}", Error::from_raw_os_error(i32(-state.sock)))
                .as_str());

    {
        waywallen_renderer_init_t init {};
        if (int rc = ww_bridge_recv_init(state.sock, &init); rc != 0) {
            const char* reason = (rc == -EPROTO)
                                     ? "init: protocol error or unsupported spawn_version"
                                     : "init: recv failed";
            waywallen_init_rejection_t rejection {
                .received_protocol_version  = init.protocol_version,
                .supported_protocol_version = WW_BRIDGE_SUPPORTED_PROTOCOL_VERSION,
                .received_spawn_version     = init.spawn_version,
                .supported_spawn_version    = WW_BRIDGE_SUPPORTED_SPAWN_VERSION,
                .reason                     = const_cast<char*>(reason),
            };
            ww_bridge_send_init_nack(state.sock, &rejection);
            waywallen_renderer_init_free(&init);
            die(rstd::format("{} rc={}", as_str(reason).unwrap(), rc).as_str());
        }

        // Web has no native extent, and the daemon only scales the one we advertise.
        {
            const auto aspect =
                waywallen::web_settings::ParseAspectRatio(kv_get(init.settings, "aspect_ratio"));
            render_resolution = ww_wescene::RenderResolution::describeAspect(
                aspect.width.to_primitive(), aspect.height.to_primitive());
            auto resolution = i32(ww_resolution_sanitize(
                parse_i32(kv_get(init.settings, "resolution"), i32(WW_RESOLUTION_AUTO))
                    .to_primitive()));
            if (resolution == i32(WW_RESOLUTION_ORIGIN)) {
                resolution = i32(WW_RESOLUTION_1080P);
            }
            automatic_resolution = resolution == i32(WW_RESOLUTION_AUTO);
            const auto extent    = render_resolution.resolve(
                resolution.to_primitive(),
                parse_u32(kv_get(init.settings, "custom_extent"), u32(1080)).to_primitive());
            opts.width  = u32(extent.width);
            opts.height = u32(extent.height);
        }
        opts.initial_fps = parse_u32(kv_get(init.settings, "fps"), opts.initial_fps);
        // Wire format is u32 0..100; CEF host takes 0..1 ratio.
        opts.initial_volume = parse_f32(kv_get(init.settings, "volume"), f32(100.0f)) / f32(100.0f);
        // identity=true: respawn-only. Translates to --mute-audio so
        // Chromium never opens an output device.
        opts.enable_audio = parse_bool(kv_get(init.settings, "enable_audio"), true);
        opts.shared_texture_enabled =
            parse_bool(kv_get(init.settings, "shared_texture_enabled"), true);
        opts.remote_debugging_port = i32(static_cast<int32_t>(
            parse_u32(kv_get(init.settings, "remote_debugging_port"), u32()).to_primitive()));
        // CLI `--render-node` wins over Init kv (mirroring scene/mpv/video).
        if (opts.render_node.is_empty()) {
            if (const char* v = kv_get(init.settings, "render_node"); v && *v) {
                opts.render_node = String::make(as_str(v).unwrap());
            }
        }
        state.target_fps.store(opts.initial_fps > u32() ? opts.initial_fps : u32(60),
                               rstd::sync::atomic::Ordering::Release);
        state.audio_enabled = opts.enable_audio;
        state.base_volume   = opts.initial_volume;

        if (init.user_properties && *init.user_properties) {
            auto parsed = owe::ParseJson(rstd::cppstd::as_str(init.user_properties).unwrap(),
                                         { .allow_comments = true });
            if (parsed.is_err()) {
                rstd_warn("init.user_properties is invalid JSON; ignored: {}", parsed.unwrap_err());
            } else {
                auto value  = parsed.unwrap();
                auto object = value.as_object();
                if (object.is_some()) {
                    (*object)->iter().for_each([&](auto entry) {
                        auto [key, value] = entry;
                        opts.initial_user_properties.insert(key->clone(), value->clone());
                    });
                } else {
                    rstd_warn("init.user_properties is not a JSON object; ignored");
                }
            }
        }

        waywallen_renderer_init_free(&init);
    }

    auto manifest_opt = weweb::LoadWebManifest(opts.workshop_dir);
    if (! manifest_opt) die("LoadWebManifest failed"_str);
    auto& manifest = *manifest_opt;
    merge_user_property_overrides(manifest.user_props, opts.initial_user_properties);
    state.user_properties = &manifest.user_props;

    ww_wescene::WebProducerDevice producer;
    if (! opts.render_node.is_empty()) {
        rstd_info("waywallen-weweb-renderer: render_node={} pinning Vulkan/CEF device",
                  opts.render_node);
        producer.SetRenderNode(opts.render_node.as_str());
    }
    if (! producer.Init()) die("WebProducerDevice::Init failed"_str);

    ww_pool_vulkan_init_t pi {};
    pi.instance           = producer.Instance();
    pi.physical_device    = producer.Physical();
    pi.device             = producer.Device();
    pi.queue              = producer.Queue();
    pi.queue_family_index = producer.QueueFamily();
    pi.get_instance_proc_addr =
        reinterpret_cast<void* (*)(void*, const char*)>(producer.InstanceDispatch().resolver);
    pi.device_uuid = producer.DeviceUuid();
    pi.driver_uuid = producer.DriverUuid();
    {
        ww_bridge_vk_dt_t dt {};
        ww_bridge_vk_dt_load(&dt, producer.InstanceDispatch().resolver, producer.Instance());
        if (int rc = ww_bridge_vk_query_render_node(
                &dt, producer.Physical(), &pi.drm_render_major, &pi.drm_render_minor);
            rc != 0) {
            rstd_warn("waywallen-weweb-renderer: drm render-node query failed ({}); "
                      "topology will be unknown to daemon",
                      rc);
        }
    }
    pi.drm_render_fd     = -1; // bridge opens by minor
    pi.image_usage_flags = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    // TRANSFER_DST is the default contract for any producer slot.
    // weweb additionally writes via vkCmdBlitImage in
    // WebProducerDevice::BlitToSlot (CEF source extent/format never
    // matches the slot), so OR in BLIT_DST.
    pi.format_feature_flags = VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;

    ww_pool_t* pool = nullptr;
    if (int rc = ww_bridge_pool_create(WW_POOL_BACKEND_VULKAN, &pi, &pool); rc != 0)
        die(rstd::format("ww_bridge_pool_create failed: {}", rc).as_str());

    auto adopted = ww_wescene::BridgeSession::Adopt(pool, state.sock);
    if (! adopted) {
        int error = errno;
        ww_bridge_pool_destroy(pool);
        die(rstd::format("bridge session socket dup failed: {}", error).as_str());
    }
    auto                           session = adopted.unwrap();
    ww_wescene::BridgeProducerCore core(session.clone());
    if (automatic_resolution) core.setRenderTargetCapabilities(render_resolution.capabilities);
    state.core = &core;
    state.host = &host;

    core.setOnReadyChanged([&](const ww_wescene::BridgeReadyEvent& event) {
        state.submitted_since_negotiate.store(false, rstd::sync::atomic::Ordering::Release);
        host.OnResize(static_cast<int>(event.width), static_cast<int>(event.height));
        enqueue_host_message(state, HostMsg::SyncPauseVisibility());
    });

    core.setOnFirstNegotiated([&]() {
        // Apply the daemon's initial fps once slots are live. Set the
        // initial volume too — we couldn't before OpenWallpaper because
        // there was no browser yet, but we can post a property update
        // now and the listener will pick it up.
        if (opts.initial_fps > u32()) {
            host.SetFrameRate(static_cast<int>(opts.initial_fps.to_primitive()));
        }
        apply_effective_volume(state);
        rstd_info("waywallen-weweb-renderer: negotiated, fps={} volume={:.2}",
                  opts.initial_fps,
                  effective_volume(state));
    });

    // BrowserHost::Init wants resources / locales relative to argv[0].
    auto exe_dir = executable_dir(argv[0]);
    auto acquired_profile =
        weweb::CefProfileLease::acquire(derive_cache_dir(opts.workshop_id.as_str()));
    if (acquired_profile.is_err()) {
        die(rstd::format("acquire CEF profile: {}", acquired_profile.unwrap_err()).as_str());
    }
    profile = Some(acquired_profile.unwrap());
    if (opts.shared_texture_enabled && ! producer.HasDrmModifierExt()) {
        // CEF pads its linear DMA-BUFs (e.g. 1920 -> 2048 pixels), and without explicit modifier
        // support Vulkan cannot import a pitch that differs from the packed one. Paint on the CPU
        // instead of rejecting every frame.
        rstd_info("waywallen-weweb-renderer: GPU lacks VK_EXT_image_drm_format_modifier, "
                  "using CPU paint instead of shared textures");
        opts.shared_texture_enabled = false;
    }
    weweb::BrowserHost::InitOptions ho;
    ho.resources_dir = exe_dir.clone();
    ho.locales_dir   = exe_dir.join("locales"_str);
    ho.cache_dir     = PathBuf::from(profile->path());
    if (opts.remote_debugging_port > i32()) {
        ho.enable_remote_debugging = true;
        ho.remote_debugging_port   = opts.remote_debugging_port.to_primitive();
    }
#if __is_target_os(linux)
    // Pick the session's platform like the helper processes do; the default
    // Wayland fails on X11 sessions. Shared-texture frames are unusable on
    // Ozone X11 (garbled on AMD, none on NVIDIA), so read frames back there.
    ho.ozone_platform = weweb::BrowserHost::SessionOzonePlatform();
    if (ho.ozone_platform == weweb::BrowserHost::OzonePlatform::X11)
        opts.shared_texture_enabled = false;
#endif
    ho.enable_audio           = opts.enable_audio;
    ho.shared_texture_enabled = opts.shared_texture_enabled;
    if (! opts.render_node.is_empty()) {
        ho.render_node_override = opts.render_node.clone();
    }
    if (! host.Init(ho)) die("BrowserHost::Init failed"_str);

    host.SetAudioResponseDemandCallback([&state](bool active) {
        set_audio_response_demand(state, active);
    });

    // OnAcceleratedPaint runs synchronously on the CEF UI thread (=
    // the thread that drives Pump, which is this main thread). Drain
    // any pending negotiate directive first so the slot pool reflects
    // the latest extent / fourcc before acquiring.
    host.SetAcceleratedPaintCallback([&state, &core, &producer](const weweb::DmaBufFrame& frame) {
        ++state.painted;
        if (! core.drainPendingDirective()) return;
        if (! core.ready()) return;
        if (frame.visible_width != static_cast<int>(core.width()) ||
            frame.visible_height != static_cast<int>(core.height()))
            return;

        auto imported = producer.Import(frame);
        if (imported.is_none()) return;

        submit_bridge_slot(state,
                           core,
                           [&producer, &imported](VkImage    slot_image,
                                                  VkExtent2D slot_extent,
                                                  VkFormat /*slot_format*/) {
                               return producer.BlitToSlot(*imported, slot_image, slot_extent);
                           });
    });

    host.SetCpuPaintCallback([&state, &core, &producer](const weweb::CpuPaintFrame& frame) {
        ++state.painted;
        if (! core.drainPendingDirective()) return;
        if (! core.ready()) return;
        if (frame.width != static_cast<int>(core.width()) ||
            frame.height != static_cast<int>(core.height()))
            return;

        submit_bridge_slot(
            state,
            core,
            [&producer, &frame](VkImage slot_image, VkExtent2D slot_extent, VkFormat slot_format) {
                return producer.UploadToSlot(frame, slot_image, slot_extent, slot_format);
            });
    });

    weweb::BrowserHost::OpenOptions open_opts;
    open_opts.shared_texture_enabled = opts.shared_texture_enabled;
    open_opts.initially_muted        = true;
    open_opts.frame_rate             = static_cast<int>(opts.initial_fps.to_primitive());
    if (! host.OpenWallpaper(manifest,
                             opts.workshop_dir,
                             static_cast<int>(opts.width.to_primitive()),
                             static_cast<int>(opts.height.to_primitive()),
                             open_opts)) {
        die("BrowserHost::OpenWallpaper failed"_str);
    }

    if (int rc = session->advertiseCaps(
            opts.width.to_primitive(), opts.height.to_primitive(), WW_MEM_HINT_DEVICE_LOCAL);
        rc != 0)
        die(rstd::format("ww_bridge_pool_advertise_caps failed: {}", rc).as_str());

    if (automatic_resolution &&
        session->sendTargetCapabilities(render_resolution.capabilities) != 0)
        die("failed to advertise render target capabilities"_str);

    rstd_info("waywallen-weweb-renderer: ready, advertised caps {}x{}", opts.width, opts.height);

    auto subscriptions = Arc<ww_wescene::BridgeSubscriptionController>::make(session.clone());
    *state.subscriptions.lock().unwrap() = Some(subscriptions.clone());
    auto event_kinds                     = BTreeSet<String>::make();
    event_kinds.insert("pointer"_Str);
    event_kinds.insert("mpris-v2"_Str);
    if (state.audio_response_demand.load(rstd::sync::atomic::Ordering::Acquire)) {
        event_kinds.insert("audio"_Str);
    }
    if (! subscriptions->replace(rstd::move(event_kinds))) {
        die("failed to register renderer event subscriptions"_str);
    }

    auto reader = rstd::thread::spawn([&]() {
        reader_loop(state);
    });
    if (reader.is_err()) die("failed to spawn bridge reader thread"_str);
    auto reader_handle = rstd::move(reader).unwrap_unchecked();

    auto next_audio_push = Instant::now();
    auto next_tick       = Instant::now();
    auto painted_at_kick = state.painted;

    while (! host.ShouldExit()) {
        if (state.shutdown.load(rstd::sync::atomic::Ordering::Acquire)) host.RequestClose();
        if (! host.IsClosing()) {
            drain_host_messages(state);
            core.drainPendingDirective();
            (void)core.republishRequestedFrame();
        }
        host.Pump();
        if (host.IsClosing()) {
            state.shutdown.store(true, rstd::sync::atomic::Ordering::Release);
            const auto delay         = frame_delay(state);
            const auto closing_delay = Duration::from_millis(u64(10));
            rstd::thread::sleep(delay < closing_delay ? delay : closing_delay);
            continue;
        }
        // CEF's OSR pacing goes idle without explicit invalidate kicks
        // (see project memory: CEF 147 OSR + DMA-BUF). Kick only when no
        // frame arrived since the last tick: on top of CEF's own frame timer
        // a kick per tick paints above windowless_frame_rate.
        if (state.painted == painted_at_kick) host.Invalidate();
        painted_at_kick = state.painted;

        const auto now = Instant::now();
        if (state.audio_response_demand.load(rstd::sync::atomic::Ordering::Acquire) &&
            now >= next_audio_push) {
            // Advance from the last deadline; restarting from `now` skips
            // pushes when the loop itself ticks every 33 ms.
            next_audio_push = next_audio_push + Duration::from_millis(u64(33));
            if (next_audio_push < now) next_audio_push = now;
            array<float, 128> response {};
            {
                auto audio = state.audio.lock().unwrap();
                if (audio->primed && now - audio->received <= Duration::from_millis(u64(250))) {
                    for (usize index {}; index < usize(64); ++index) {
                        response[index]             = audio->response.left[index];
                        response[index + usize(64)] = audio->response.right[index];
                    }
                }
            }
            host.PushAudioData(response.as_slice());
        }

        // Sleep until the next tick, not a full interval after the work, so
        // the loop keeps the target rate.
        next_tick       = next_tick + frame_delay(state);
        const auto wake = Instant::now();
        if (next_tick > wake) {
            rstd::thread::sleep(next_tick - wake);
        } else {
            next_tick = wake;
        }
    }

    state.shutdown.store(true, rstd::sync::atomic::Ordering::Release);
    ::shutdown(state.sock, SHUT_RD);
    rstd::move(reader_handle).join().unwrap();
    (void)subscriptions->replace(BTreeSet<String>::make());
    state.subscriptions.lock().unwrap()->take();
    host.Shutdown();
    session.reset();
    ww_bridge_close(state.sock);
    return 0;
}
} // namespace waywallen
