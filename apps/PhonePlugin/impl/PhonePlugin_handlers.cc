// The phone presenter's handlers (system.phone): the model's operations, answered from impl/Phone. Apache-2.0.
#include "lib/PhonePlugin.hh"

#include "lib/ivx_plugin_codecs.hh"
#include "ParamsConfig.hh"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace system_phone {
namespace {

using system_ivx_plugin::PluginReason;

template <size_t N> void put(char (&to)[N], const std::string& from) { to[from.copy(to, N - 1)] = '\0'; }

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
        // Where the sound is, is the audio service's to say (IVX-IMP-003 v0.2 section 3): not known here yet
        o.sound = PHONE_SOUND_UNSET;
        o.phone_muted = v.phone_muted;
    }
    m.muted = false;   // our microphone's link is the audio service's (ivx-audiod): not told here yet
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
    s.attach = std::make_unique<ivx::plugin::Attach>(ivx::plugin::Peer::Core, ivx::plugin::Identity{tipc_instance(), "phone", s.start, "0.1.0", ""});
}

void PhonePlugin::handle_info(const char* info, PhonePluginState& s) {
    const std::string i = info;
    if (i == "state") ++s.revision;
    if (i == "state" || i == "listeners") broadcast_events_phone_state(whole(s));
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

PhoneAnswer PhonePlugin::handle_call(const PhoneMute&, PhonePluginState& s) {
    // Our microphone's link in the audio graph is ivx-audiod's; its operation is step 6 of the plan
    return answered(phone::Result{phone::Said::Refused, "the audio service's microphone link is not built yet"}, s);
}

PhoneAnswer PhonePlugin::handle_call(const PhoneSoundTo&, PhonePluginState& s) {
    // Asked of ivx-audiod (the CALL role's route), never a card connected here: revisor's ruling (a). Not built yet there
    return answered(phone::Result{phone::Said::Refused, "the audio service's CALL route is not built yet"}, s);
}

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
