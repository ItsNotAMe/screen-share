#pragma once
#include "InputProtocol.h"
#include <memory>
#include <vector>

namespace screenshare::input {
enum class Reason { None, Unavailable, Revoked, Disconnected, Watchdog, Backpressure, Backend, SourceChanged, Ownership };
struct Status {
    std::string peer;
    uint8_t requested = 0, granted = 0;
    uint64_t permission = 0, applied = 0, rejected = 0, coalesced = 0;
    bool ready = false;
    bool grantPending = false;
    bool revokePending = false; // Viewer waits for host permission acknowledgement.
    bool selectiveRelease = false; // Advertised by the host's control-channel protocol.
    uint8_t releasePending = 0; // Locally withdrawn controls awaiting host acknowledgement.
    bool paused = false; // Host neutralized input after a gap; capabilities remain granted.
    Reason reason = Reason::None;
    // Local service observations only, never network or input-to-photon latency.
    // Timings expire after one second and reset on permission/connection changes.
    std::optional<uint64_t> queueWaitUs, backendApplyUs;
    unsigned reliableQueued = 0, stateQueued = 0;
    bool transportBlocked = false;
    bool hostInputEnabled = false; // Local host can currently accept new input grants.
    uint8_t pendingCapabilities = 0; // Reserved while the host applies a grant.
};
inline bool ExclusiveControlInUse(const std::vector<Status>& states,const std::string& peer,uint8_t caps) {
    for(const auto& s:states)if(s.peer!=peer && (caps & (Mouse|Keyboard) & (s.granted|s.pendingCapabilities)))return true;
    return false;
}
// Invoked exclusively on the service's owned input thread, outside the public
// mailbox mutex. Driver operations must return promptly; hung native calls cannot
// be preempted. Late grant completion is revalidated against the permission epoch.
// Release must neutralize every held device for this peer.
// No OS injection exists in the portable service. Missing sink means no grants.
class Sink {
public:
    virtual ~Sink() = default;
    virtual bool Grant(const std::string& peer, uint8_t capabilities, int padSlot) = 0;
    virtual bool Apply(const std::string& peer, const Event&) = 0;
    virtual void Release(const std::string& peer) noexcept = 0;
    virtual bool Healthy(const std::string&) { return true; }
    // Neutralize held input without giving up devices/ownership. Returning false
    // requires full release/revocation. Runs only on the input owner thread.
    virtual bool Pause(const std::string&) { return false; }
    // Neutralize held state and retain only a subset, keeping surviving devices
    // allocated. False uses the existing release/regrant compatibility path.
    virtual bool Restrict(const std::string&, uint8_t) { return false; }
};
// Thread-safe high-frequency port. Kept separate from RoomSession status and HTTP.
// A true return means bounded local acceptance, never host permission or injection.
class Port {
public:
    virtual ~Port() = default;
    // End this publication immediately. Ignore on a viewing session.
    virtual void EndHostInput() = 0;
    // A source edit can include a mute before capture replacement. Hold off
    // grants for that whole edit, independently of native capture readiness.
    virtual void SetSourceEditPending(bool) = 0;
    // Requests accumulate independently of already granted controls.
    virtual bool Request(const std::string&, uint8_t) = 0;
    virtual bool Grant(const std::string&, uint8_t) = 0;
    virtual void Deny(const std::string&, uint8_t capabilities = 7) = 0; // Dismiss these requests; current grants remain active.
    virtual void Revoke(const std::string& peer = {}) = 0;
    // Withdraw only these grants/requests; never adds permission. False leaves
    // state unchanged when an older host cannot acknowledge selective release.
    virtual bool Release(const std::string&, uint8_t) { return false; }
    virtual bool Submit(const std::string&, Event) = 0;
    // Polling owners are tied to one grant. A late read/cleanup from an old
    // owner must neither submit into nor revoke a newer permission epoch.
    virtual bool SubmitIfCurrent(const std::string&, uint64_t permission, Event) = 0;
    virtual void RevokeIfCurrent(const std::string&, uint64_t permission, uint8_t requiredCapabilities = 0) = 0;
    virtual std::vector<Status> Read() const = 0;
};
struct Packet { bool reliable; std::vector<uint8_t> bytes; };
class Service final : public Port {
public:
    explicit Service(bool host, std::shared_ptr<Sink> = {});
    ~Service() override;
    // Native transport binds the authenticated peer to each negotiated connection.
    // Binding changes and ready=false invalidate grants; no implicit regrant.
    void Bind(const std::string& peer, const std::string& connection, bool ready, bool selectiveRelease = false);
    void Remove(const std::string& peer);
    void Receive(const std::string& peer, bool reliable, std::span<const uint8_t>);
    std::vector<Packet> Drain(const std::string& peer, bool reliableWritable, bool stateWritable);
    void TransportFailed(const std::string& peer);
    // Revoke before changing source/coordinate geometry or controller allocation.
    void Configure(uint8_t allowedCapabilities, unsigned localGamepads);
    // Runtime owner only. Finish any in-flight driver work and release held
    // devices before allowing the capture worker to change the target.
    void SuspendForCaptureSwitch();
    // Runtime-owner only (not concurrent with another Close/destruction).
    // Invalidates immediately; joins the input owner and releases sinks.
    void Close();
    void EndHostInput() override;
    void SetSourceEditPending(bool) override;
    bool Request(const std::string&, uint8_t) override;
    bool Grant(const std::string&, uint8_t) override;
    void Deny(const std::string&, uint8_t capabilities = 7) override;
    void Revoke(const std::string& peer = {}) override;
    bool Release(const std::string&, uint8_t) override;
    bool Submit(const std::string&, Event) override;
    bool SubmitIfCurrent(const std::string&, uint64_t permission, Event) override;
    void RevokeIfCurrent(const std::string&, uint64_t permission, uint8_t requiredCapabilities = 0) override;
    std::vector<Status> Read() const override;
private:
    bool SubmitImpl(const std::string&, Event, std::optional<uint64_t> permission);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
