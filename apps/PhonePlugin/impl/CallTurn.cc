// The Call role's turn (CallTurn.hh). Apache-2.0.
#include "impl/CallTurn.hh"

namespace phone {

void CallTurn::calls(bool in_progress, Clock::time_point now) {
    wanted_ = in_progress;
    if (!wanted_) {   // the calls have ended: the turn is given back at once
        if (state_ != State::None && lease_) port_.release(lease_);
        forget();
        return;
    }
    if (state_ == State::None) {
        if (now < next_ask_) return;
        const Asked a = port_.request();
        if (!a.reached || a.state == State::None) {   // no answer, or denied: asked again in a while
            next_ask_ = now + Again;
            return;
        }
        lease_ = a.lease;
        state_ = a.state;
        renewed_ = now;
        return;
    }
    if (now - renewed_ < Renew) return;
    renewed_ = now;
    if (port_.renew(lease_)) return;
    forget();             // the service lost it: asked again at once, the call goes on
    calls(true, now);
}

void CallTurn::decided(uint64_t lease, State state) {
    if (lease == 0 || lease != lease_) return;
    if (state == State::None) {   // revoked or released there: while a call lasts, the next tick asks again
        forget();
        return;
    }
    state_ = state;
}

CallTurn::Routed CallTurn::sound(Sound to) {
    if (to != Sound::Car && to != Sound::Handset) return Routed::Refused;
    if (state_ != State::Granted) return Routed::Refused;
    const Routed r = port_.route(to);
    if (r == Routed::Ok) sound_ = to;
    else if (r == Routed::NoCard) sound_ = Sound::None;
    return r;
}

}  // namespace phone
