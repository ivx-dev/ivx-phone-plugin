#!/usr/bin/env python3
"""The picture test's controls: one fault in the phone's view at a time; ivx-hmi's phone_pictures must fail.

    IVX_HMI=<ivx-hmi, as tests/view/run leaves it> tests/view/controls.py [WORDS OF A FAULT...]
    PART=2/4 IVX_HMI=... tests/view/controls.py     the second of four parts, as GitHub runs them beside each other
"""
import os, pathlib, subprocess, sys
P = pathlib.Path(__file__).resolve().parents[2]
H = os.environ["IVX_HMI"]   # an ivx-hmi tree with ivx-hmi.patch applied
BZ = os.environ.get("BAZEL", H + "/scripts/bazel")
C = [
    ("qml/Simple.qml", 'objectName: "phone.answer"; text: qsTr("Answer"); enabled: talk.available; onPressed: talk.ask("answer"',
     'objectName: "phone.answer"; text: qsTr("Answer"); enabled: talk.available; onPressed: talk.ask("decline"', "Answer declines"),
    ("qml/Simple.qml", 'objectName: "phone.end"; text: qsTr("End"); enabled: talk.available; onPressed: talk.ask("hang_up"',
     'objectName: "phone.end"; text: qsTr("End"); enabled: talk.available; onPressed: talk.ask("hold"', "End holds"),
    ("qml/Talk.qml", "return Math.max(0, c.since_s + Math.floor((now - (state.told_ms ?? now)) / 1000))", "return c.since_s",
     "the time stands still"),
    ("qml/Talk.qml", 'function who(c) { return c ? (c.name || c.number', 'function who(c) { return c ? (c.number',
     "the caller's name is not shown"),
    ("apps/PhoneView/impl/PhoneView_handlers.cc", '{"name", text(c.name)}, {"since_s", c.since_s}', '{"name", ""}, {"since_s", c.since_s}',
     "the view node drops the name"),
    ("qml/Simple.qml", '        visible: !simple.phones && talk.idle && simple.recent.length > 0\n', '        visible: false\n', "the recent calls are not shown"),
    ("qml/Full.qml", "        // Controls do not wrap: the second row of a call's buttons\n        Controls {\n            visible: full.talk.ringing === null && full.talk.current !== null\n",
     "        // Controls do not wrap: the second row of a call's buttons\n        Controls {\n            visible: full.talk.ringing === null && full.talk.current !== null && !full.phones\n",
     "the phones' page hides the call"),
    ("qml/Full.qml", '            visible: full.phones && full.talk.pairing !== "open"', '            visible: full.talk.pairing !== "open"',
     "a phone is paired on the calls' page too"),
    ("qml/Simple.qml", '        visible: simple.phones && talk.pairing !== "open"', '        visible: talk.pairing !== "open"',
     "a phone is paired on the calls' page too, in a third"),
    ("qml/Full.qml", 'full.device !== null && full.talk.pending === null && full.talk.ringing === null && full.talk.current === null\n            Button',
     'full.device !== null && full.talk.ringing === null && full.talk.current === null\n            Button', "Forget stands over Pair and No"),
    ("qml/Simple.qml", 'simple.device !== null && talk.pending === null && talk.ringing === null && talk.current === null\n        Button',
     'simple.device !== null && talk.ringing === null && talk.current === null\n        Button', "Forget beside a phone that asks, in a third"),
    ("qml/Full.qml", '        Text { visible: full.talk.pending !== null; text: qsTr("The same six digits are on the phone.") }\n',
     '        Text { visible: full.talk.pending !== null; text: qsTr("The same six digits are on the phone.") }\n        Heading { text: " " }\n        Heading { text: " " }\n        Heading { text: " " }\n',
     "Pair and No under the edge"),
    ("qml/Talk.qml", " ?? all.find(d => d.selected) ?? null", " ?? null", "the phone in use cannot be forgotten"),
    ("qml/Simple.qml", '        visible: !simple.phones && talk.idle && simple.recent.length > 0\n', '        visible: talk.idle && simple.recent.length > 0\n',
     "the recent calls beside the phones"),
]
wrong = 0
part, parts = map(int, os.environ.get("PART", "1/1").split("/"))
C = C[part - 1::parts]
if sys.argv[1:]:
    C = [c for c in C if any(word in c[3] for word in sys.argv[1:])]
for name, old, new, what in C:
    f = P / name
    text = f.read_text()
    if text.count(old) != 1:
        print("WRONG", what, "(text not once)"); wrong += 1; continue
    try:
        f.write_text(text.replace(old, new))
        r = subprocess.run([BZ, "test", "--repository_disable_download", "//tests/node-plugin:phone_pictures", "--test_output=errors", "--noshow_progress"],
                           cwd=H, capture_output=True, text=True)
    finally:
        f.write_text(text)
    out = r.stdout + r.stderr
    failed = "FAILED" in out and "Failed at" in out
    print(("fails, as it must: " if failed else "DOES NOT BUILD: " if "FAILED TO BUILD" in out else "PASSES: ") + what)
    wrong += not failed
print("controls: all hold" if not wrong else f"controls: {wrong} wrong")
sys.exit(1 if wrong else 0)
