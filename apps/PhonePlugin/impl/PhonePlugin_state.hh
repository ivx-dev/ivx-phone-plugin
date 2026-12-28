// The presenter's node state. Apache-2.0.
#pragma once

#include "Attach.h"
#include "CarWatch.h"
#include "impl/CallTurn.hh"
#include "impl/Phone.hh"

#include <cstdint>
#include <memory>
#include <string>

namespace system_phone {

struct PhonePluginState {
    std::string start;
    uint64_t revision = 1;
    std::unique_ptr<phone::Phone> phone;
    // Whether the car is parked, of Theia's State Management: the one judge (ivx-hmi vehicle/state). Gone before the phone.
    std::unique_ptr<ivx::CarWatch> watch;
    std::unique_ptr<ivx::plugin::Attach> attach, nina;
    // The Call role's turn at the audio service, and its port (the node port's calls, in the handlers): the port before the
    // turn, so that it outlives it
    std::unique_ptr<phone::CallTurn::Port> audio;
    std::unique_ptr<phone::CallTurn> turn;
    bool ticking = false;   // the turn's tick is set
};

}  // namespace system_phone
