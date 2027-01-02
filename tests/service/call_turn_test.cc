// The Call role's turn alone (apps/PhonePlugin/impl/CallTurn), with a port and a clock of the test's: call_turn_test [CASE]
// (or PHONE_CASE=name). Revisor's step 6: the Call lease is taken while a call is in progress, renewed while it lasts and
// given back when the calls have ended; Route and Mute only while the turn is granted; the driver's mute said again when
// the turn is taken again (revisor, 27 December). Apache-2.0.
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
    Routed mutes = Routed::Ok;                         // how Mute is answered
    bool service_muted = false;                        // the service's word
    std::vector<std::string> said;                     // what was asked of it, in order
    uint64_t next = 7;
    CallTurn::Asked request() override {
        said.push_back("request");
        auto a = answer;
        a.muted = service_muted;
        if (a.reached && a.state != State::None) a.lease = next++;
        return a;
    }
    bool renew(uint64_t lease) override { said.push_back("renew " + std::to_string(lease)); return knows; }
    void release(uint64_t lease) override { said.push_back("release " + std::to_string(lease)); }
    Routed route(Sound to) override { said.push_back(to == Sound::Car ? "route car" : "route handset"); return routed; }
    CallTurn::Muted mute(bool on) override {
        said.push_back(on ? "mute on" : "mute off");
        if (mutes == Routed::Ok) service_muted = on;
        return {mutes, service_muted};
    }
    bool answers = true;                               // a phase word is answered
    uint64_t revision = 0;                             // of the last phase word
    bool tell(CallTurn::Phase p, uint64_t link, uint64_t rev) override {
        CHECK(rev > revision);
        revision = rev;
        said.push_back(std::string(p == CallTurn::Phase::Active ? "active " : p == CallTurn::Phase::Ringing ? "ringing " : "quiet ") +
                       std::to_string(link));
        return answers;
    }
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

// Mute only while the turn is granted; muted() is the service's word: a refused or failed Mute changes nothing here
void mute_only_while_granted() {
    Port p;
    CallTurn t(p);
    CHECK(t.mute(true) == Routed::Refused && p.said.empty() && !t.muted());   // no call
    t.calls(true, at(0));
    CHECK(t.mute(true) == Routed::Refused && p.count("mute on") == 0 && !t.muted());   // pending
    t.decided(7, State::Granted);
    CHECK(t.mute(true) == Routed::Ok && t.muted());
    p.mutes = Routed::Failed;
    CHECK(t.mute(false) == Routed::Failed && t.muted());   // still muted, as the service says
    p.mutes = Routed::NoAnswer;
    CHECK(t.mute(false) == Routed::NoAnswer && t.muted());
    p.mutes = Routed::Ok;
    CHECK(t.mute(false) == Routed::Ok && !t.muted());
    t.decided(7, State::Waiting);   // suspended
    CHECK(t.mute(true) == Routed::Refused && p.count("mute on") == 1);
}

// The turn taken again during a call (revoked, lost, the service restarted): the driver's mute said again at once
void mute_said_again_when_taken_again() {
    Port p;
    CallTurn t(p);
    t.calls(true, at(0));
    t.decided(7, State::Granted);
    CHECK(t.mute(true) == Routed::Ok && t.muted());
    t.decided(7, State::None);   // revoked: the service hears the call again
    p.service_muted = false;
    CHECK(!t.muted());
    t.tick(at(1000));
    t.decided(8, State::Granted);
    CHECK(p.count("mute on") == 2 && t.muted());
    t.gone();                    // the service went away; a new one answers the request at once
    p.service_muted = false;
    p.answer.state = State::Granted;
    t.tick(at(2000));
    CHECK(p.count("mute on") == 3 && t.muted());
    p.knows = false;             // a lease that ran out, found at a renew
    p.service_muted = false;
    t.tick(at(13000));
    CHECK(p.count("mute on") == 4 && t.muted());
}

// The service keeps a mute over its own restart until told: an unmuted driver says so when it is taken again
void unmuted_said_after_a_restart() {
    Port p;
    CallTurn t(p);
    t.calls(true, at(0));
    t.decided(7, State::Granted);
    CHECK(t.mute(true) == Routed::Ok);
    CHECK(t.mute(false) == Routed::Ok && !t.muted());
    t.gone();
    p.service_muted = true;      // the restarted service still mutes the call
    t.tick(at(1000));
    CHECK(t.muted());            // the service's word, until it is told
    t.decided(8, State::Granted);
    CHECK(p.said.back() == "mute off" && !t.muted());
    // Not muted anywhere: nothing said at a new grant
    t.gone();
    t.tick(at(2000));
    const size_t before = p.said.size();
    t.decided(9, State::Granted);
    CHECK(p.said.size() == before);
}

// No answer to the mute said again: asked at each tick until the service answers
void mute_owed_until_answered() {
    Port p;
    CallTurn t(p);
    t.calls(true, at(0));
    t.decided(7, State::Granted);
    CHECK(t.mute(true) == Routed::Ok);
    t.gone();
    p.service_muted = false;
    p.mutes = Routed::NoAnswer;
    t.tick(at(1000));
    t.decided(8, State::Granted);
    CHECK(p.count("mute on") == 2 && !t.muted());
    t.tick(at(2000));
    CHECK(p.count("mute on") == 3);
    p.mutes = Routed::Ok;
    t.tick(at(3000));
    CHECK(p.count("mute on") == 4 && t.muted());
    t.tick(at(4000));
    CHECK(p.count("mute on") == 4);
}

// The calls end: the mute is over with the turn, and the next call begins unmuted
void next_call_not_muted() {
    Port p;
    CallTurn t(p);
    t.calls(true, at(0));
    t.decided(7, State::Granted);
    CHECK(t.mute(true) == Routed::Ok && t.muted());
    t.calls(false, at(1000));
    p.service_muted = false;
    CHECK(!t.muted() && p.count("release 7") == 1);
    t.calls(true, at(2000));
    t.decided(8, State::Granted);
    CHECK(p.count("mute on") == 1 && p.count("mute off") == 0 && !t.muted());
}

// The phase: said at the start and at each change, once; a ring asks for no turn
void phase_said_at_each_change() {
    using P = CallTurn::Phase;
    Port p;
    CallTurn t(p);
    t.phase(P::Quiet, 0, at(0));
    t.phase(P::Quiet, 0, at(100));
    t.phase(P::Ringing, 3, at(200));
    t.phase(P::Ringing, 3, at(300));
    t.tick(at(20000));
    t.phase(P::Active, 3, at(21000));
    t.phase(P::Quiet, 3, at(22000));
    CHECK((p.said == std::vector<std::string>{"quiet 0", "ringing 3", "active 3", "quiet 3"}) && !t.busy());
}

// Unanswered: said again after growing pauses, and at once on a change
void phase_said_until_answered() {
    using P = CallTurn::Phase;
    Port p;
    CallTurn t(p);
    p.answers = false;
    for (int ms = 0; ms < 600000; ms += 250) ms ? t.tick(at(ms)) : t.phase(P::Quiet, 0, at(0));
    CHECK(t.busy());
    CHECK(p.count("quiet 0") == 15);   // at 0, 1, 3, 7, 15, 31, 63 s, then once a minute
    t.phase(P::Ringing, 1, at(600000));   // at once
    CHECK(p.count("ringing 1") == 1);
    t.tick(at(600500));
    CHECK(p.count("ringing 1") == 1);
    p.answers = true;
    t.tick(at(601000));
    CHECK(p.count("ringing 1") == 2 && !t.busy());
    t.tick(at(660000));
    CHECK(p.count("ringing 1") == 2);
}

// The service came back: it knows nothing, so the phase is said anew
void phase_said_again_after_the_service() {
    using P = CallTurn::Phase;
    Port p;
    CallTurn t(p);
    t.phase(P::Ringing, 1, at(0));
    t.gone();
    CHECK(t.busy());
    t.tick(at(100));
    CHECK(p.count("ringing 1") == 2 && !t.busy());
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
        {"mute_only_while_granted", mute_only_while_granted},
        {"mute_said_again_when_taken_again", mute_said_again_when_taken_again},
        {"unmuted_said_after_a_restart", unmuted_said_after_a_restart},
        {"mute_owed_until_answered", mute_owed_until_answered},
        {"next_call_not_muted", next_call_not_muted},
        {"phase_said_at_each_change", phase_said_at_each_change},
        {"phase_said_until_answered", phase_said_until_answered},
        {"phase_said_again_after_the_service", phase_said_again_after_the_service},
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
