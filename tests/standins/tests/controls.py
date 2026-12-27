"""The controls of the stand-ins' tests: each test run with the behaviour it checks turned off (standin.py --break) must
FAIL. Exit 0 only when every test passes as it is and fails so broken.

    /usr/bin/python3 -I tests/controls.py
"""
import os
import pathlib
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
CONTROLS = {
    "Case.test_ring_then_answer": ["ring", "answer"],
    "Case.test_dial_once": ["dial"],
    "Case.test_decline_is_hangup_on_a_ringing_call": ["ring"],
    "Case.test_far_side_hangs_up": ["far_hangup"],
    "Case.test_modem_gone_during_a_call": ["modem_gone"],
    "Case.test_handset_mute_is_told": ["handset_mute"],
    "Case.test_muted_not_implemented": ["mute_driver"],
    "Case.test_network_drops_the_call": ["far_hangup"],
    "Case.test_dial_never_answered": ["unanswered"],
    "Case.test_signal_operator_battery": ["network"],
    "Case.test_sound_to_the_handset_and_back": ["sco", "handset"],
    "Case.test_connect_refused_without_a_call": ["no_call"],
    "Case.test_connect_only_from_the_audio_agent": ["agent_only"],
    "Case.test_audio_agent_register_rules": ["codecs"],
    "Case.test_wireplumber_routes_and_the_log_names_who_connected": ["agent_only", "handset"],
    "Case.test_contacts_pulled_where_asked": ["vcard_write"],
    "Case.test_page_refused": ["page_refused"],
    "Case.test_pairing_confirmed": ["agent_ask"],
    "Case.test_pairing_cancelled_by_the_phone": ["pairing_cancel"],
    "Case.test_adapter_properties_set_are_logged": ["set_log"],
    "Case.test_profile_connection_hands_a_socket": ["profile"],
    "BusNotUpYet.test_a_daemon_comes_after_the_bus": ["after"],
    "NotTheSystemBus.test_refuses_the_system_bus": ["guard"],
}


def run(test, broken=""):
    env = {"PATH": os.environ.get("PATH", "/usr/bin"), "STANDIN_BREAK": broken}
    return subprocess.run(["/usr/bin/python3", "-I", str(HERE / "test_standins.py"), test], env=env,
                          capture_output=True, text=True, timeout=120).returncode


def main():
    bad = 0
    for test, breaks in CONTROLS.items():
        whole = run(test)
        print(f"{'PASS' if whole == 0 else 'FAIL'} {test}")
        bad += whole != 0
        for b in breaks:
            r = run(test, b)
            print(f"  control --break={b}: {'fails, as it must' if r != 0 else 'PASSES: the test sees nothing'}")
            bad += r == 0
    print("controls:", "all hold" if not bad else f"{bad} wrong")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
