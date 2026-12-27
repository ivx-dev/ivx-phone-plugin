// The Call role's turn alone (apps/PhonePlugin/impl/CallTurn), with a port and a clock of the test's: call_turn_test [CASE]
// (or PHONE_CASE=name). Revisor's step 6: the Call lease is taken while a call is in progress, renewed while it lasts and
// given back when the calls have ended; Route only while the turn is granted. Apache-2.0.
#include "impl/CallTurn.hh"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "Failed at %d: %s\n", __LINE__, #c); std::exit(1); } } while (false)

using phone::CallTurn;
using phone::Sound;
using State = CallTurn::State;
using Routed = CallTurn::Routed;

namespace {

const auto T0 = CallTurn::Clock::time_point{} + std::chrono::hours(1);
auto at(int ms) { return T0 + std::chrono::milliseconds(ms); }

struct Port : CallTurn::Port {
    CallTurn::Asked answer{true, 7, State::Waiting};   // as the service answers a request: pending, then a decision
    bool knows = true;                                 // renew: the service still knows the lease
    Routed routed = Routed::Ok;
    std::vector<std::string> said;                     // what was asked of it, in order
    uint64_t next = 7;
    CallTurn::Asked request() override {
        said.push_back("request");
        auto a = answer;
        if (a.reached && a.state != State::None) a.lease = next++;
        return a;
    }
    bool renew(uint64_t lease) override { said.push_back("renew " + std::to_string(lease)); return knows; }
    void release(uint64_t lease) override { said.push_back("release " + std::to_string(lease)); }
    Routed route(Sound to) override { said.push_back(to == Sound::Car ? "route car" : "route handset"); return routed; }
    int count(const std::string& what) const {
        int n = 0;
        for (const auto& s : said) n += s == what;
        return n;
    }
};

// A call in progress asks for the Call role once; no call asks nothing
void asked_while_a_call_is_in_progress() {
    Port p;
    CallTurn t(p);
    t.calls(false, at(0));
    t.tick(at(20000));
    CHECK(p.said.empty() && !t.busy());
    t.calls(true, at(30000));
    CHECK(p.said == std::vector<std::string>{"request"} && t.state() == State::Waiting && t.busy());
    t.calls(true, at(30100));   // the phone's state again, the same call
    t.tick(at(31000));
    CHECK(p.count("request") == 1);
    t.decided(7, State::Granted);
    CHECK(t.state() == State::Granted);
}

// Renewed every 10 s while the call lasts (a lease lives 30 s there), never sooner
void renewed_while_it_lasts() {
    Port p;
    CallTurn t(p);
    t.calls(true, at(0));
    t.decided(7, State::Granted);
    for (int ms = 1000; ms < 10000; ms += 1000) t.tick(at(ms));
    CHECK(p.count("renew 7") == 0);
    t.tick(at(10000));
    CHECK(p.count("renew 7") == 1);
    for (int ms = 11000; ms <= 45000; ms += 1000) t.tick(at(ms));
    CHECK(p.count("renew 7") == 4 && p.count("request") == 1);
}

// The calls ended: given back at once, and nothing more is asked; the next call asks again
void given_back_when_the_calls_end() {
    Port p;
    CallTurn t(p);
    t.calls(true, at(0));
    t.decided(7, State::Granted);
    CHECK(t.sound(Sound::Car) == Routed::Ok && t.sound() == Sound::Car);
    t.calls(false, at(4000));
    CHECK(p.said.back() == "release 7" && t.state() == State::None && !t.busy() && t.sound() == Sound::Unset);
    t.tick(at(20000));
    CHECK(p.count("renew 7") == 0 && p.count("request") == 1);
    t.calls(true, at(21000));
    CHECK(p.count("request") == 2 && p.said.back() == "request");
}

// Denied, or no answer: asked again after 5 s, not at every tick
void denied_asked_again_in_a_while() {
    Port p;
    p.answer = {true, 0, State::None};
    CallTurn t(p);
    t.calls(true, at(0));
    for (int ms = 1000; ms < 5000; ms += 1000) t.tick(at(ms));
    CHECK(p.count("request") == 1 && t.state() == State::None && t.busy());
    t.tick(at(5000));
    CHECK(p.count("request") == 2);
    p.answer = {false, 0, State::None};   // the service does not answer
    t.tick(at(9000));
    CHECK(p.count("request") == 2);
    t.tick(at(10000));
    CHECK(p.count("request") == 3);
    p.answer = {true, 0, State::Waiting};
    t.tick(at(15000));
    CHECK(p.count("request") == 4 && t.state() == State::Waiting);
}

// The service lost the lease (a renew it does not know), or revoked it, or went away: asked again, the call goes on
void lost_lease_asked_again() {
    Port p;
    CallTurn t(p);
    t.calls(true, at(0));
    t.decided(7, State::Granted);
    p.knows = false;
    t.tick(at(10000));
    CHECK(p.count("renew 7") == 1 && p.count("request") == 2 && t.state() == State::Waiting);   // lease 8 now
    p.knows = true;
    t.decided(8, State::None);   // revoked there
    CHECK(t.state() == State::None);
    t.tick(at(11000));
    CHECK(p.count("request") == 3);
    t.decided(9, State::Granted);
    t.gone();                    // the service went away
    CHECK(t.state() == State::None && t.busy());
    t.tick(at(12000));
    CHECK(p.count("request") == 4);
}

// A decision of another lease is old
void old_decision_ignored() {
    Port p;
    CallTurn t(p);
    t.calls(true, at(0));
    t.decided(6, State::Granted);
    CHECK(t.state() == State::Waiting);
    t.decided(7, State::Granted);
    t.decided(6, State::None);
    CHECK(t.state() == State::Granted);
    t.decided(0, State::None);
    CHECK(t.state() == State::Granted);
}

// Route only while the turn is granted; no phone's card: none; the route asked last is the one said
void route_only_while_granted() {
    Port p;
    CallTurn t(p);
    CHECK(t.sound(Sound::Car) == Routed::Refused && p.said.empty());   // no call
    t.calls(true, at(0));
    CHECK(t.sound(Sound::Car) == Routed::Refused && p.count("route car") == 0);   // pending
    t.decided(7, State::Granted);
    CHECK(t.sound(Sound::Unset) == Routed::Refused && t.sound(Sound::None) == Routed::Refused && p.count("route car") == 0);
    CHECK(t.sound(Sound::Handset) == Routed::Ok && t.sound() == Sound::Handset);
    p.routed = Routed::NoCard;
    CHECK(t.sound(Sound::Car) == Routed::NoCard && t.sound() == Sound::None);
    p.routed = Routed::Failed;
    CHECK(t.sound(Sound::Car) == Routed::Failed && t.sound() == Sound::None);   // what came last stays said
    p.routed = Routed::Ok;
    CHECK(t.sound(Sound::Car) == Routed::Ok && t.sound() == Sound::Car);
    t.decided(7, State::Waiting);   // suspended
    CHECK(t.sound(Sound::Handset) == Routed::Refused && p.count("route handset") == 1);
}

}  // namespace

int main(int argc, char** argv) {
    const std::map<std::string, void (*)()> cases = {
        {"asked_while_a_call_is_in_progress", asked_while_a_call_is_in_progress},
        {"renewed_while_it_lasts", renewed_while_it_lasts},
        {"given_back_when_the_calls_end", given_back_when_the_calls_end},
        {"denied_asked_again_in_a_while", denied_asked_again_in_a_while},
        {"lost_lease_asked_again", lost_lease_asked_again},
        {"old_decision_ignored", old_decision_ignored},
        {"route_only_while_granted", route_only_while_granted},
    };
    const char* env = std::getenv("PHONE_CASE");
    const std::string only = argc > 1 ? argv[1] : env ? env : "";
    int ran = 0;
    for (const auto& [name, f] : cases) {
        if (!only.empty() && only != name) continue;
        f();
        std::printf("PASS %s\n", name.c_str());
        ++ran;
    }
    if (ran == 0) {
        std::fprintf(stderr, "no case %s\n", only.c_str());
        return 2;
    }
    return 0;
}
