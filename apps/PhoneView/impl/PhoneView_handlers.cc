#include "lib/PhoneView.hh"

#include "SettingsView.h"
#include "settings.hh"

namespace system_phone {

namespace rt = ::theia::runtime;

std::optional<PhoneState> PhoneInView::read(Ref& plugin) {
    const auto r = rt::call<PhoneState>(plugin, PhoneNow{}, 0, 1000);
    if (r.tag != rt::CallTag::Reply) return std::nullopt;
    return r.reply;
}

QVariantMap PhoneInView::map(const State& s) { return {{"count", s.count}}; }

std::optional<QVariantMap> PhoneInView::act(Ref& plugin, const ivx::ViewCall& call, const Tell& tell) {
    if (ivx::isSettings(call))
        return ivx::settings<PhoneSettingsGet, PhoneSettingsSet, PhoneSettingsNow, PhoneSettingsAnswer>(plugin, call);
    PhoneAdd m{};
    m.more = call.arguments["more"].toUInt();
    const auto r = rt::call<PhoneAnswer>(plugin, m, 0, 1000);
    if (r.tag != rt::CallTag::Reply) return std::nullopt;
    tell(r.reply.state);
    return QVariantMap{{"done", true}};
}

void PhoneView::init(PhoneViewState& s) { s.view.init(*this); }
void PhoneView::handle_cast(const PhoneState& m, PhoneViewState& s) { s.view.event(m); }
void PhoneView::handle_info(const char* info, PhoneViewState& s) { s.view.info(*this, info); }

}  // namespace system_phone
