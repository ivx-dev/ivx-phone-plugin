// The presenter's node state. Apache-2.0.
#pragma once

#include "Attach.h"
#include "impl/Phone.hh"

#include <cstdint>
#include <memory>
#include <string>

namespace system_phone {

struct PhonePluginState {
    std::string start;
    uint64_t revision = 1;
    std::unique_ptr<phone::Phone> phone;
    std::unique_ptr<ivx::plugin::Attach> attach;
};

}  // namespace system_phone
