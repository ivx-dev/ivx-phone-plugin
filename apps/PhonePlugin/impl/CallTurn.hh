// The Call role's turn at the audio service (ivx-audiod's node port, IVX-IMP-003 step 6, revisor's ruling): asked while a
// call is in progress (dialling, ringing at the other side, active or held), renewed while it lasts, given back when the
// calls have ended; and where the call is heard (Route: in the car or in the phone), asked only while the turn is granted.
// The rules alone, with the service behind a port: no Theia here, so the tests drive it with a clock of their own.
// Apache-2.0.
#pragma once

#include <chrono>
#include <cstdint>

namespace phone {

enum class Sound : int { Unset = 0, Car = 1, Handset = 2, None = 3 };   // as the model's PhoneSound; None: no phone's card

class CallTurn {
public:
    using Clock = std::chrono::steady_clock;
    enum class State { None, Waiting, Granted };   // Waiting: pending, delayed or suspended
    enum class Routed { Ok, NoCard, Refused, Failed, NoAnswer };
    struct Asked {
        bool reached = false;    // false: no answer, nothing was done there
        uint64_t lease = 0;
        State state = State::None;   // None with reached: denied
    };
    struct Port {
        virtual ~Port() = default;
        virtual Asked request() = 0;                // the Call role, GAIN: a call is renewed while it lasts
        virtual bool renew(uint64_t lease) = 0;     // false: the service knows the lease no longer
        virtual void release(uint64_t lease) = 0;
        virtual Routed route(Sound to) = 0;
    };
    static constexpr std::chrono::seconds Renew{10};   // a lease lives 30 s there
    static constexpr std::chrono::seconds Again{5};    // a denied or unanswered ask is asked again

    explicit CallTurn(Port& port) : port_(port) {}

    // At each change of the phone's calls, and at each tick while busy(): whether a call is in progress
    void calls(bool in_progress, Clock::time_point now);
    void tick(Clock::time_point now) { calls(wanted_, now); }
    // The service's word on a lease; another lease's is old
    void decided(uint64_t lease, State state);
    // The service went away: it knows no lease of ours, the next tick asks again
    void gone() { forget(); }
    // Where the call is heard: Car or Handset, only while the turn is granted
    Routed sound(Sound to);

    Sound sound() const { return sound_; }
    State state() const { return state_; }
    bool busy() const { return wanted_ || state_ != State::None; }   // its tick is needed

private:
    void forget() {
        state_ = State::None;
        lease_ = 0;
        sound_ = Sound::Unset;
        next_ask_ = {};
    }

    Port& port_;
    bool wanted_ = false;
    State state_ = State::None;
    uint64_t lease_ = 0;
    Clock::time_point renewed_{}, next_ask_{};
    Sound sound_ = Sound::Unset;
};

}  // namespace phone
