// The presenter's state as qml/ reads it, and what a person asks for as the presenter's operations. Apache-2.0.
//
// The view holds nothing of its own: the calls, the devices and the pairing are the presenter's state, told at each change; the
// contacts and the recent calls are asked a page at a time and are never kept here (SEC-P08). Words, not numbers, cross to the
// QML: "incoming", "car", "ready".
#include "lib/PhoneView.hh"
#include "lib/ivx_plugin_codecs.hh"

#include <QDateTime>
#include <QVariantList>
#include <algorithm>

namespace system_phone {

namespace rt = ::theia::runtime;

namespace {

QString word(PhoneFunction f) {
    switch (f) {
    case PHONE_READY: return "ready";
    case PHONE_NOT_OFFERED: return "not_offered";
    case PHONE_REFUSED: return "refused";
    case PHONE_FAILED: return "failed";
    default: return "";
    }
}
QString word(PhoneCallState s) {
    switch (s) {
    case PHONE_INCOMING: return "incoming";
    case PHONE_WAITING: return "waiting";
    case PHONE_DIALLING: return "dialling";
    case PHONE_ALERTING: return "alerting";
    case PHONE_ACTIVE: return "active";
    case PHONE_HELD: return "held";
    case PHONE_ENDED: return "ended";
    default: return "";
    }
}
QString word(PhoneEnded e) {
    switch (e) {
    case PHONE_ENDED_LOCAL: return "local";
    case PHONE_ENDED_REMOTE: return "remote";
    case PHONE_ENDED_NETWORK: return "network";
    case PHONE_ENDED_LINK: return "link";
    case PHONE_ENDED_UNCONFIRMED: return "unconfirmed";
    case PHONE_ENDED_REFUSED: return "refused";
    default: return "";
    }
}
QString word(PhoneSound s) {
    switch (s) {
    case PHONE_SOUND_CAR: return "car";
    case PHONE_SOUND_HANDSET: return "handset";
    case PHONE_SOUND_NONE: return "none";
    default: return "";
    }
}
QString word(PhonePairing p) {
    switch (p) {
    case PHONE_PAIRING_CLOSED: return "closed";
    case PHONE_PAIRING_OPEN: return "open";
    case PHONE_PAIRING_CONFIRM: return "confirm";
    case PHONE_PAIRING_DONE: return "done";
    case PHONE_PAIRING_FAILED: return "failed";
    default: return "";
    }
}
QString word(system_ivx_plugin::PluginReason r) {
    switch (r) {
    case system_ivx_plugin::PLUGIN_OK: return "ok";
    case system_ivx_plugin::PLUGIN_REFUSED: return "refused";
    default: return "failed";
    }
}

QString text(const char* s) { return QString::fromUtf8(s); }

// A text into a fixed field: false when it does not fit (nothing is cut short: a number cut short dials someone else).
template <size_t N> bool put(char (&to)[N], const QVariant& from) {
    const auto bytes = from.toString().toUtf8();
    if (size_t(bytes.size()) >= N) return false;
    std::fill(std::begin(to), std::end(to), 0);
    std::copy(bytes.begin(), bytes.end(), to);
    return true;
}

uint32_t u32(const QVariantMap& a, const char* key) { return a.value(key).toUInt(); }

// An operation of the presenter that answers with its state: the state is told, the answer says whether it was taken.
template <class M> std::optional<QVariantMap> asked(PhoneInView::Ref& plugin, const M& m, const PhoneInView::Tell& tell) {
    const auto r = rt::call<PhoneAnswer>(plugin, m, 0, 2000);
    if (r.tag != rt::CallTag::Reply) return std::nullopt;
    if (r.reply.has_state) tell(r.reply.state);
    return QVariantMap{{"done", r.reply.reason == system_ivx_plugin::PLUGIN_OK}, {"reason", word(r.reply.reason)}};
}

// One of the five that name a call of the session.
template <class M> std::optional<QVariantMap> on_call(PhoneInView::Ref& plugin, const ivx::ViewCall& call, const PhoneInView::Tell& tell) {
    M m{};
    m.session = u32(call.arguments, "session");
    m.call = u32(call.arguments, "call");
    m.request = uint32_t(call.id);
    return asked(plugin, m, tell);
}

QVariantMap refused(const char* why) { return {{"done", false}, {"reason", "invalid"}, {"why", why}}; }

}  // namespace

std::optional<PhoneState> PhoneInView::read(Ref& plugin) {
    const auto r = rt::call<PhoneState>(plugin, PhoneNow{}, 0, 1000);
    if (r.tag != rt::CallTag::Reply) return std::nullopt;
    return r.reply;
}

QVariantMap PhoneInView::map(const State& s) {
    QVariantList devices;
    QString phone;   // the selected phone's label, when it is connected
    for (pb_size_t i = 0; i < s.devices_count; ++i) {
        const auto& d = s.devices[i];
        devices.append(QVariantMap{{"device", text(d.device)}, {"label", text(d.label)}, {"connected", d.connected}, {"selected", d.selected}});
        if (d.selected && d.connected) phone = text(d.label);
    }
    QVariantList calls;
    bool standing = false;   // Core's `active`: something goes on (a plugin change waits for it, IVX-IMP-003 section 6)
    for (pb_size_t i = 0; i < s.active_count; ++i) {
        const auto& c = s.active[i];
        standing = standing || c.state != PHONE_ENDED;
        calls.append(QVariantMap{{"call", c.call}, {"direction", c.direction == PHONE_IN ? "in" : "out"}, {"state", word(c.state)},
                                 {"ended", word(c.ended)}, {"number", text(c.number)}, {"name", text(c.name)}, {"since_s", c.since_s},
                                 {"sound", word(c.sound)}, {"phone_muted", c.phone_muted}});
    }
    QVariantMap m{{"active", standing}, {"adapter", s.adapter}, {"devices", devices}, {"phone", phone}, {"session", s.session},
                  {"calls", word(s.calls)}, {"contacts", word(s.contacts)}, {"history", word(s.history)},
                  {"carrier", text(s.carrier)}, {"muted", s.muted}, {"pairing", word(s.pairing)},
                  {"code", text(s.code)}, {"parked", s.parked}, {"list", calls},
                  // since_s is as it was when told: the view counts on from here
                  {"told_ms", QDateTime::currentMSecsSinceEpoch()}};
    m["holds"] = standing;   // a call's page is not covered by one that comes by itself (ivx-hmi ivi-core/README.md): Android Auto's
    if (s.signal >= 0) m["signal"] = s.signal;
    if (s.battery >= 0) m["battery"] = s.battery;
    return m;
}

std::optional<QVariantMap> PhoneInView::act(Ref& plugin, const ivx::ViewCall& call, const Tell& tell) {
    const auto& a = call.arguments;
    const QString& op = call.operation;
    if (op == "answer") return on_call<PhoneAnswerAsk>(plugin, call, tell);
    if (op == "decline") return on_call<PhoneDeclineAsk>(plugin, call, tell);
    if (op == "hang_up") return on_call<PhoneHangUpAsk>(plugin, call, tell);
    if (op == "hold") return on_call<PhoneHoldAsk>(plugin, call, tell);
    if (op == "swap") return on_call<PhoneSwapAsk>(plugin, call, tell);
    if (op == "dial") {
        PhoneDial m{};
        m.session = u32(a, "session");
        m.request = uint32_t(call.id);
        if (!put(m.number, a.value("number")) || !put(m.contact, a.value("contact"))) return refused("too long");
        return asked(plugin, m, tell);
    }
    if (op == "tones") {
        PhoneTones m{};
        m.session = u32(a, "session");
        m.call = u32(a, "call");
        if (!put(m.digits, a.value("digits"))) return refused("too long");
        return asked(plugin, m, tell);
    }
    if (op == "mute") {
        PhoneMute m{};
        m.on = a.value("on").toBool();
        return asked(plugin, m, tell);
    }
    if (op == "sound_to") {
        PhoneSoundTo m{};
        m.session = u32(a, "session");
        m.sound = a.value("to").toString() == "handset" ? PHONE_SOUND_HANDSET : PHONE_SOUND_CAR;
        return asked(plugin, m, tell);
    }
    if (op == "pairing_open") {
        PhonePairingOpen m{};
        m.seconds = u32(a, "seconds");
        return asked(plugin, m, tell);
    }
    if (op == "pairing_confirm") {
        PhonePairingConfirm m{};
        if (!put(m.device, a.value("device"))) return refused("too long");
        m.yes = a.value("yes").toBool();
        return asked(plugin, m, tell);
    }
    if (op == "select" || op == "forget") {
        if (op == "select") {
            PhoneSelectAsk m{};
            if (!put(m.device, a.value("device"))) return refused("too long");
            return asked(plugin, m, tell);
        }
        PhoneForgetAsk m{};
        if (!put(m.device, a.value("device"))) return refused("too long");
        return asked(plugin, m, tell);
    }
    if (op == "contacts") {   // a page: rows of this answer only, kept by nobody
        PhoneContactsAsk m{};
        m.session = u32(a, "session");
        m.from = u32(a, "from");
        m.count = std::min(u32(a, "count"), 10u);
        if (!put(m.query, a.value("query"))) return refused("too long");
        const auto r = rt::call<PhoneContacts>(plugin, m, 0, 2000);
        if (r.tag != rt::CallTag::Reply) return std::nullopt;
        QVariantList rows;
        for (pb_size_t i = 0; i < r.reply.rows_count; ++i) {
            const auto& c = r.reply.rows[i];
            QVariantList numbers;
            for (pb_size_t j = 0; j < c.numbers_count; ++j)
                numbers.append(QVariantMap{{"label", text(c.numbers[j].label)}, {"number", text(c.numbers[j].number)}});
            rows.append(QVariantMap{{"contact", text(c.contact)}, {"name", text(c.name)}, {"numbers", numbers}});
        }
        return QVariantMap{{"done", r.reply.reason == system_ivx_plugin::PLUGIN_OK}, {"reason", word(r.reply.reason)},
                           {"total", r.reply.total}, {"rows", rows}};
    }
    if (op == "recents") {
        PhoneRecentsAsk m{};
        m.session = u32(a, "session");
        m.from = u32(a, "from");
        m.count = std::min(u32(a, "count"), 10u);
        const auto r = rt::call<PhoneRecents>(plugin, m, 0, 2000);
        if (r.tag != rt::CallTag::Reply) return std::nullopt;
        QVariantList rows;
        for (pb_size_t i = 0; i < r.reply.rows_count; ++i) {
            const auto& c = r.reply.rows[i];
            rows.append(QVariantMap{{"direction", c.direction == PHONE_IN ? "in" : "out"}, {"missed", c.missed},
                                    {"number", text(c.number)}, {"name", text(c.name)}, {"ago_s", c.ago_s}});
        }
        return QVariantMap{{"done", r.reply.reason == system_ivx_plugin::PLUGIN_OK}, {"reason", word(r.reply.reason)},
                           {"total", r.reply.total}, {"rows", rows}};
    }
    return QVariantMap{{"done", false}, {"reason", "invalid"}, {"why", "no such operation"}};
}

void PhoneView::init(PhoneViewState& s) { s.view.init(*this); }
void PhoneView::handle_cast(const PhoneState& m, PhoneViewState& s) { s.view.event(m); }
void PhoneView::handle_info(const char* info, PhoneViewState& s) { s.view.info(*this, info); }

}  // namespace system_phone
