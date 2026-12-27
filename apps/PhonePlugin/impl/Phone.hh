// The phone: what the presenter knows of BlueZ, oFono and obexd, and the deeds it asks of them. Apache-2.0.
//
// Its logic is ported from TrailCurrentGodwit hmi/src/ofono.cpp, bluez.cpp and phonebook.cpp
// (https://github.com/trailcurrentoss/TrailCurrentGodwit, commit c63285a4e21ef073a00bd27c37c37ab3ef57e051), under the MIT
// licence (also in NOTICE):
//
//   Copyright (c) 2026 TrailCurrent Open Source
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
//   documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
//   rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
//   persons to whom the Software is furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
//   Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
//   WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
//   COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
//   OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
// What is Godwit's, kept: the modem chosen (hands-free, online, with calls), the call list and its states, the bus retried until it is up,
// a service coming and going; the pairing agent (DisplayYesNo, a request refused outside pairing, a newer request
// replacing an older, Cancel, services refused to an unpaired phone), Trusted once paired, the phone paged for hands-free
// only and left alone once it refused; PBAP's steps (session, select, pull, the transfer watched, a stalled one given up
// after two minutes), the contacts read again every ten minutes and when the phone connects.
//
// What is ours (IVX-IMP-003 v0.2 and revisor's rulings): Decline apart from HangUp; DIALLING from our asking and a dial
// settled by asking the phone (GetCalls), never by dialling again; pairing opened only while parked; the vCards in a
// directory in memory, unlinked as soon as read, and none read where the directory is not in memory; contacts a page at a
// time; Forget drops what memory held of the phone; the call's sound is the audio service's, never a card connected here.
#pragma once

#include "impl/Bus.hh"
#include "impl/Vcard.hh"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace phone {

// The model's enums, by value (system.phone).
enum class Fn : int { Unset = 0, Ready = 1, NotOffered = 2, Refused = 3, Failed = 4 };
enum class CallState : int { Unset = 0, Incoming = 1, Waiting = 2, Dialling = 3, Alerting = 4, Active = 5, Held = 6, Ended = 7 };
enum class Ended : int { Unset = 0, Local = 1, Remote = 2, Network = 3, Link = 4, Unconfirmed = 5, Refused = 6 };
enum class Pairing : int { Unset = 0, Closed = 1, Open = 2, Confirm = 3, Done = 4, Failed = 5 };

struct Call {
    uint32_t id = 0;
    std::string path;             // oFono's; empty while our Dial is unanswered
    bool out = false;
    CallState state = CallState::Unset;
    Ended ended = Ended::Unset;
    std::string number, name;
    std::chrono::steady_clock::time_point active_at{};
    bool was_active = false;
    bool ours_to_end = false;     // we asked Hangup of it: its end is LOCAL whatever oFono says
    std::string reason;           // oFono's DisconnectReason, when it came
};

struct Device {
    std::string id, path, address, label;
    bool paired = false, connected = false, trusted = false;
    std::vector<std::string> uuids;
};

struct Contact { std::string id, name; std::vector<vcard::Number> numbers; };

struct View {
    bool adapter = false;
    std::vector<Device> devices;
    std::string selected;          // a device id
    uint32_t session = 0;
    Fn calls = Fn::Unset, contacts = Fn::Unset, history = Fn::Unset;
    int signal = -1, battery = -1;
    std::string op;
    std::vector<Call> active;
    bool phone_muted = false;
    Pairing pairing = Pairing::Closed;
    std::string code;
    bool parked = false;
};

enum class Said { Ok, Refused, Invalid, NoSuch };
struct Result { Said said = Said::Ok; std::string why; };

struct ContactPage { Said said = Said::Ok; uint32_t total = 0; std::vector<Contact> rows; };
struct RecentRow { bool out = false, missed = false; std::string number, name; uint32_t ago_s = 0; };
struct RecentPage { Said said = Said::Ok; uint32_t total = 0; std::vector<RecentRow> rows; };

struct Config {
    std::string bus = "system";
    uint32_t contacts_again_s = 600;
    std::string vcards;             // the directory obexd writes into: in memory (RuntimeDirectory), or none is read
    int dial_wait_ms = 30000;       // Godwit's 30 s for Dial's answer; then the phone is asked
    std::string aa_handoff;         // the Android Auto plugin's hand-over socket (IVX_AA_BT_HANDOFF); none: no profile
};

class Phone {
public:
    Phone(Config config, std::function<void()> changed);
    ~Phone();
    void start();

    // From the node's thread. Each is asked of the bus thread and answered within a few seconds.
    View now();
    Result dial(uint32_t session, const std::string& number, const std::string& contact);
    Result answer(uint32_t session, uint32_t call);
    Result decline(uint32_t session, uint32_t call);
    Result hang_up(uint32_t session, uint32_t call);
    Result hold(uint32_t session, uint32_t call);
    Result swap(uint32_t session, uint32_t call);
    Result tones(uint32_t session, uint32_t call, const std::string& digits);
    // The call's microphone: oFono's CallVolume.Muted, set on the phone; done when the phone says so (its PropertyChanged)
    Result mute(bool on);
    ContactPage contacts(uint32_t session, const std::string& query, uint32_t from, uint32_t count);
    RecentPage recents(uint32_t session, uint32_t from, uint32_t count);
    Result pairing_open(uint32_t seconds);
    Result pairing_confirm(const std::string& device, bool yes);
    Result select(const std::string& device);
    Result forget(const std::string& device);
    Result car(bool parked, uint32_t lasts_ms);

    // The pairing agent's methods (org.bluez.Agent1), called by sd-bus on the bus thread.
    int agent(sd_bus_message* m, const char* member);
    int profile(sd_bus_message* m, const char* member);   // Android Auto's Profile1

private:
    struct Impl;
    std::unique_ptr<Impl> d;
    std::optional<Result> dial_now(uint32_t session, const std::string& number, const std::string& contact,
                                   std::function<void(Result)> answer);
};

}  // namespace phone
