// The phone presenter's handlers (system.phone): the model's operations, answered from impl/Phone. Apache-2.0.
#include "lib/PhonePlugin.hh"

#include "lib/PhonePlugin_netgraph.hh"
#include "lib/ivx_plugin_codecs.hh"
#include "TimerService.hh"
#include "ParamsConfig.hh"
#include "model.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>

namespace system_phone {
namespace {

using system_ivx_plugin::PluginReason;
template <size_t N> void put(char (&to)[N], const std::string& from) { to[from.copy(to, N - 1)] = '\0'; }
namespace rt = ::theia::runtime;
using phone::CallTurn;

#define FOCUS(kind, word) system_ivxaudio_Focus##kind##_Focus##kind##_FOCUS_##word
constexpr int Reach = 300, Answered = 500;   // ms the audio service has: each call bounded, under handler_limit_ms
constexpr const char* Part = "phone";        // the platform's entry (audiod/README.md), and the role this plugin asks
constexpr const char* Role = "Call";
constexpr int TickMs = 1000;

// The audio service's node port, as the Call turn needs it
class AudioPort : public CallTurn::Port {
public:
    AudioPort(PhonePlugin& node, std::string start) : node_(node), start_(std::move(start)) {}
    CallTurn::Asked request() override {
        if (!reach()) return {};
        auto m = mine<FocusRequest>();
        put(m.service, Part);
        put(m.role, Role);
        m.mode = FOCUS(Mode, GAIN);   // renewed while the call lasts: a transient gain would pause, not duck (README)
        const auto r = rt::call<FocusAnswer>(*ref_, m, 0, Answered);
        if (r.tag != rt::CallTag::Reply || r.reply.reason == FOCUS(Reason, NO_ANSWER)) return {};
        if (r.reply.reason != FOCUS(Reason, OK)) {
            std::fprintf(stderr, "phone: the Call role was refused: reason %d\n", int(r.reply.reason));
            return {true, 0, CallTurn::State::None};
        }
        return {true, r.reply.lease, state(r.reply.state), r.reply.muted};
    }
    bool renew(uint64_t lease) override {
        if (!ref_) return false;
        auto m = mine<FocusRenew>();
        m.lease = lease;
        const auto r = rt::call<FocusAnswer>(*ref_, m, 0, Answered);
        return r.tag != rt::CallTag::Reply || r.reply.reason != FOCUS(Reason, UNKNOWN_LEASE);   // no answer: kept, "down" says the rest
    }
    void release(uint64_t lease) override {
        if (!ref_) return;
        auto m = mine<FocusRelease>();
        m.lease = lease;
        rt::call<FocusAnswer>(*ref_, m, 0, Answered);
    }
    CallTurn::Muted mute(bool on) override {
        if (!reach()) return {};
        auto m = mine<CallMuteAsk>();
        put(m.service, Part);
        put(m.role, Role);
        m.on = on;
        const auto r = rt::call<FocusAnswer>(*ref_, m, 0, Answered);
        if (r.tag != rt::CallTag::Reply || r.reply.reason == FOCUS(Reason, NO_ANSWER)) return {};
        switch (r.reply.reason) {
            case FOCUS(Reason, OK): return {CallTurn::Routed::Ok, r.reply.muted};
            case FOCUS(Reason, AUDIO_FAILED): return {CallTurn::Routed::Failed, r.reply.muted};
            default: return {CallTurn::Routed::Refused, r.reply.muted};
        }
    }
    bool tell(CallTurn::Phase phase, uint64_t link, uint64_t revision) override {
        if (!reach()) return false;
        auto m = mine<CallPhaseAsk>();
        put(m.service, Part);
        put(m.role, Role);
        m.phase = phase == CallTurn::Phase::Active    ? system_ivxaudio_CallPhase_CallPhase_CALL_ACTIVE
                  : phase == CallTurn::Phase::Ringing ? system_ivxaudio_CallPhase_CallPhase_CALL_RINGING
                                                      : system_ivxaudio_CallPhase_CallPhase_CALL_NONE;
        m.link = link;
        m.revision = revision;
        const auto r = rt::call<FocusAnswer>(*ref_, m, 0, Answered);
        if (r.tag != rt::CallTag::Reply || r.reply.reason == FOCUS(Reason, NO_ANSWER)) return false;
        if (r.reply.reason != FOCUS(Reason, OK)) std::fprintf(stderr, "phone: the call's phase was refused: reason %d\n", int(r.reply.reason));
        return true;
    }
    CallTurn::Routed route(phone::Sound to) override {
        if (!reach()) return CallTurn::Routed::NoAnswer;
        auto m = mine<CallRouteAsk>();
        put(m.service, Part);
        put(m.role, Role);
        m.route = to == phone::Sound::Car ? system_ivxaudio_CallRoute_CallRoute_ROUTE_CAR : system_ivxaudio_CallRoute_CallRoute_ROUTE_HANDSET;
        const auto r = rt::call<FocusAnswer>(*ref_, m, 0, Answered);
        if (r.tag != rt::CallTag::Reply || r.reply.reason == FOCUS(Reason, NO_ANSWER)) return CallTurn::Routed::NoAnswer;
        switch (r.reply.reason) {
            case FOCUS(Reason, OK): return CallTurn::Routed::Ok;
            case FOCUS(Reason, NO_CARD): return CallTurn::Routed::NoCard;
            case FOCUS(Reason, AUDIO_FAILED): return CallTurn::Routed::Failed;
            default: return CallTurn::Routed::Refused;
        }
    }
    void gone() { ref_.reset(); }
    static CallTurn::State state(system_ivxaudio_FocusState s) {
        switch (s) {
            case FOCUS(State, ACTIVE): return CallTurn::State::Granted;
            case FOCUS(State, PENDING):
            case FOCUS(State, DELAYED):
            case FOCUS(State, SUSPENDED): return CallTurn::State::Waiting;
            default: return CallTurn::State::None;
        }
    }

private:
    bool reach() {
        if (ref_) return true;
        auto ref = std::make_unique<netgraph::AudioPortRef>();
        if (!ref->connect(Reach)) return false;
        ref_ = std::move(ref);
        ref_->monitor(node_);   // "down:ivx_audiod" when it goes
        return true;
    }
    template <class M> M mine() const {
        M m{};
        m.plugin = PhonePlugin::kTipcInstance;
        put(m.start, start_);
        return m;
    }
    PhonePlugin& node_;
    const std::string start_;
    std::unique_ptr<netgraph::AudioPortRef> ref_;
};

// A call in progress takes the Call role: dialling, ringing at the other side, active or held. A ring alone does not.
bool calling(const phone::View& v) {
    for (const auto& c : v.active)
        if (c.state == phone::CallState::Dialling || c.state == phone::CallState::Alerting || c.state == phone::CallState::Active ||
            c.state == phone::CallState::Held)
            return true;
    return false;
}

// What the link is in: a call before a ring before nothing
CallTurn::Phase phase_of(const phone::View& v) {
    if (calling(v)) return CallTurn::Phase::Active;
    for (const auto& c : v.active)
        if (c.state == phone::CallState::Incoming || c.state == phone::CallState::Waiting) return CallTurn::Phase::Ringing;
    return CallTurn::Phase::Quiet;
}

// The phase and the Call turn follow the phone's calls, at each change and at each tick while they are busy
void follow(PhonePlugin& node, PhonePluginState& s) {
    const phone::View v = s.phone->now();
    const auto now = std::chrono::steady_clock::now();
    s.turn->phase(phase_of(v), v.session, now);   // first: her hearing ends before the call takes its turn
    s.turn->calls(calling(v), now);
    if (s.turn->busy() && !s.ticking) {
        s.ticking = true;
        rt::process_timers().send_after(TickMs, node, "turn");
    }
}


PluginReason reason(phone::Said s) {
    switch (s) {
        case phone::Said::Ok: return system_ivx_plugin::PLUGIN_OK;
        case phone::Said::Invalid: return system_ivx_plugin::PLUGIN_INVALID;
        case phone::Said::NoSuch: return system_ivx_plugin::PLUGIN_NO_SUCH;
        case phone::Said::Refused: break;
    }
    return system_ivx_plugin::PLUGIN_REFUSED;
}

PhoneState whole(const PhonePluginState& s) {
    PhoneState m{};
    m.has_stamp = true;
    put(m.stamp.start, s.start);
    m.stamp.revision = s.revision;
    const phone::View v = s.phone->now();
    m.adapter = v.adapter;
    for (const auto& d : v.devices) {
        if (m.devices_count == sizeof m.devices / sizeof m.devices[0]) break;
        auto& o = m.devices[m.devices_count++];
        put(o.device, d.id);
        put(o.label, d.label);
        o.connected = d.connected;
        o.selected = d.id == v.selected;
    }
    m.session = v.session;
    m.calls = static_cast<PhoneFunction>(v.calls);
    m.contacts = static_cast<PhoneFunction>(v.contacts);
    m.history = static_cast<PhoneFunction>(v.history);
    m.signal = v.signal;
    m.battery = v.battery;
    put(m.carrier, v.op);
    const auto now = std::chrono::steady_clock::now();
    for (const auto& c : v.active) {
        if (m.active_count == sizeof m.active / sizeof m.active[0]) break;
        auto& o = m.active[m.active_count++];
        o.call = c.id;
        o.direction = c.out ? PHONE_OUT : PHONE_IN;
        o.state = static_cast<PhoneCallState>(c.state);
        o.ended = static_cast<PhoneEnded>(c.ended);
        put(o.number, c.number);
        put(o.name, c.name);
        o.since_s = c.was_active && c.state != phone::CallState::Ended
                        ? uint32_t(std::chrono::duration_cast<std::chrono::seconds>(now - c.active_at).count()) : 0;
        // Where the call is heard: as the audio service last took it (Route), while the Call turn is ours; else not said
        o.sound = static_cast<PhoneSound>(s.turn ? s.turn->sound() : phone::Sound::Unset);
        o.phone_muted = v.phone_muted;
    }
    m.muted = s.turn && s.turn->muted();   // the call's mute on the car's side: the audio service's word alone
    m.pairing = static_cast<PhonePairing>(v.pairing);
    put(m.code, v.code);
    m.parked = v.parked;
    return m;
}

PhoneAnswer answered(const phone::Result& r, const PhonePluginState& s) {
    PhoneAnswer out{};
    out.reason = reason(r.said);
    out.has_state = true;
    out.state = whole(s);
    return out;
}

}  // namespace

void PhonePlugin::init(PhonePluginState& s) {
    s.start = ivx::plugin::newStart();
    const auto params = ::theia::runtime::get_config().node(kNodeName);
    phone::Config c;
    c.bus = params.str("bus", "system");
    c.contacts_again_s = params.u32("contacts_again_s", 600);
    c.page_unit_ms = params.u32("page_unit_ms", 1000);
    c.book_kept_ms = params.u32("book_kept_ms", 120000);
    c.aa_handoff = params.str("aa_handoff", "");   // the Android Auto plugin's IVX_AA_BT_HANDOFF
    // obexd writes the vCards into the plugin's RuntimeDirectory (tmpfs, IVX-IMP-003 v0.2 section 5)
    const char* runtime = std::getenv("RUNTIME_DIRECTORY");
    std::string dir = runtime ? runtime : "/run/ivx-phone";
    dir = dir.substr(0, dir.find(':'));
    c.vcards = dir;
    s.phone = std::make_unique<phone::Phone>(c, [this] { ::theia::runtime::post_info(*this, "state"); });
    s.phone->start();
    // Parked is State Management's word; Unknown and no answer are not parked, and pairing stays closed. Told too when it
    // starts or stops answering: the stand-in's word goes then.
    s.watch = std::make_unique<ivx::CarWatch>([p = s.phone.get()](ivx::CarState now, bool heard) { p->car(heard && now == ivx::CarState::Parked, 0); });
    pg_watch<PhoneState>([this] { ::theia::runtime::post_info(*this, "listeners"); });
    const ivx::plugin::Identity me{tipc_instance(), "phone", s.start, "0.3.3", ivx::plugin::Model};
    s.attach = std::make_unique<ivx::plugin::Attach>(ivx::plugin::Peer::Core, me);
    s.nina = std::make_unique<ivx::plugin::Attach>(ivx::plugin::Peer::Nina, me);
    s.audio = std::make_unique<AudioPort>(*this, s.start);
    s.turn = std::make_unique<CallTurn>(*s.audio);
    ::theia::runtime::post_info(*this, "turn");   // the phase is said at the start
}


// What the turn shows in the state: where the call is heard, and its mute
static std::pair<phone::Sound, bool> shown(const PhonePluginState& s) { return {s.turn->sound(), s.turn->muted()}; }

void PhonePlugin::handle_info(const char* info, PhonePluginState& s) {
    const std::string i = info;
    if (i == "turn") s.ticking = false;
    if (i == "state" || i == "turn" || i == "down:ivx_audiod") {
        const auto before = shown(s);
        if (i == "down:ivx_audiod") {   // the audio service went away: whoever comes next knows no lease of ours
            static_cast<AudioPort&>(*s.audio).gone();
            s.turn->gone();
        }
        follow(*this, s);
        if (i != "state" && shown(s) == before) return;   // nothing shown changed
        ++s.revision;
        broadcast_events_phone_state(whole(s));
        s.nina->changed(s.revision);
        return;
    }
    if (i == "listeners") broadcast_events_phone_state(whole(s));
}

void PhonePlugin::handle_cast(const FocusDecision& m, PhonePluginState& s) {
    const auto before = shown(s);
    s.turn->decided(m.lease, AudioPort::state(m.state));
    follow(*this, s);
    if (shown(s) != before) {
        ++s.revision;
        broadcast_events_phone_state(whole(s));
        s.nina->changed(s.revision);
    }
}

PhoneState PhonePlugin::handle_call(const PhoneNow&, PhonePluginState& s) { return whole(s); }

PhoneAnswer PhonePlugin::handle_call(const PhoneDial& m, PhonePluginState& s) {
    return answered(s.phone->dial(m.session, m.number, m.contact), s);
}

PhoneAnswer PhonePlugin::handle_call(const PhoneAnswerAsk& m, PhonePluginState& s) {
    return answered(s.phone->answer(m.session, m.call), s);
}

// A ring only: HangUp never declines (IVX-IMP-003 v0.2 section 4)
PhoneAnswer PhonePlugin::handle_call(const PhoneDeclineAsk& m, PhonePluginState& s) {
    return answered(s.phone->decline(m.session, m.call), s);
}

PhoneAnswer PhonePlugin::handle_call(const PhoneHangUpAsk& m, PhonePluginState& s) {
    return answered(s.phone->hang_up(m.session, m.call), s);
}

PhoneAnswer PhonePlugin::handle_call(const PhoneHoldAsk& m, PhonePluginState& s) {
    return answered(s.phone->hold(m.session, m.call), s);
}

PhoneAnswer PhonePlugin::handle_call(const PhoneSwapAsk& m, PhonePluginState& s) {
    return answered(s.phone->swap(m.session, m.call), s);
}

PhoneAnswer PhonePlugin::handle_call(const PhoneTones& m, PhonePluginState& s) {
    return answered(s.phone->tones(m.session, m.call, m.digits), s);
}

// The call's mute, on the car's side: asked of the audio service (Mute), as oFono's hands-free driver has none (revisor's
// ruling, step 6). `muted` changes only by the service's answer.
PhoneAnswer PhonePlugin::handle_call(const PhoneMute& m, PhonePluginState& s) {
    const phone::View v = s.phone->now();
    if (v.calls != phone::Fn::Ready) return answered({phone::Said::Refused, "no phone is connected for calls"}, s);
    if (!calling(v)) return answered({phone::Said::Refused, "there is no call to mute"}, s);
    follow(*this, s);   // the turn as the calls are now
    const auto r = s.turn->mute(m.on);
    ++s.revision;
    broadcast_events_phone_state(whole(s));
    s.nina->changed(s.revision);
    switch (r) {
        case CallTurn::Routed::Ok: return answered({}, s);
        case CallTurn::Routed::Failed: return answered({phone::Said::Refused, "the audio graph did not do it"}, s);
        case CallTurn::Routed::NoAnswer: return answered({phone::Said::Refused, "the audio service did not answer"}, s);
        default: break;
    }
    return answered({phone::Said::Refused, "the call's turn is not granted"}, s);
}

// Where the call is heard: asked of the audio service (Route), which sets the phone's card; never a card connected here
PhoneAnswer PhonePlugin::handle_call(const PhoneSoundTo& m, PhonePluginState& s) {
    const phone::View v = s.phone->now();
    if (m.sound != PHONE_SOUND_CAR && m.sound != PHONE_SOUND_HANDSET) return answered({phone::Said::Invalid, "the car or the phone"}, s);
    if (v.calls != phone::Fn::Ready) return answered({phone::Said::Refused, "no phone is connected for calls"}, s);
    if (m.session != v.session) return answered({phone::Said::Refused, "that was an earlier link of the phone"}, s);
    if (!calling(v)) return answered({phone::Said::Refused, "there is no call"}, s);
    follow(*this, s);   // the turn as the calls are now
    const auto r = s.turn->sound(m.sound == PHONE_SOUND_CAR ? phone::Sound::Car : phone::Sound::Handset);
    ++s.revision;
    broadcast_events_phone_state(whole(s));
    s.nina->changed(s.revision);
    switch (r) {
        case CallTurn::Routed::Ok: return answered({}, s);
        case CallTurn::Routed::NoCard: return answered({phone::Said::Refused, "the phone's card is not there"}, s);
        case CallTurn::Routed::Failed: return answered({phone::Said::Refused, "the audio graph did not do it"}, s);
        case CallTurn::Routed::NoAnswer: return answered({phone::Said::Refused, "the audio service did not answer"}, s);
        case CallTurn::Routed::Refused: break;
    }
    return answered({phone::Said::Refused, "the call's turn is not granted"}, s);
}

// ---- Nina's part: nothing of what is asked or answered here is written to a log ----------------------------------------
namespace {
PhoneLine line(const phone::View& v) {
    using C = phone::CallState;
    if (v.calls != phone::Fn::Ready) return PHONE_LINE_NO_PHONE;
    PhoneLine out = PHONE_LINE_FREE;
    for (const auto& c : v.active) {   // of several, the one that stands longest in the way: a call, a dial, a ring
        if (c.state == C::Active || c.state == C::Held) return PHONE_LINE_CALL;
        if (c.state == C::Dialling || c.state == C::Alerting) out = PHONE_LINE_DIALS;
        else if ((c.state == C::Incoming || c.state == C::Waiting) && out == PHONE_LINE_FREE) out = PHONE_LINE_RINGS;
    }
    return out;
}
template <class Reply> void matched(Reply& out, const phone::Matches& m) {
    out.reason = reason(m.said);
    out.why = static_cast<PhoneWhy>(m.why);
    out.total = m.total;
    for (const auto& c : m.rows) {
        if (out.matches_count == sizeof out.matches / sizeof out.matches[0]) break;
        auto& o = out.matches[out.matches_count++];
        put(o.name, c.name);
        for (const auto& n : c.numbers) {
            if (o.numbers_count == sizeof o.numbers / sizeof o.numbers[0]) break;
            auto& on = o.numbers[o.numbers_count++];
            put(on.label, n.label);
            put(on.number, n.number);
        }
    }
}
PhoneCalled called(const phone::Called& c) {
    PhoneCalled out{};
    matched(out, c.not_dialled);
    put(out.name, c.name);
    put(out.label, c.label);
    return out;
}
}  // namespace

PhoneLineState PhonePlugin::handle_call(const PhoneLineNow&, PhonePluginState& s) {
    PhoneLineState m{};
    m.has_stamp = true;
    put(m.stamp.start, s.start);
    m.stamp.revision = s.revision;
    const phone::View v = s.phone->now();
    m.line = line(v);
    m.contacts = static_cast<PhoneFunction>(v.contacts);
    m.history = static_cast<PhoneFunction>(v.history);
    m.signal = v.signal;
    m.battery = v.battery;
    m.dialled = static_cast<PhoneDialled>(v.dialled);
    return m;
}

PhoneFound PhonePlugin::handle_call(const PhoneFind& m, PhonePluginState& s) {
    PhoneFound out{};
    matched(out, s.phone->find(m.name, m.with_numbers));
    return out;
}

PhoneCalled PhonePlugin::handle_call(const PhoneCallTo& m, PhonePluginState& s) {
    return called(s.phone->call_to(m.name, m.label, m.number, m.chosen));
}

PhoneCalled PhonePlugin::handle_call(const PhoneRedial&, PhonePluginState& s) { return called(s.phone->redial()); }

PhoneContacts PhonePlugin::handle_call(const PhoneContactsAsk& m, PhonePluginState& s) {
    const auto page = s.phone->contacts(m.session, m.query, m.from, m.count);
    PhoneContacts out{};
    out.reason = reason(page.said);
    out.total = page.total;
    for (const auto& c : page.rows) {
        if (out.rows_count == sizeof out.rows / sizeof out.rows[0]) break;
        auto& o = out.rows[out.rows_count++];
        put(o.contact, c.id);
        put(o.name, c.name);
        for (const auto& n : c.numbers) {
            if (o.numbers_count == sizeof o.numbers / sizeof o.numbers[0]) break;
            auto& on = o.numbers[o.numbers_count++];
            put(on.label, n.label);
            put(on.number, n.number);
        }
    }
    return out;
}

PhoneRecents PhonePlugin::handle_call(const PhoneRecentsAsk& m, PhonePluginState& s) {
    const auto page = s.phone->recents(m.session, m.from, m.count);
    PhoneRecents out{};
    out.reason = reason(page.said);
    out.total = page.total;
    for (const auto& r : page.rows) {
        if (out.rows_count == sizeof out.rows / sizeof out.rows[0]) break;
        auto& o = out.rows[out.rows_count++];
        o.direction = r.out ? PHONE_OUT : PHONE_IN;
        o.missed = r.missed;
        put(o.number, r.number);
        put(o.name, r.name);
        o.ago_s = r.ago_s;
    }
    return out;
}

PhoneAnswer PhonePlugin::handle_call(const PhonePairingOpen& m, PhonePluginState& s) {
    return answered(s.phone->pairing_open(m.seconds), s);
}

PhoneAnswer PhonePlugin::handle_call(const PhonePairingConfirm& m, PhonePluginState& s) {
    return answered(s.phone->pairing_confirm(m.device, m.yes), s);
}

PhoneAnswer PhonePlugin::handle_call(const PhoneSelectAsk& m, PhonePluginState& s) {
    return answered(s.phone->select(m.device), s);
}

// The bond, and what memory held of the phone
PhoneAnswer PhonePlugin::handle_call(const PhoneForgetAsk& m, PhonePluginState& s) {
    return answered(s.phone->forget(m.device), s);
}

// The stand-in's word on the car, for a rig without State Management: refused while State Management answers.
PhoneAnswer PhonePlugin::handle_call(const PhoneCar& m, PhonePluginState& s) {
    if (s.watch && s.watch->heard()) return answered(phone::Result{phone::Said::Refused, "the car's state is State Management's"}, s);
    return answered(s.phone->car(m.parked, m.lasts_ms), s);
}

PhoneProfileAnswer PhonePlugin::handle_call(const PhoneProfileAsk&, PhonePluginState&) {
    // Step 4 of the plan, built when M5's wireless start begins
    PhoneProfileAnswer out{};
    out.reason = system_ivx_plugin::PLUGIN_REFUSED;
    return out;
}

}  // namespace system_phone
