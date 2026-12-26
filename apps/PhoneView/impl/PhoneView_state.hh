#pragma once
#include "lib/PhoneView_netgraph.hh"
#include "system/phone/phone.pb.h"

#include "View.h"

namespace system_phone {

struct PhoneInView {
    using Ref = netgraph::PhonePluginRef;
    using State = system_phone_PhoneState;
    using Tell = std::function<void(const State&)>;

    static std::optional<State> read(Ref& plugin);
    static QVariantMap map(const State& s);
    static std::optional<QVariantMap> act(Ref& plugin, const ivx::ViewCall& call, const Tell& tell);
};

struct PhoneViewState {
    ivx::View<PhoneInView> view;
};

}  // namespace system_phone
