// The Call role's turn (CallTurn.hh). Apache-2.0.
#include "impl/CallTurn.hh"

#include <algorithm>

namespace phone {

// Unanswered: again after growing pauses, a second to a minute; a change, or the service come back, begins anew. One that
// does not know the operation never answers, and each asking holds this thread until it is given up.
void CallTurn::say(Clock::time_point now) {
    if (!want_ || (told_ && *told_ == *want_) || now < next_tell_) return;
    if (port_.tell(want_->phase, want_->link, ++revision_)) {
        told_ = want_;
        return;
    }
    told_.reset();
    next_tell_ = now + tell_pause_;
    tell_pause_ = std::min(2 * tell_pause_, LongestPause);
}

void CallTurn::calls(bool in_progress, Clock::time_point now) {
    wanted_ = in_progress;
    if (!wanted_) {   // the calls have ended: the turn is given back at once
        if (state_ != State::None && lease_) port_.release(lease_);
        forget();
        mute_wanted_ = owed_ = false;   // the next call never begins muted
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
        muted_ = a.muted;
        renewed_ = now;
        if (state_ == State::Granted) granted();
        return;
    }
    if (owed_ && state_ == State::Granted) granted();   // not said yet: no answer the last time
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
    const bool was = state_ == State::Granted;
    state_ = state;
    if (state_ == State::Granted && !was) granted();
}

// Taken again (the service restarted, the turn revoked or run out): the driver's mute is said at once. The service keeps
// a mute over its own restart until told, so an unmuted driver says so too when the service's word is muted.
void CallTurn::granted() {
    owed_ = mute_wanted_ || muted_;
    if (!owed_) return;
    const Muted m = port_.mute(mute_wanted_);
    if (m.outcome != Routed::NoAnswer) muted_ = m.muted;
    owed_ = m.outcome == Routed::NoAnswer;
}

CallTurn::Routed CallTurn::mute(bool on) {
    if (state_ != State::Granted) return Routed::Refused;   // as Route: only while granted
    const Muted m = port_.mute(on);
    if (m.outcome == Routed::NoAnswer) return m.outcome;
    muted_ = m.muted;
    if (m.outcome == Routed::Ok) {
        mute_wanted_ = on;
        owed_ = false;
    }
    return m.outcome;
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
