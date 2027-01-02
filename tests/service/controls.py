#!/usr/bin/env python3
"""The presenter's controls: each case of phone_test, with the behaviour it checks broken in the presenter, must fail.

    tests/service/controls.py [CASE...]          (BAZEL=<bazel> to name the binary; scripts/bazel by default)
    PART=2/4 tests/service/controls.py           the second of four parts, as GitHub runs them beside each other

Each control changes one place of apps/PhonePlugin/impl in the working tree, runs the one case under Bazel, and puts the
file back as it was, whatever happens. It refuses to start when that directory has changes of its own: commit them first.
It rebuilds the presenter once per control.
"""
import os
import pathlib
import subprocess
import sys

TOP = pathlib.Path(__file__).resolve().parent.parent.parent
IMPL = TOP / "apps/PhonePlugin/impl"
BAZEL = os.environ.get("BAZEL") or str(TOP / "scripts/bazel")

# (case, file, the text as it is, the text broken, what is broken)
CONTROLS = [
    ("android_auto_profile", "Phone.cc", "        if (!d || d->path != path) {", "        if (!d) {",
     "any paired phone's connection is handed over"),
    ("android_auto_profile", "Phone.cc", "return !cfg.aa_handoff.empty() && stat(cfg.aa_handoff.c_str(), &st) == 0 && S_ISSOCK(st.st_mode);",
     "return !cfg.aa_handoff.empty();", "the profile is registered without the Android Auto plugin"),
    ("android_auto_profile", "Phone.cc", "        } else if (!want && profile_registered) {", "        } else if (false && profile_registered) {",
     "the profile is never unregistered"),
    ("android_auto_profile", "Phone.cc", '"RequireAuthentication", "b", 1);', '"RequireAuthentication", "b", 0);',
     "a phone that is not bonded may connect"),
    ("android_auto_profile", "Phone.cc", "            iovec iov{const_cast<char*>(path.data()), path.size()};",
     "            iovec iov{const_cast<char*>(\"/\"), 1};", "the hand-over names no phone"),
    ("android_auto_profile", "Phone.cc", "        profile_timer = bus->after(1000, [this] { profile_tick(); });", "",
     "the Android Auto plugin's coming is never seen"),
    ("parked_from_state_management", "PhonePlugin_handlers.cc",
     "    if (s.watch && s.watch->heard()) return answered(phone::Result{phone::Said::Refused, \"the car's state is State Management's\"}, s);\n", "",
     "the stand-in's Car is taken while State Management answers"),
    ("parked_from_state_management", "PhonePlugin_handlers.cc",
     "p->car(heard && now == ivx::CarState::Parked, 0)", "p->car(heard && now != ivx::CarState::Driving, 0)",
     "a car that nobody says is driving counts as parked"),
    ("parked_from_state_management", "PhonePlugin_handlers.cc",
     "    s.watch = std::make_unique<ivx::CarWatch>(", "    if (false) s.watch = std::make_unique<ivx::CarWatch>(",
     "State Management is not asked"),
    ("bus_does_not_answer", "Bus.cc", "sd_bus_match_signal_async(bus_, &s, sender.empty() ? nullptr : sender.c_str(), nullptr, iface.c_str(), member.c_str(),\n                                  signalled, installed, held)",
     "(void)installed, sd_bus_match_signal(bus_, &s, sender.empty() ? nullptr : sender.c_str(), nullptr, iface.c_str(), member.c_str(),\n                                  signalled, held)",
     "the signal matches are waited for on the thread that serves the node"),
    ("bus_not_up_yet", "Bus.cc",
     "if (!connect_once()) retry = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);",
     "if (!connect_once()) retry = std::chrono::steady_clock::now() + std::chrono::hours(1);",
     "the bus is not tried again until it is up"),
    ("daemons_come_late", "Phone.cc", "int tries = 20", "int tries = 1",
     "a settling daemon's first calls are not tried again"),
    ("ring_then_answer", "Phone.cc",
     'if (c->state == CallState::Incoming) return x.ask(c->path, "org.ofono.VoiceCall", "Answer", done);',
     'if (c->state == CallState::Incoming) return done(Result{});',
     "Answer says yes and asks nothing of the phone"),
    ("decline_is_not_hang_up", "Phone.cc",
     'c->ours_to_end = true;\n        x.ask(c->path, "org.ofono.VoiceCall", "Hangup", done);\n    }, kAsk).value_or(late());\n}\n\nResult Phone::hang_up',
     'c->ours_to_end = true;\n        x.ask(x.modem, "org.ofono.VoiceCallManager", "HangupAll", done);\n    }, kAsk).value_or(late());\n}\n\nResult Phone::hang_up',
     "Decline ends every call (Godwit's HangupAll)"),
    ("decline_is_not_hang_up", "Phone.cc",
     'if (ringing(c->state)) return done(x.refused("a ringing call is declined, not hung up"));', "",
     "HangUp declines a ring"),
    ("dial_once", "Phone.cc", 'return x.refused("a call is being dialled already");', "(void)0;",
     "a second Dial is sent while one stands"),
    ("dial_refused", "Phone.cc", "x.end(c, Ended::Refused);", "x.end(c, Ended::Network);",
     "a refused dial is told as the network's end"),
    ("dial_refused", "Phone.cc", 'answer(x.refused("the phone refused the dial"));', "answer(Result{});",
     "a refused dial is answered OK"),
    ("dial_unconfirmed", "Phone.cc", "x.end(it->second, Ended::Unconfirmed);", "x.end(it->second, Ended::Network);",
     "an unanswered Dial is not settled as unconfirmed"),
    ("dial_answer_lost", "Phone.cc", "if (Call* d = pending_dial(); d &&", "if (Call* d = nullptr; d &&",
     "the phone's call for our Dial is taken as a second call"),
    ("modem_gone_during_a_call", "Phone.cc",
     "for (auto& [id, c] : calls) if (standing(c.state)) end(c, Ended::Link);", "",
     "a call stays standing when its link has gone"),
    ("network_ends_the_call", "Phone.cc", ': c.reason == "network" ? Ended::Network', ': c.reason == "network" ? Ended::Remote',
     "the network's end is told as the other side's"),
    ("signal_carrier_battery", "Phone.cc", "+ 10) / 20);", "+ 10) / 10);", "the signal is scaled wrongly"),
    ("contacts_in_memory", "Phone.cc", "gone_file();   // unlinked at once: what is read lives in memory only", "transfer_file.clear();",
     "a vCard is left in the directory once read"),
    ("contacts_never_on_disk", "Phone.cc", "in_memory = !cfg.vcards.empty() &&", "in_memory = true || !cfg.vcards.empty() &&",
     "contacts are read where the directory is not in memory"),
    ("page_refused", "Phone.cc", "return Fn::Refused;", "return Fn::Failed;", "a refusal is told as a failure"),
    ("forget_drops_memory", "Phone.cc", "if (x.book_of == address) x.forget_book();", "",
     "Forget keeps what memory held of the phone"),
    ("pairing_only_parked", "Phone.cc", "if (!x.parked) return x.refused", "if (false) return x.refused",
     "pairing opens while driving"),
    ("pairing_cancelled", "Phone.cc", "if (open) set_pairing(Pairing::Failed);", "",
     "the phone's Cancel is not followed"),
    ("pairing_closes_when_driving", "Phone.cc", "if (!parked && (x.pairing == Pairing::Open", "if (false && (x.pairing == Pairing::Open",
     "pairing stays open when the car drives off"),
    ("sound_never_connects_a_card", "Phone.cc",
     'if (c->state == CallState::Incoming) return x.ask(c->path, "org.ofono.VoiceCall", "Answer", done);',
     'if (c->state == CallState::Incoming) { x.bus->call(kOfono, "/card_1", "org.ofono.HandsfreeAudioCard", "Connect", {}, {}); return x.ask(c->path, "org.ofono.VoiceCall", "Answer", done); }',
     "the presenter connects a card itself"),
    ("old_session_refused", "Phone.cc",
     'if (session != x.session) return x.refused("that was an earlier link of the phone");\n        if (number.empty()',
     'if (number.empty()', "an earlier link's Dial is sent"),
    # Step 6: the Call role's turn, its route, the phone's mute (revisor). turn.<case>: call_turn_test, the rules alone.
    ('call_takes_the_call_role', 'PhonePlugin_handlers.cc',
     '        if (c.state == phone::CallState::Dialling || c.state == phone::CallState::Alerting', '        if (c.state == phone::CallState::Incoming || c.state == phone::CallState::Dialling || c.state == phone::CallState::Alerting',
     'a ring alone takes the Call role'),
    ('call_takes_the_call_role', 'CallTurn.cc',
     '        if (state_ != State::None && lease_) port_.release(lease_);\n', '',
     'the Call role is never given back'),
    ('dialling_takes_the_call_role', 'PhonePlugin_handlers.cc',
     'c.state == phone::CallState::Dialling || c.state == phone::CallState::Alerting || ', '',
     "dialling and the far side's ring take no turn"),
    ('sound_to_by_the_audio_service', 'PhonePlugin_handlers.cc',
     'm.route = to == phone::Sound::Car ? system_ivxaudio_CallRoute_CallRoute_ROUTE_CAR : system_ivxaudio_CallRoute_CallRoute_ROUTE_HANDSET;', 'm.route = system_ivxaudio_CallRoute_CallRoute_ROUTE_CAR;',
     'every route asked is the car'),
    ('sound_to_by_the_audio_service', 'CallTurn.cc',
     '    else if (r == Routed::NoCard) sound_ = Sound::None;\n', '',
     "no phone's card is not said"),
    ('audio_service_restarted', 'PhonePlugin_handlers.cc',
     '        static_cast<AudioPort&>(*s.audio).gone();\n', '',
     'the connection to an audio service that went away is kept'),
    ('turn.asked_while_a_call_is_in_progress', 'CallTurn.cc',
     '    if (state_ == State::None) {\n        if (now < next_ask_) return;', '    if (true) {\n        if (now < next_ask_) return;',
     "asked again at each change of the phone's state"),
    ('turn.renewed_while_it_lasts', 'CallTurn.cc',
     '    if (now - renewed_ < Renew) return;', '    if (now - renewed_ < Renew / 2) return;',
     'renewed twice as often'),
    ('turn.given_back_when_the_calls_end', 'CallTurn.cc',
     '        if (state_ != State::None && lease_) port_.release(lease_);\n', '',
     'never given back'),
    ('turn.denied_asked_again_in_a_while', 'CallTurn.cc',
     '            next_ask_ = now + Again;', '            next_ask_ = now;',
     'a denied turn asked at every tick'),
    ('turn.lost_lease_asked_again', 'CallTurn.cc',
     '    forget();             // the service lost it: asked again at once, the call goes on\n    calls(true, now);', '    forget();             // the service lost it: asked again at once, the call goes on',
     'a lost lease is not asked again at once'),
    ('turn.old_decision_ignored', 'CallTurn.cc',
     '    if (lease == 0 || lease != lease_) return;', '    if (lease == 0) return;',
     "another lease's decision is taken"),
    ('turn.route_only_while_granted', 'CallTurn.cc',
     '    if (state_ != State::Granted) return Routed::Refused;\n', '',
     'Route asked while the turn is not granted'),
    # Step 6, Mute at ivx-audiod (revisor, 27 December)
    ('mute_on_the_car_side', 'PhonePlugin_handlers.cc',
     '    const auto r = s.turn->mute(m.on);', '    const auto r = s.turn->mute(true);',
     'Mute only ever mutes'),
    ('mute_on_the_car_side', 'CallTurn.hh',
     '        muted_ = false;\n        next_ask_ = {};', '        next_ask_ = {};',
     'the mute still shown when the turn is over'),
    ('mute_said_again_after_a_restart', 'CallTurn.cc',
     '    owed_ = mute_wanted_ || muted_;', '    owed_ = false;',
     "the driver's mute never said again"),
    ('turn.mute_only_while_granted', 'CallTurn.cc',
     '    if (state_ != State::Granted) return Routed::Refused;   // as Route: only while granted\n', '',
     'Mute asked while the turn is not granted'),
    ('turn.mute_only_while_granted', 'CallTurn.cc',
     '    muted_ = m.muted;\n    if (m.outcome == Routed::Ok) {', '    muted_ = on;\n    if (m.outcome == Routed::Ok) {',
     "muted taken from the ask, not the service's word"),
    ('turn.mute_said_again_when_taken_again', 'CallTurn.cc',
     '    if (state_ == State::Granted && !was) granted();', '    (void)was;',
     'a turn granted by a decision says no mute'),
    ('turn.unmuted_said_after_a_restart', 'CallTurn.cc',
     '    owed_ = mute_wanted_ || muted_;', '    owed_ = mute_wanted_;',
     'an unmuted driver keeps silent while the service still mutes'),
    ('turn.mute_owed_until_answered', 'CallTurn.cc',
     '    if (owed_ && state_ == State::Granted) granted();   // not said yet: no answer the last time\n', '',
     'an unanswered mute is not asked again'),
    ('turn.next_call_not_muted', 'CallTurn.cc',
     '        mute_wanted_ = owed_ = false;   // the next call never begins muted', '        owed_ = false;',
     "the driver's mute carried into the next call"),
    # Nina's part (nina/)
    ('nina_now', 'PhonePlugin_handlers.cc', 'out = PHONE_LINE_RINGS;', 'out = PHONE_LINE_FREE;', 'a ring is told as a free line'),
    ('nina_find', 'Phone.cc', 'if (!with_numbers) for (auto& n : out.rows.back().numbers) n.number.clear();', '(void)with_numbers;',
     'numbers are given unasked'),
    ('nina_calls_one_match', 'Phone.cc',
     'for (const auto& [id, c] : x.calls) if (standing(c.state)) return answer(not_dialled(Said::Refused, Why::CallStands));\n        if (name.empty())',
     'if (name.empty())', 'she dials beside a call'),
    ('nina_never_dials_a_doubt', 'Phone.cc',
     'if (!chosen || !x.offer.covers(meant, now)) {', 'if (whole.empty()) whole.push_back(hits.front());\n            if (false) {',
     'the first of several matches is dialled'),
    ('nina_never_dials_a_doubt', 'Phone.cc',
     'if (whole.empty()) return answer(not_dialled(given(Said::Refused, Why::Weak, hits, false)));',
     'if (whole.empty()) whole = hits;', 'a part of a name is dialled'),
    ('nina_two_of_one_name', 'Phone.cc', 'if (fits != 1)', 'if (fits == 0)', 'one of two contacts of one name is dialled'),
    ('nina_chosen_only_of_the_offered', 'Phone.cc', 'if (!chosen || !x.offer.covers(meant, now)) {', 'if (!chosen || whole.empty()) {',
     '`chosen` is believed on her word alone'),
    ('nina_chosen_only_of_the_offered', 'Phone.cc', 'for (const auto& c : several.rows) offered.push_back(c.name);',
     'for (const auto* c : hits) offered.push_back(shown(*c));', 'names that were not shown count as offered'),
    ('nina_chosen_only_of_the_offered', 'Phone.cc', '        return given(Said::Ok, Why::Unset, hits, with_numbers);',
     '        for (const auto* c : hits) x.offer.made({shown(*c), shown(*hits.front())}, names::Offer::Clock::now());\n'
     '        return given(Said::Ok, Why::Unset, hits, with_numbers);', "phone_find's names count as offered"),
    ('nina_chosen_only_of_the_offered', 'Phone.cc',
     '    std::stable_partition(hits.begin(), hits.end(), [&](const Contact* c) { return whole_name(*c) == name; });\n', '',
     'the contact of that whole name is cut off by the five'),
    ('nina_chosen_only_of_the_offered', 'Phone.cc', '        x.offer.forget();                // a question is answered by one call, whoever made it\n', '',
     'one question gives two calls'),
    ('nina_offer_ends_with_the_book', 'Phone.cc', 'if (!std::equal(contacts.begin(), contacts.end(), read.begin(), read.end(), same)) offer.forget();',
     '(void)same;', 'names offered of the contacts before are still believed'),
    ('nina_offer_ends_with_the_book', 'Phone.cc', 'if (!std::equal(contacts.begin(), contacts.end(), read.begin(), read.end(), same)) offer.forget();',
     '(void)same; offer.forget();', 'every reading of the contacts forgets the offer'),
    ('nina_offer_ends_with_the_book', 'Phone.cc', '        last_out.reset();\n        offer.forget();\n', '        last_out.reset();\n',
     'names offered on an earlier link are still believed'),
    ('nina_names_without_marks', 'Phone.cc', 'return names::fold(shown(c)); }', 'return lower(words(shown(c))); }',
     "the phone's names are compared with their marks"),
    ('nina_names_without_marks', 'Phone.cc', '[this, name = names::fold(name), with_numbers]', '[this, name = lower(words(name)), with_numbers]',
     'the name said is compared with its marks'),
    ('nina_names_without_marks', 'Phone.cc', '            if (!chosen || !x.offer.covers(meant, now)) {',
     '            for (const auto* c : whole) if (names::spelled(shown(*c)) == spelled) return dial_for_nina(c->numbers[0].number, c->name, "", answer);\n'
     '            if (!chosen || !x.offer.covers(meant, now)) {', 'of two that differ in marks the one written as said is dialled unasked'),
    ('nina_names_without_marks', 'Phone.cc', 'if (!written.empty()) whole = std::move(written);', '',
     'of two that differ in marks none can be called'),
    ('contacts_without_marks', 'Phone.cc', 'bool hit = name.empty() || names::fold(c.name).find(name) != std::string::npos;',
     'bool hit = query.empty() || lower_contains(c.name, query);', "the view's search compares names with their marks"),
    # How names are compared, and how long an offer stands (names.<case>: names_test, the rules alone)
    ('names.found_without_marks_and_case', 'Names.cc', '    return spelled(without_marks(spelled(name)));', '    return spelled(name);', 'the marks count'),
    ('names.found_without_marks_and_case', 'Names.cc', 'if (l != std::end(kLetters) && l->letter == c) flat += l->apart;\n            else ', '',
     'only ASCII has a lower case'),
    ('names.marks_tell_apart', 'Names.cc', 'std::string spelled(const std::string& name) {\n',
     'std::string spelled(const std::string& given) {\n    const std::string name = without_marks(given);\n', 'the marks are lost where they are asked for'),
    ('names.broken_text', 'Names.cc', '        if ((byte(at + i) & 0xC0) != 0x80) return kBroken;\n', '',
     'what follows a character that was cut is taken as its rest'),
    ('names.broken_text', 'Names.cc', '            flat += "\\357\\277\\275";\n', '            ;\n', 'broken bytes are left out, and two names are one'),
    ('names.offer_lasts_two_minutes', 'Names.cc', '!names.empty() && now - at_ < Lasts &&', '!names.empty() && (now, true) &&', 'an offer never ends'),
    ('names.offer_lasts_two_minutes', 'Names.cc', '!names.empty() && now', 'now', 'no name at all counts as offered'),
    ('nina_no_phone_no_contacts', 'Phone.cc', '        if (x.fn_contacts != Fn::Ready) return answer(not_dialled(Said::Refused, Why::NoContacts));\n', '',
     'contacts that cannot be read are told as no such name'),
    ('nina_dial_fails', 'Phone.cc', 'case Ended::Unconfirmed: dialled = Dialled::Unconfirmed; break;', '',
     'an unconfirmed dial is told as ended by the other side'),
    ('nina_redial', 'Phone.cc', '        x.last_out = to;\n', '', "this link's last call is forgotten"),
    ('nina_redial_nothing_before', 'Phone.cc', 'if (r.kind == vcard::Kind::Out && (!last', 'if ((!last',
     'a missed call is dialled as the last one'),
    ('nina_writes_no_name', 'Phone.cc', '    if (auto now = dial_to(to, name, true, told)) told(*now);',
     '    std::fprintf(stderr, "phone: dialling %s\\n", name.c_str());\n    if (auto now = dial_to(to, name, true, told)) told(*now);',
     'the name is written to the log'),
    ('second_phone_takes_nothing_over', 'Phone.cc', 'it != modems.end() && usable(it->second)) found = modem;', 'false) found = modem;',
     'a second phone takes the link, and ends the call'),
    ('second_phone_takes_nothing_over', 'Phone.cc', 'if (other && standing(c.state)) return x.refused(', 'if (false && other) return x.refused(',
     'the phone is switched during a call'),
    ('forget_stops_reconnect', 'Phone.cc', 'return sd_bus_message_append(m, "o", path.c_str()); },\n                    [this, done]',
     'return sd_bus_message_append(m, "o", "/org/bluez/none"); },\n                    [this, done]', 'Forget leaves the bond'),
    ('the_audio_service_is_told_of_a_ring', 'PhonePlugin_handlers.cc', '    s.turn->phase(phase_of(v), v.session, now);', '',
     'the audio service is not told of a ring'),
    ('the_audio_service_is_told_of_a_ring', 'PhonePlugin_handlers.cc', '        if (c.state == phone::CallState::Incoming || c.state == phone::CallState::Waiting) return CallTurn::Phase::Ringing;\n',
     '', 'a ring is no phase'),
    ('turn.phase_said_at_each_change', 'CallTurn.cc', '(told_ && *told_ == *want_) || ', '', 'the phase is said again and again'),
    ('turn.phase_said_until_answered', 'CallTurn.cc', '++revision_)) {', '++revision_) || true) {', 'an unanswered word counts as said'),
    ('turn.phase_said_until_answered', 'CallTurn.cc', 'std::min(2 * tell_pause_, LongestPause)', 'FirstPause', 'an audio service that never answers is asked every second'),
    ('turn.phase_said_again_after_the_service', 'CallTurn.hh', '        forget();\n        told_.reset();', '        forget();',
     'a service that came back is not told'),
    ('a_lost_phone_is_paged_again', 'Phone.cc', 'if (was_connected && !d.connected) { page(path); pump(); }', '(void)was_connected;',
     'a lost phone is not paged'),
    ('a_lost_phone_is_paged_again', 'Phone.cc', 'if (connecting.count(path) || in_use_but(path))', 'if (connecting.count(path))',
     'paged while another phone is in use'),
    ('paging.growing_pauses_for_ten_minutes', 'Paging.hh', 's.pause = std::min(2 * s.pause, Longest * unit_);', '', 'the pauses do not grow'),
    ('paging.growing_pauses_for_ten_minutes', 'Paging.hh', 'if (s.at > s.end) series_.erase(it);', '', 'the series never ends'),
    ('paging.a_page_out_is_not_due_again', 'Paging.hh', '                s.out = true;\n', '', 'a phone being paged is due again'),
    ('paging.begun_anew_and_stopped', 'Paging.hh', 'void stop(const std::string& id) { series_.erase(id); }', 'void stop(const std::string&) {}',
     'a series is never stopped'),
    ('a_short_break_keeps_the_book', 'Phone.cc', 'if (!kept_back()) sync();', 'kept_back(); sync();', 'a short break reads all anew'),
    ('a_short_break_keeps_the_book', 'Phone.cc', 'kept_timer = 0; forget_book(); tell(); });', 'kept_timer = 0; tell(); });',
     "a lost link's contacts stay"),
    ('calls_without_contacts', 'Phone.cc', 'if (x.modem.empty()) return x.refused("no phone is connected for calls");',
     'if (x.modem.empty() || x.fn_contacts != Fn::Ready) return x.refused("no phone is connected for calls");',
     'no dial without the contacts'),
    ('contacts_revoked', 'Phone.cc', '            contacts.clear();\n            offer.forget();\n        } else {', '        } else {',
     'the names of a book taken back are still used'),
    ('old_transfer_brings_nothing_back', 'Phone.cc', '        transfer.clear();\n        gone_file();\n        steps.clear();',
     '        steps.clear();', 'an abandoned transfer is still listened to'),
]


def run_case(case):
    rules = {"turn": "call_turn_test", "names": "names_test", "paging": "paging_test"}
    of, _, rest = case.partition(".")
    target, case = (f"//tests/service:{rules[of]}", rest) if of in rules else ("//tests/service:phone_test", case)
    return subprocess.run([BAZEL, "test", "--repository_disable_download", *os.environ.get("PHONE_BAZEL_FLAGS", "").split(), target,
                           f"--test_env=PHONE_CASE={case}", "--test_output=errors", "--noshow_progress"],
                          cwd=TOP, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def main():
    only = set(sys.argv[1:])
    dirty = subprocess.run(["git", "status", "--porcelain", "--", str(IMPL)], cwd=TOP, capture_output=True, text=True).stdout
    if dirty.strip():
        sys.exit("controls: apps/PhonePlugin/impl has changes of its own; commit them first")
    wrong = 0
    part, parts = map(int, os.environ.get("PART", "1/1").split("/"))
    for case, name, old, new, what in CONTROLS[part - 1::parts]:
        if only and case not in only:
            continue
        f = IMPL / name
        text = f.read_text()
        if text.count(old) != 1:
            print(f"WRONG {case}: the text of the control is not once in {name}")
            wrong += 1
            continue
        try:
            f.write_text(text.replace(old, new))
            r = run_case(case)
        finally:
            f.write_text(text)
        failed = "FAILED" in r.stdout and "Failed at" in r.stdout
        unbuilt = "FAILED TO BUILD" in r.stdout
        print(("fails, as it must: " if failed else "DOES NOT BUILD: " if unbuilt else "PASSES: ") + f"{case} with {what}")
        if not failed:
            wrong += 1
            print(r.stdout[-2000:])
    print("controls: all hold" if not wrong else f"controls: {wrong} wrong")
    sys.exit(1 if wrong else 0)


if __name__ == "__main__":
    main()
