export module owe.cli.waywallen.bridge_session;

import rstd;
export import owe.cli.waywallen.bridge;

using namespace rstd::prelude;
using rstd::collections::BTreeSet;
using rstd::sync::Arc;
using rstd::sync::Mutex;

export namespace ww_wescene
{

class BridgeSession final {
    struct Adopted {};

public:
    BridgeSession(Adopted, ww_pool_t* pool, int send_socket)
        : m_pool(pool), m_send_socket(send_socket) {}
    static Option<Arc<BridgeSession>> Adopt(ww_pool_t* pool, int control_socket);

    ~BridgeSession();

    BridgeSession(const BridgeSession&)            = delete;
    BridgeSession& operator=(const BridgeSession&) = delete;

    bool valid() const noexcept { return m_pool != nullptr && m_send_socket >= 0; }

    bool requestMediaControl(owe::MediaControl action) const;
    int  advertiseCaps(rstd::uint32_t width, rstd::uint32_t height, rstd::uint32_t mem_hints) const;
    int  applyDirective(const ww_pool_directive_t& directive) const;
    int  prepareTarget(const ww_pool_directive_t& directive, rstd::uint32_t width,
                       rstd::uint32_t height) const;
    int  commitTarget(rstd::uint64_t& generation) const;
    void abortTarget() const;
    int  sendTargetCapabilities(const waywallen_render_target_capabilities_t& caps) const;
    int  sendTargetResult(const waywallen_render_target_outcome_t& result) const;
    int  getExtent(rstd::uint32_t& out_width, rstd::uint32_t& out_height) const;
    int  tryAcquireAnyForRender(ww_pool_slot_acquire_result_t& out_result) const;
    int  submitAcquiredSlot(const ww_pool_slot_identity_t& identity, int producer_sync_fd,
                            ww_pool_slot_submit_result_t& out_result) const;
    int  tryRepublishLatest(ww_pool_republish_result_t& out_result) const;
    int  waitRepublishLatest(ww_pool_cancel_fn cancel, void* userdata,
                             ww_pool_republish_result_t& out_result) const;
    int  abortAcquiredSlot(const ww_pool_slot_identity_t& identity) const;
    int  sendBindFailed(const waywallen_bind_failure_t& failure) const;
    int  sendClearColor(float r, float g, float b, float a) const;
    int  setEventSubscriptions(rstd::uint64_t revision, const BTreeSet<String>& kinds) const;

private:
    ww_pool_t*         m_pool { nullptr };
    int                m_send_socket { -1 };
    Mutex<rstd::empty> m_send_mutex;
};

class BridgeSubscriptionController final {
public:
    explicit BridgeSubscriptionController(Arc<BridgeSession> session)
        : m_session(rstd::move(session)) {}

    bool replace(BTreeSet<String> kinds) const;
    bool set(ref<str> kind, bool enabled) const;
    void applied(const waywallen_event_subscription_result_t& event) const;
    bool acceptsAudio(rstd::uint64_t revision) const;

private:
    struct State {
        BTreeSet<String> desired { BTreeSet<String>::make() };
        rstd::uint64_t   next_revision { 1 };
        rstd::uint64_t   sent_revision { 0 };
        rstd::uint64_t   applied_revision { 0 };
        BTreeSet<String> applied { BTreeSet<String>::make() };
        bool             dirty { false };
    };
    bool sendLocked(State& state) const;

    Arc<BridgeSession> m_session;
    Mutex<State>       m_state;
};

} // namespace ww_wescene
