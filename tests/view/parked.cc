// parked yes|no: tells the presenter whether the car stands, as the stand-in of the car does (PhoneCar): no State Management runs
// where the pictures are taken. Pairing opens only while it stands.
#include "NodeRef.hh"
#include "TipcMux.hh"
#include "lib/PhonePlugin.hh"
#include "lib/ivx_plugin_codecs.hh"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

namespace rt = ::theia::runtime;
using namespace system_phone;
struct Phone { static constexpr const char* kNodeName = "phone_plugin"; };

int main(int argc, char** argv) {
    rt::TipcMux mux;   // the answer comes in through it
    rt::set_process_mux(&mux);
    mux.start();
    rt::RemoteRef<Phone, 0xD0495301u, 28u> presenter;
    for (int i = 0; i < 100 && !presenter.connect(100); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    PhoneCar car{};
    car.parked = argc > 1 && std::string(argv[1]) == "yes";
    const auto r = rt::call<PhoneAnswer>(presenter, car, 0, 8000);
    if (r.tag == rt::CallTag::Reply && r.reply.reason == system_ivx_plugin::PLUGIN_OK) std::_Exit(0);
    std::fprintf(stderr, "parked: answer %d, reason %d\n", int(r.tag), int(r.reply.reason));
    std::_Exit(1);
}
