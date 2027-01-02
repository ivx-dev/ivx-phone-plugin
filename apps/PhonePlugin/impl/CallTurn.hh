// What the phone's link is in, told to the audio service at each change (Phase: a ring or a call ends an assistant's
// hearing, CON-T07), also at the start, and again when the service has come back; an unanswered word is said again.
// The Call role's turn at the audio service (ivx-audiod's node port, IVX-IMP-003 step 6, revisor's ruling): asked while a
// call is in progress (dialling, ringing at the other side, active or held), renewed while it lasts, given back when the
// calls have ended; where the call is heard (Route: in the car or in the phone) and the call's mute on the car's side (Mute:
// oFono's hands-free driver has none), asked only while the turn is granted. The mute ends with the turn there; the
// driver's wish is kept here and asked again at once whenever the turn is taken again during the call.
// The rules alone, with the service behind a port: no Theia here, so the tests drive it with a clock of their own.
// Apache-2.0.
#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace phone {

enum class Sound : int { Unset = 0, Car = 1, Handset = 2, None = 3 };   // as the model's PhoneSound; None: no phone's card

class CallTurn {
public:
    using Clock = std::chrono::steady_clock;
    enum class State { None, Waiting, Granted };   // Waiting: pending, delayed or suspended
    enum class Routed { Ok, NoCard, Refused, Failed, NoAnswer };
    enum class Phase { Quiet, Ringing, Active };   // Active: dialling too
    struct Asked {
        bool reached = false;    // false: no answer, nothing was done there
        uint64_t lease = 0;
        State state = State::None;   // None with reached: denied
        bool muted = false;          // the service's word, in every answer
    };
    struct Muted {
        Routed outcome = Routed::NoAnswer;   // Ok, Refused, Failed or NoAnswer
        bool muted = false;                  // the service's word, when it answered
    };
    struct Port {
        virtual ~Port() = default;
        virtual Asked request() = 0;                // the Call role, GAIN: a call is renewed while it lasts
        virtual bool renew(uint64_t lease) = 0;     // false: the service knows the lease no longer
        virtual void release(uint64_t lease) = 0;
        virtual Routed route(Sound to) = 0;
        virtual Muted mute(bool on) = 0;
        // The phase of the link `link`; `revision` grows with each word. false: no answer
        virtual bool tell(Phase phase, uint64_t link, uint64_t revision) = 0;
    };
    static constexpr std::chrono::seconds Renew{10};   // a lease lives 30 s there
    static constexpr std::chrono::seconds Again{5};    // a denied or unanswered ask is asked again

    explicit CallTurn(Port& port) : port_(port) {}

    // At each change of the phone's calls, and at each tick while busy(): what the link is in
    void phase(Phase phase, uint64_t link, Clock::time_point now) {
        const Word word{phase, link};
        if (!want_ || !(*want_ == word)) tell_at_once();
        want_ = word;
        say(now);
    }
    // At each change of the phone's calls, and at each tick while busy(): whether a call is in progress
    void calls(bool in_progress, Clock::time_point now);
    void tick(Clock::time_point now) {
        say(now);
        calls(wanted_, now);
    }
    // The service's word on a lease; another lease's is old
    void decided(uint64_t lease, State state);
    // The service went away: it knows no lease of ours and no phase, the next tick asks again
    void gone() {
        forget();
        told_.reset();
        tell_at_once();
    }
    // Where the call is heard: Car or Handset, only while the turn is granted
    Routed sound(Sound to);
    // The call's mute on the car's side, only while the turn is granted; muted() is the service's word alone
    Routed mute(bool on);

    Sound sound() const { return sound_; }
    bool muted() const { return muted_; }
    State state() const { return state_; }
    // its tick is needed
    bool busy() const { return wanted_ || state_ != State::None || (want_ && !(told_ && *told_ == *want_)); }

private:
    struct Word {
        Phase phase;
        uint64_t link;
        bool operator==(const Word& o) const { return phase == o.phase && link == o.link; }
    };
    static constexpr std::chrono::seconds FirstPause{1}, LongestPause{60};
    void tell_at_once() {
        next_tell_ = {};
        tell_pause_ = FirstPause;
    }
    void say(Clock::time_point now);
    void forget() {   // the turn is over there, and its mute with it; the driver's wish stays while a call lasts
        state_ = State::None;
        lease_ = 0;
        sound_ = Sound::Unset;
        muted_ = false;
        next_ask_ = {};
    }
    void granted();   // the turn has just been granted: the driver's mute said again

    Port& port_;
    std::optional<Word> want_, told_;   // the link's phase, and what the service has answered to
    uint64_t revision_ = 0;
    Clock::time_point next_tell_{};
    std::chrono::seconds tell_pause_ = FirstPause;
    bool wanted_ = false;
    State state_ = State::None;
    uint64_t lease_ = 0;
    Clock::time_point renewed_{}, next_ask_{};
    Sound sound_ = Sound::Unset;
    bool mute_wanted_ = false;   // the driver's last Mute that the service took, while the calls last
    bool muted_ = false;         // the service's word
    bool owed_ = false;          // the driver's mute is still to be said to the service (asked at each tick)
};

}  // namespace phone
