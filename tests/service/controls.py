#!/usr/bin/env python3
"""The presenter's controls: each case of phone_test, with the behaviour it checks broken in the presenter, must fail.

    tests/service/controls.py [CASE...]          (BAZEL=<bazel> to name the binary; scripts/bazel by default)

Each control changes one place of apps/PhonePlugin/impl in the working tree, runs the one case under Bazel, and puts the
file back as it was, whatever happens. It refuses to start when that directory has changes of its own: commit them first.
Not for CI: it rebuilds the presenter once per control (some minutes in all).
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
]


def run_case(case):
    return subprocess.run([BAZEL, "test", "--repository_disable_download", *os.environ.get("PHONE_BAZEL_FLAGS", "").split(), "//tests/service:phone_test",
                           f"--test_env=PHONE_CASE={case}", "--test_output=errors", "--noshow_progress"],
                          cwd=TOP, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def main():
    only = set(sys.argv[1:])
    dirty = subprocess.run(["git", "status", "--porcelain", "--", str(IMPL)], cwd=TOP, capture_output=True, text=True).stdout
    if dirty.strip():
        sys.exit("controls: apps/PhonePlugin/impl has changes of its own; commit them first")
    wrong = 0
    for case, name, old, new, what in CONTROLS:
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
