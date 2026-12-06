module;

module weweb;

import rstd;
import rstd.cppstd;

import :cef;
import :cef_internal;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::cppstd::as_str;
using rstd::cppstd::to_string;

namespace weweb
{

namespace
{

constexpr const char* kAudioDemandMessage = "weweb.audio-demand";

void SendAudioDemand(CefRefPtr<CefFrame> frame, int generation, bool active) {
    if (! frame) return;
    auto message = CefProcessMessage::Create(kAudioDemandMessage);
    auto args    = message->GetArgumentList();
    args->SetInt(0, generation);
    args->SetBool(1, active);
    frame->SendProcessMessage(PID_BROWSER, message);
}

class AudioDemandHandler final : public CefV8Handler {
public:
    AudioDemandHandler(CefRefPtr<CefFrame> frame, int generation)
        : m_frame(rstd::move(frame)), m_generation(generation) {}

    bool Execute(const CefString&, CefRefPtr<CefV8Value>, const CefV8ValueList& arguments,
                 CefRefPtr<CefV8Value>&, CefString&) override {
        if (arguments.size() != 1 || ! arguments[0]->IsBool()) return false;
        SendAudioDemand(m_frame, m_generation, arguments[0]->GetBoolValue());
        return true;
    }

    void AddRef() const override { m_ref_count.AddRef(); }
    bool Release() const override {
        if (m_ref_count.Release()) {
            delete this;
            return true;
        }
        return false;
    }
    bool HasOneRef() const override { return m_ref_count.HasOneRef(); }
    bool HasAtLeastOneRef() const override { return m_ref_count.HasAtLeastOneRef(); }

private:
    CefRefPtr<CefFrame> m_frame;
    int                 m_generation;
    CefRefCount         m_ref_count;
};

} // namespace

AppHandler::AppHandler() = default;

/*
arg: --no-sandbox
arg: --lang=en-US
arg: --log-severity=warning
arg: --resources-dir-path=...
arg: --locales-dir-path=.../locales
arg: --disable-features=GlicActorUi,AutofillActorMode,LensOverlay
*/

void AppHandler::OnBeforeCommandLineProcessing(const CefString&          process_type,
                                               CefRefPtr<CefCommandLine> cmd) {
    // Only tweak the browser process command line. Renderer / utility
    // helpers inherit the relevant switches from the browser anyway.
    if (! process_type.empty()) return;

    // WE web wallpapers are loose directory trees loaded as `file://` URLs.
    cmd->AppendSwitch("allow-file-access-from-files");
    cmd->AppendSwitch("disable-web-security");
    cmd->AppendSwitch("allow-chrome-scheme-url");

    // The `minimal` CEF Linux distribution does not ship the SUID sandbox
    // helper. Match `CefSettings.no_sandbox = true` at the cmdline level
    // so the switch propagates to all child procs.
    cmd->AppendSwitch("no-sandbox");
    // cmd->AppendSwitch("disable-gpu-sandbox");

    std::string features;
    std::string dis_features;
    if (cmd->HasSwitch("disable-features")) {
        dis_features = cmd->GetSwitchValue("disable-features").ToString();
        if (! dis_features.empty()) dis_features += ",";
        dis_features +=
            "Crashpad,AutofillServerCommunication,HardwareMediaKeyHandling,WebBluetooth,WebUSB";
    }

#if defined(__linux__)
    auto dis_vulkan = [&dis_features, &cmd] {
        if (! dis_features.empty()) dis_features += ",";
        dis_features += "Vulkan,VulkanFromANGLE,DefaultAngleVulkan,SkiaGraphite";
        cmd->AppendSwitch("disable-vulkan-surface");
    };
#endif

#if defined(__linux__)
    auto enable_shared = [this, &cmd] {
        if (! m_shared_texture_enabled) return;
        cmd->AppendSwitch("shared-texture-enabled");
        cmd->AppendSwitch("enable-zero-copy");
    };
#endif

#if defined(__linux__)
    features = "AcceleratedVideoDecodeLinuxZeroCopyGL,AcceleratedVideoDecodeLinuxGL,"
               "VaapiIgnoreDriverChecks,VaapiOnNvidiaGPUs,VaapiVideoDecodeLinuxGL";
    if (0) {
        // Vulkan
        cmd->AppendSwitch("vulkan");
        cmd->AppendSwitchWithValue("use-vulkan", "native");
        cmd->AppendSwitchWithValue("use-angle", "vulkan");
        cmd->AppendSwitchWithValue("use-gl", "angle");
        cmd->AppendSwitch("enable-raw-draw");
        cmd->AppendSwitch("enable-unsafe-webgpu");
        enable_shared();

        features.append(",DefaultAngleVulkan,VulkanFromANGLE,Vulkan,SkiaGraphite");
        cmd->AppendSwitchWithValue("ozone-platform", "x11");
    } else {
        // Gl-Egl
        cmd->AppendSwitchWithValue("use-gl", "angle");
        cmd->AppendSwitchWithValue("use-angle", "gl-egl");

        enable_shared();
        dis_vulkan();

        cmd->AppendSwitchWithValue("ozone-platform",
                                   m_ozone_platform == BrowserHost::OzonePlatform::X11 ? "x11"
                                                                                       : "wayland");
    }
#else
    // macOS uses Chromium's native Metal and VideoToolbox paths. Forcing the
    // Linux ANGLE/Ozone configuration here disables those platform backends.
    // CEF's windowless shared-texture switch is currently supported only on
    // Windows/D3D11. macOS delivers OSR frames through OnPaint instead.
    // Wallpapers do not persist credentials and should not prompt for
    // access to the user's login keychain.
    cmd->AppendSwitch("use-mock-keychain");
#endif
    if (! m_render_node_override.is_empty()) {
        cmd->AppendSwitchWithValue("render-node-override",
                                   to_string(m_render_node_override.as_str()));
    }

    cmd->AppendSwitch("enable-gpu");
    cmd->AppendSwitch("ignore-gpu-blocklist");
    cmd->AppendSwitch("enable-gpu-rasterization");
    cmd->AppendSwitch("enable-gpu-compositing");
    cmd->AppendSwitch("disable-software-rasterizer");
    cmd->AppendSwitch("off-screen-rendering-enabled");

    // Hardware decode and native GPU memory buffer switches below are Linux
    // backend controls. Chromium selects VideoToolbox on macOS by default.
#if defined(__linux__)
    cmd->AppendSwitch("enable-accelerated-video-decode");
    cmd->AppendSwitch("enable-native-gpu-memory-buffers");
#endif

    // cmd->AppendSwitch("disable-gpu-compositing");
    // cmd->AppendSwitch("disable-gpu-vsync");

#if defined(__linux__)
    cmd->AppendSwitchWithValue("enable-features", features);
    cmd->AppendSwitchWithValue("disable-features", dis_features);
#else
    if (! features.empty()) cmd->AppendSwitchWithValue("enable-features", features);
    if (! dis_features.empty()) cmd->AppendSwitchWithValue("disable-features", dis_features);
#endif

    // Autoplay video / audio without user-gesture prompts. WE wallpapers
    // routinely auto-play media on load.
    cmd->AppendSwitchWithValue("autoplay-policy", "no-user-gesture-required");

    // Skip KDE/GNOME password-store probes (kwalletd6 / libsecret /
    // klauncher D-Bus calls). Wallpapers never store credentials.
    cmd->AppendSwitchWithValue("password-store", "basic");

    // Misc
    cmd->AppendSwitch("no-first-run");
    cmd->AppendSwitch("no-default-browser-check");
    cmd->AppendSwitch("disable-plugins");
    cmd->AppendSwitch("disable-sync");
    cmd->AppendSwitch("disable-translate");
    cmd->AppendSwitch("disable-default-apps");
    cmd->AppendSwitch("disable-extensions");
    cmd->AppendSwitch("disable-client-side-phishing-detection");
    cmd->AppendSwitch("disable-popup-blocking");
    cmd->AppendSwitch("disable-pinch");
    cmd->AppendSwitch("metrics-recording-only");
    cmd->AppendSwitch("disable-component-update");
    cmd->AppendSwitch("disable-session-crashed-bubble");
    cmd->AppendSwitch("disable-search-engine-choice-screen");

    // Honour the host's enable_audio gate. Chromium never instantiates an
    // output stream when this switch is present, so no system audio device
    // (PulseAudio/PipeWire) gets opened.
    if (m_mute_audio) {
        cmd->AppendSwitch("mute-audio");
    }
}

void AppHandler::OnContextInitialized() {
    // Browser is created from BrowserHost::OpenWallpaper; nothing to do here.
}

void AppHandler::OnContextCreated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                  CefRefPtr<CefV8Context> context) {
    if (! frame || ! context) return;

    // Cancel selection in every frame without blocking wallpaper mouse handlers.
    frame->ExecuteJavaScript("window.addEventListener('selectstart', function(event) { "
                             "event.preventDefault(); }, true);",
                             "weweb://internal/disable_selection.js",
                             0);

    // WE runs web wallpapers on D3D, where `mediump`/`lowp` are 32-bit. GL ES
    // drivers (NVIDIA) honour them as 16-bit, so shaders written against WE can
    // overflow to Inf/NaN. Where the driver's `mediump` is narrower than its
    // `highp`, promote them before any page script compiles a shader.
    static const char kShaderPrecision[] =
        "(function(){"
        "  [window.WebGLRenderingContext, window.WebGL2RenderingContext].forEach(function(c){"
        "    if (!c || c.prototype.__weweb_highp) return;"
        "    var original = c.prototype.shaderSource, narrow = new WeakMap();"
        "    function isNarrow(gl){"
        "      if (!narrow.has(gl)){"
        "        var m = gl.getShaderPrecisionFormat(gl.FRAGMENT_SHADER, gl.MEDIUM_FLOAT),"
        "            h = gl.getShaderPrecisionFormat(gl.FRAGMENT_SHADER, gl.HIGH_FLOAT);"
        "        narrow.set(gl, !!m && !!h && h.precision > m.precision);"
        "      }"
        "      return narrow.get(gl);"
        "    }"
        "    c.prototype.shaderSource = function(shader, source){"
        "      if (arguments.length > 1 && isNarrow(this))"
        "        arguments[1] = String(source).replace(/\\b(?:mediump|lowp)\\b/g, 'highp');"
        "      return original.apply(this, arguments);"
        "    };"
        "    c.prototype.__weweb_highp = true;"
        "  });"
        "})();";
    frame->ExecuteJavaScript(kShaderPrecision, "weweb://internal/shader_precision.js", 0);

    if (! frame->IsMain()) return;

    if (browser) {
        if (auto props = m_user_props_json.get(browser->GetIdentifier()); props.is_some()) {
            frame->ExecuteJavaScript(
                to_string(BuildPropertyHookSnippet((*props)->as_str()).as_str()),
                "weweb://internal/property_listener_hook.js",
                0);
        }
    }

    const int generation = m_next_audio_context_generation++;
    (void)m_audio_context_generations.insert(reinterpret_cast<rstd::uintptr_t>(context.get()),
                                             int(generation));
    auto handler = CefRefPtr<AudioDemandHandler>(new AudioDemandHandler(frame, generation));
    context->GetGlobal()->SetValue("__weweb_setAudioDemand",
                                   CefV8Value::CreateFunction("__weweb_setAudioDemand", handler),
                                   V8_PROPERTY_ATTRIBUTE_DONTDELETE);
    SendAudioDemand(frame, generation, false);

    // WE web audio-response API. The page calls wallpaperRegisterAudioListener
    // to subscribe; the browser process feeds samples each tick by invoking
    // __weweb_pushAudio with a 128-float array (64 left + 64 right). Values
    // remain linear and may exceed 1 Installed here so it exists before the
    // page's own scripts run.
    static const char kAudioApi[] =
        "(function(){"
        "  if (window.__weweb_audio_installed) return;"
        "  window.__weweb_audio_installed = true;"
        "  var listeners = [];"
        "  window.wallpaperRegisterAudioListener = function(cb){"
        "    if (typeof cb !== 'function' || listeners.indexOf(cb) >= 0) return;"
        "    listeners.push(cb);"
        "    if (listeners.length === 1) window.__weweb_setAudioDemand(true);"
        "  };"
        "  window.wallpaperRemoveAudioListener = function(cb){"
        "    var i = listeners.indexOf(cb); if (i < 0) return;"
        "    listeners.splice(i, 1);"
        "    if (listeners.length === 0) window.__weweb_setAudioDemand(false);"
        "  };"
        "  window.__weweb_pushAudio = function(arr){"
        "    for (var i = 0; i < listeners.length; i++){"
        "      try { listeners[i](arr); } catch (e) {}"
        "    }"
        "  };"
        "})();";
    frame->ExecuteJavaScript(kAudioApi, "weweb://internal/audio_api.js", 0);

    // WE web media-integration API. Linux has no Windows-style global media
    // session, so the host renderer forwards the daemon's MPRIS snapshots as
    // these callbacks. The page registers listeners exactly as it would on
    // Windows; the last pushed values are cached and replayed to late
    // registrations (wallpapers often register from inline <script> tags
    // after this API is installed). An empty stopped snapshot (no MPRIS
    // player running) only updates playback, leaving the wallpaper's own
    // placeholder metadata alone.
    static const char kMediaApi[] =
        "(function(){"
        "  if (window.__weweb_media_installed) return;"
        "  window.__weweb_media_installed = true;"
        "  var integration = window.wallpaperMediaIntegration ||"
        "      (window.wallpaperMediaIntegration = {});"
        "  integration.PLAYBACK_STOPPED = 0;"
        "  integration.PLAYBACK_PLAYING = 1;"
        "  integration.PLAYBACK_PAUSED = 2;"
        "  integration.playback = integration.playback ||"
        "      { STOPPED: 0, PLAYING: 1, PAUSED: 2 };"
        "  var listeners = { status: [], properties: [], thumbnail: [],"
        "                    playback: [], timeline: [] };"
        "  var cache = { status: { enabled: true }, properties: null,"
        "                thumbnail: null, playback: null, timeline: null };"
        "  var timelineAt = 0, timelineRate = 1, timelineState = 0;"
        "  function timelineValue(){"
        "    var last = cache.timeline;"
        "    if (!last) return null;"
        "    var value = { duration: last.duration };"
        "    if (typeof last.position === 'number'){"
        "      var elapsed = timelineState === 1 ?"
        "          (performance.now() - timelineAt) / 1000 * timelineRate : 0;"
        "      value.position = Math.max(0, last.position + elapsed);"
        "      if (last.duration > 0) value.position = Math.min(value.position, last.duration);"
        "    }"
        "    return value;"
        "  }"
        "  function same(a, b){ return JSON.stringify(a) === JSON.stringify(b); }"
        "  function emit(kind, value){"
        "    if (cache[kind] && same(cache[kind], value)) return;"
        "    cache[kind] = value;"
        "    var list = listeners[kind];"
        "    for (var i = 0; i < list.length; i++){"
        "      try { list[i](value); } catch (e) {}"
        "    }"
        "  }"
        "  function register(kind){"
        "    return function(cb){"
        "      if (typeof cb !== 'function') return;"
        "      if (listeners[kind].indexOf(cb) >= 0) return;"
        "      listeners[kind].push(cb);"
        "      var value = kind === 'timeline' ? timelineValue() : cache[kind];"
        "      if (value){ try { cb(value); } catch (e) {} }"
        "    };"
        "  }"
        "  window.wallpaperRegisterMediaStatusListener = register('status');"
        "  window.wallpaperRegisterMediaPropertiesListener = register('properties');"
        "  window.wallpaperRegisterMediaThumbnailListener = register('thumbnail');"
        "  window.wallpaperRegisterMediaPlaybackListener = register('playback');"
        "  window.wallpaperRegisterMediaTimelineListener = register('timeline');"
        "  window.__weweb_pushMedia = function(m){"
        "    if (!m || typeof m !== 'object') return;"
        "    var hasMeta = !!(m.title || m.artist || m.albumTitle ||"
        "                    m.albumArtist || m.thumbnail);"
        "    var state = typeof m.state === 'number' ? m.state : 0;"
        "    if (hasMeta || state !== 0){"
        "      emit('properties', {"
        "        title: m.title || '', artist: m.artist || '', subTitle: '',"
        "        albumTitle: m.albumTitle || '', albumArtist: m.albumArtist || '',"
        "        genres: '', contentType: 'music'"
        "      });"
        "      if (typeof m.thumbnail === 'string'){"
        "        emit('thumbnail', {"
        "          thumbnail: m.thumbnail, primaryColor: '', secondaryColor: '',"
        "          tertiaryColor: '', textColor: '', highContrastColor: ''"
        "        });"
        "      }"
        "    }"
        "    emit('playback', { state: state });"
        "    var t = m.timeline;"
        "    if (!t || state === 0 ||"
        "        (!(t.position >= 0) && !(t.duration > 0))){"
        "      if (cache.timeline) emit('timeline', { position: 0, duration: 0 });"
        "      cache.timeline = null;"
        "      return;"
        "    }"
        "    timelineAt = performance.now();"
        "    timelineRate = typeof t.rate === 'number' && isFinite(t.rate) ? t.rate : 1;"
        "    timelineState = state;"
        "    var value = { duration: t.duration > 0 ? t.duration : 0 };"
        "    if (t.position >= 0 && isFinite(t.position)) value.position = t.position;"
        "    emit('timeline', value);"
        "  };"
        "})();";
    frame->ExecuteJavaScript(kMediaApi, "weweb://internal/media_api.js", 0);
}

void AppHandler::OnBrowserCreated(CefRefPtr<CefBrowser>         browser,
                                  CefRefPtr<CefDictionaryValue> extra_info) {
    if (! browser || ! extra_info || ! extra_info->HasKey(kUserPropsKey)) return;
    auto json = extra_info->GetString(kUserPropsKey).ToString();
    (void)m_user_props_json.insert(browser->GetIdentifier(), String::make(as_str(json).unwrap()));
}

void AppHandler::OnBrowserDestroyed(CefRefPtr<CefBrowser> browser) {
    if (browser) (void)m_user_props_json.remove(browser->GetIdentifier());
}

void AppHandler::OnContextReleased(CefRefPtr<CefBrowser> /*browser*/, CefRefPtr<CefFrame> frame,
                                   CefRefPtr<CefV8Context> context) {
    if (! frame || ! frame->IsMain() || ! context) return;
    auto found =
        m_audio_context_generations.remove(reinterpret_cast<rstd::uintptr_t>(context.get()));
    if (found.is_none()) return;
    SendAudioDemand(frame, *found, false);
}

} // namespace weweb
