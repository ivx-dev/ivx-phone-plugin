"""The stand-ins' own tests: each of Godwit's handled cases played on a private bus, seen from a client as the phone
presenter will see it (calls, signals, properties). STANDIN_BREAK=CASE runs the stand-ins with that behaviour off: the
controls (controls.py) run each test so and it must fail.

    /usr/bin/python3 -I tests/test_standins.py [-v] [Case.test_name]
"""
import json
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import time
import unittest

import gi
gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "standins"))
from privbus import PrivateBus  # noqa: E402

PY = "/usr/bin/python3"
MODEM = "/hfp/org/bluez/hci0/dev_00_00_5E_00_53_01"
DEVICE = "/org/bluez/hci0/dev_00_00_5E_00_53_01"
AGENT_XML = """<node><interface name="org.bluez.Agent1">
  <method name="Release"/><method name="RequestConfirmation"><arg type="o" direction="in"/><arg type="u" direction="in"/></method>
  <method name="Cancel"/></interface></node>"""
AUDIO_AGENT_XML = """<node><interface name="org.ofono.HandsfreeAudioAgent">
  <method name="NewConnection"><arg type="o" direction="in"/><arg type="h" direction="in"/><arg type="y" direction="in"/>
  </method><method name="Release"/></interface></node>"""
PROFILE_XML = """<node><interface name="org.bluez.Profile1">
  <method name="Release"/><method name="NewConnection"><arg type="o" direction="in"/><arg type="h" direction="in"/>
  <arg type="a{sv}" direction="in"/></method><method name="RequestDisconnection"><arg type="o" direction="in"/></method>
  <method name="Cancel"/></interface></node>"""


class Rig:
    """A private bus in a folder of its own, the stand-ins on it, and a client connection that collects signals."""

    def __init__(self, serve="bluez,ofono,obex", after=0.0, start_bus=True):
        self.dir = pathlib.Path(tempfile.mkdtemp(prefix="standin-"))
        self.bus = PrivateBus(self.dir)
        self.serve, self.after = serve, after
        self.proc = self.conn = None
        self.signals = []
        if start_bus:
            self.up()

    def up(self, wait_ready=True):
        self.bus.start()
        breaks = [b for b in os.environ.get("STANDIN_BREAK", "").split(",") if b]
        self.proc = subprocess.Popen([PY, "-I", str(ROOT / "standins/standin.py"), "--address", self.bus.address,
                                      "--serve", self.serve, "--after", str(self.after),
                                      *[f"--break={b}" for b in breaks]],
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                     env={"PATH": os.environ.get("PATH", "/usr/bin"),
                                          "STANDIN_OBEX_CACHE": str(self.dir / "obexd-cache")})
        flags = Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION
        self.conn = Gio.DBusConnection.new_for_address_sync(self.bus.address, flags, None, None)
        self.conn.signal_subscribe(None, None, None, None, None, Gio.DBusSignalFlags.NONE, self._signal, None)
        started = self.proc.stdout.readline()
        if not started.startswith("started"):
            raise RuntimeError("stand-in: " + started + self.proc.stderr.read())
        if wait_ready:
            line = self.proc.stdout.readline()
            if not line.startswith("ready"):
                raise RuntimeError("stand-in: " + line + self.proc.stderr.read())

    def _signal(self, conn, sender, path, iface, member, params, _):
        self.signals.append((path, iface, member, params.unpack()))

    def pump(self, until=lambda: False, timeout=3.0):
        ctx, end = GLib.MainContext.default(), time.monotonic() + timeout
        while time.monotonic() < end:
            while ctx.iteration(False):
                pass
            if until():
                return True
            time.sleep(0.01)
        return until()

    def call(self, dest, path, iface, member, sig=None, args=None, timeout=5000):
        params = GLib.Variant(f"({sig})", args) if sig else None
        res = None
        done = []

        def finished(conn, r):
            done.append(r)
        self.conn.call(dest, path, iface, member, params, None, Gio.DBusCallFlags.NONE, timeout, None, finished)
        self.pump(lambda: done, timeout / 1000 + 1)
        res = self.conn.call_finish(done[0])   # raises GLib.Error with the D-Bus error
        return res.unpack() if res else ()

    def do(self, dest, action, **what):
        out = json.loads(self.call(dest, "/org/ivx/test/Standin", "org.ivx.test.Standin", "Do", "s",
                                   (json.dumps({action: what}),))[0])
        if "error" in out:
            raise AssertionError(f"{dest} {action}: {out['error']}")
        return out

    def log(self, dest, member=None):
        entries = json.loads(self.call(dest, "/org/ivx/test/Standin", "org.ivx.test.Standin", "Log")[0])
        return [e for e in entries if member is None or e["member"] == member]

    def seen(self, member, path=None):
        return [s for s in self.signals if s[2] == member and (path is None or s[0] == path)]

    def close(self):
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(3)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        if self.proc:
            self.proc.stdout.close()
            self.proc.stderr.close()
        if self.conn and not self.conn.is_closed():
            self.conn.close_sync(None)
        self.conn = self.proc = None     # closed once: a second close does nothing
        self.bus.stop()


def dbus_error(e):
    return Gio.DBusError.get_remote_error(e) if Gio.DBusError.is_remote_error(e) else str(e)


class Case(unittest.TestCase):
    def setUp(self):
        self.r = Rig()
        self.addCleanup(self.r.close)

    def modem(self):
        self.r.do("org.ofono", "modem")
        self.assertTrue(self.r.pump(lambda: self.r.seen("ModemAdded")))

    def active_call(self):
        self.modem()
        path = self.r.call("org.ofono", MODEM, "org.ofono.VoiceCallManager", "Dial", "ss", ("+1-555-0111", ""))[0]
        self.r.do("org.ofono", "far_answer")
        self.assertTrue(self.r.pump(lambda: any(s[3] == ("State", "active") for s in self.r.seen("PropertyChanged", path))))
        return path

    # oFono ------------------------------------------------------------------------------------------------------
    def test_ring_then_answer(self):
        self.modem()
        self.r.do("org.ofono", "ring", number="+1-555-0101")
        self.assertTrue(self.r.pump(lambda: self.r.seen("CallAdded")), "a ring adds a call")
        path, props = self.r.seen("CallAdded")[0][3]
        self.assertEqual((props["State"], props["LineIdentification"]), ("incoming", "+1-555-0101"))
        self.r.call("org.ofono", path, "org.ofono.VoiceCall", "Answer")
        self.assertTrue(self.r.pump(lambda: any(s[3] == ("State", "active") for s in self.r.seen("PropertyChanged", path))),
                        "answered: active")
        self.assertTrue(self.r.call("org.ofono", path, "org.ofono.VoiceCall", "GetProperties")[0]["StartTime"])

    def test_dial_once(self):
        self.modem()
        path = self.r.call("org.ofono", MODEM, "org.ofono.VoiceCallManager", "Dial", "ss", ("+1-555-0111", ""))[0]
        self.assertTrue(self.r.pump(lambda: self.r.seen("CallAdded")), "a dial adds a call")
        self.assertEqual(self.r.seen("CallAdded")[0][3][1]["State"], "dialing")
        with self.assertRaises(GLib.Error) as e:   # a second dial while one is dialled: refused, as a phone does
            self.r.call("org.ofono", MODEM, "org.ofono.VoiceCallManager", "Dial", "ss", ("+1-555-0111", ""))
        self.assertEqual(dbus_error(e.exception), "org.ofono.Error.Failed")
        self.r.do("org.ofono", "far_alerting")
        self.r.do("org.ofono", "far_answer")
        states = lambda: [s[3][1] for s in self.r.seen("PropertyChanged", path) if s[3][0] == "State"]  # noqa: E731
        self.assertTrue(self.r.pump(lambda: states() == ["alerting", "active"]), states())
        self.assertEqual(len(self.r.log("org.ofono", "Dial")), 2, "the log counts each Dial asked")

    def test_decline_is_hangup_on_a_ringing_call(self):
        self.modem()
        path = self.r.do("org.ofono", "ring")["path"]
        self.r.call("org.ofono", path, "org.ofono.VoiceCall", "Hangup")
        self.assertTrue(self.r.pump(lambda: self.r.seen("CallRemoved")))
        self.assertEqual(self.r.seen("DisconnectReason", path)[0][3], ("local",))
        hung = self.r.log("org.ofono", "Hangup")
        self.assertEqual([h["path"] for h in hung], [path], "the log names the call it was asked of")

    def test_far_side_hangs_up(self):
        path = self.active_call()
        self.r.do("org.ofono", "far_hangup")
        self.assertTrue(self.r.pump(lambda: self.r.seen("CallRemoved", MODEM)), "the far side's hang-up removes the call")
        self.assertEqual(self.r.seen("DisconnectReason", path)[0][3], ("remote",))
        self.assertEqual(self.r.call("org.ofono", MODEM, "org.ofono.VoiceCallManager", "GetCalls")[0], [])

    def test_modem_gone_during_a_call(self):
        path = self.active_call()
        self.r.do("org.ofono", "modem_gone")
        self.assertTrue(self.r.pump(lambda: self.r.seen("ModemRemoved")), "the modem goes")
        self.assertEqual(self.r.seen("CallRemoved"), [], "no CallRemoved: the presenter must clear its calls itself")
        self.assertEqual(self.r.call("org.ofono", "/", "org.ofono.Manager", "GetModems")[0], [])
        with self.assertRaises(GLib.Error):
            self.r.call("org.ofono", path, "org.ofono.VoiceCall", "GetProperties")

    def test_handset_mute_is_told(self):
        self.modem()
        self.r.do("org.ofono", "handset_mute", on=True)
        self.assertTrue(self.r.pump(lambda: self.r.seen("PropertyChanged", MODEM)))
        self.assertEqual(self.r.seen("PropertyChanged", MODEM)[-1][1:], ("org.ofono.CallVolume", "PropertyChanged",
                                                                         ("Muted", True)))

    def test_muted_not_implemented(self):
        """oFono 2.19's hands-free driver has no mute: CallVolume answers Muted with NotImplemented, nothing changes"""
        self.active_call()
        with self.assertRaises(GLib.Error) as e:
            self.r.call("org.ofono", MODEM, "org.ofono.CallVolume", "SetProperty", "sv", ("Muted", GLib.Variant("b", True)))
        self.assertIn("org.ofono.Error.NotImplemented", dbus_error(e.exception))
        self.assertFalse(self.r.call("org.ofono", MODEM, "org.ofono.CallVolume", "GetProperties")[0]["Muted"])

    def test_network_drops_the_call(self):
        path = self.active_call()
        self.r.do("org.ofono", "far_hangup", reason="network")
        self.assertTrue(self.r.pump(lambda: self.r.seen("CallRemoved", MODEM)))
        self.assertEqual(self.r.seen("DisconnectReason", path)[0][3], ("network",))

    def test_dial_never_answered(self):
        self.modem()
        self.r.do("org.ofono", "dial_unanswered", dialled=True)
        with self.assertRaises(GLib.Error) as e:
            self.r.call("org.ofono", MODEM, "org.ofono.VoiceCallManager", "Dial", "ss", ("+1-555-0111", ""), timeout=800)
        self.assertIn("Timeout", dbus_error(e.exception) + str(e.exception), "no answer: the caller's own timeout")
        calls = self.r.call("org.ofono", MODEM, "org.ofono.VoiceCallManager", "GetCalls")[0]
        self.assertEqual([c[1]["State"] for c in calls], ["dialing"], "asked, the phone says it dialled")
        self.assertEqual(len(self.r.log("org.ofono", "Dial")), 1)

    def test_signal_operator_battery(self):
        self.modem()
        self.r.do("org.ofono", "network", strength=20, name="Other Net", battery=1)
        told = lambda: {(s[1], s[3][0]): s[3][1] for s in self.r.seen("PropertyChanged", MODEM)}  # noqa: E731
        self.assertTrue(self.r.pump(lambda: len(told()) == 3), told())
        self.assertEqual(told(), {("org.ofono.NetworkRegistration", "Strength"): 20,
                                  ("org.ofono.NetworkRegistration", "Name"): "Other Net",
                                  ("org.ofono.Handsfree", "BatteryChargeLevel"): 1})

    # hands-free audio: the test plays WirePlumber's agent ------------------------------------------------------
    def audio_agent(self, codecs=(1, 2)):
        self.links = []

        def method(conn, sender, path, iface, member, params, inv):
            if member == "NewConnection":
                card, index, codec = params.unpack()
                fds = inv.get_message().get_unix_fd_list().steal_fds()   # its own, as the agent owns it: get() is a copy
                fd = fds[index]
                for other in fds[:index] + fds[index + 1:]:
                    os.close(other)
                self.links.append((card, socket.socket(fileno=fd), codec))
            inv.return_value(None)
        info = Gio.DBusNodeInfo.new_for_xml(AUDIO_AGENT_XML).interfaces[0]
        self.r.conn.register_object("/ivx/audio/hfp", info, method, None, None)
        self.r.call("org.ofono", "/", "org.ofono.HandsfreeAudioManager", "Register", "oay",
                    ("/ivx/audio/hfp", bytes(codecs)))
        return self.r.call("org.ofono", "/", "org.ofono.HandsfreeAudioManager", "GetCards")[0][0][0]

    def sco(self):
        return self.r.do("org.ofono", "sco")["sco"]

    def test_sound_to_the_handset_and_back(self):
        self.active_call()
        card = self.audio_agent()
        self.r.call("org.ofono", card, "org.ofono.HandsfreeAudioCard", "Connect")      # CAR
        self.assertTrue(self.r.pump(lambda: self.links), "the agent gets the link")
        self.assertEqual((self.links[0][0], self.links[0][2]), (card, 2), "the card, and mSBC since the agent offers it")
        self.assertEqual(self.sco(), {card: True})
        self.links[0][1].close()                                                      # HANDSET: the agent lets go
        self.assertTrue(self.r.pump(lambda: self.sco() == {card: False}), "the link is down: the sound is the phone's")
        self.r.call("org.ofono", card, "org.ofono.HandsfreeAudioCard", "Connect")      # CAR again
        self.assertTrue(self.r.pump(lambda: len(self.links) == 2 and self.sco() == {card: True}), "and back")
        self.r.do("org.ofono", "sound_to_handset")                                     # the person, on the phone
        self.links[1][1].settimeout(2)
        self.assertEqual(self.links[1][1].recv(10), b"", "the agent's end reads its end")
        self.assertEqual([e["args"] for e in self.r.log("org.ofono", "sco:down")], [["agent"], ["phone"]])

    def test_connect_refused_without_a_call(self):
        self.modem()
        card = self.audio_agent()
        with self.assertRaises(GLib.Error) as e:
            self.r.call("org.ofono", card, "org.ofono.HandsfreeAudioCard", "Connect")
        self.assertEqual(dbus_error(e.exception), "org.ofono.Error.Failed")
        self.r.pump(timeout=0.3)
        self.assertEqual((self.links, self.sco()), ([], {card: False}))

    def test_connect_only_from_the_audio_agent(self):
        self.active_call()
        card = self.audio_agent()
        flags = Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION
        other = Gio.DBusConnection.new_for_address_sync(self.r.bus.address, flags, None, None)   # the presenter
        self.addCleanup(other.close_sync, None)
        with self.assertRaises(GLib.Error) as e:
            other.call_sync("org.ofono", card, "org.ofono.HandsfreeAudioCard", "Connect", None, None,
                            Gio.DBusCallFlags.NONE, 3000, None)
        self.assertEqual(dbus_error(e.exception), "org.ofono.Error.NotAllowed", "oFono 2.19: only the agent connects")
        self.assertEqual(self.sco(), {card: False})

    def test_audio_agent_register_rules(self):
        self.modem()
        for codecs, why in (((2,), "CVSD is mandatory"), ((), "no codec"), ((1, 3), "an unknown codec")):
            with self.assertRaises(GLib.Error, msg=why) as e:
                self.r.call("org.ofono", "/", "org.ofono.HandsfreeAudioManager", "Register", "oay", ("/a", bytes(codecs)))
            self.assertEqual(dbus_error(e.exception), "org.ofono.Error.InvalidArguments", why)
        self.audio_agent(codecs=(1,))
        with self.assertRaises(GLib.Error) as e:
            self.r.call("org.ofono", "/", "org.ofono.HandsfreeAudioManager", "Register", "oay", ("/b", bytes((1,))))
        self.assertEqual(dbus_error(e.exception), "org.ofono.Error.InUse", "one agent")

    def test_wireplumber_routes_and_the_log_names_who_connected(self):
        """Ruling (a): WirePlumber holds the agent and carries out the CALL route; the presenter only asks the audio
        service. oFono's log names every caller of Card.Connect, so a presenter's test can see it never called it."""
        self.r.close()
        self.r = Rig(serve="bluez,ofono,obex,wireplumber")
        self.active_call()
        self.assertTrue(self.r.pump(lambda: self.r.do("org.ivx.test.WirePlumber", "agent")["registered"] == "yes"))
        card = self.r.call("org.ofono", "/", "org.ofono.HandsfreeAudioManager", "GetCards")[0][0][0]
        self.r.do("org.ivx.test.WirePlumber", "route", to="car")
        self.assertTrue(self.r.pump(lambda: self.sco() == {card: True}), "car: the link up, held by WirePlumber")
        wp = self.r.call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner", "s",
                         ("org.ivx.test.WirePlumber",))[0]
        self.assertEqual({e["sender"] for e in self.r.log("org.ofono", "Connect")}, {wp}, "only the agent connected")
        with self.assertRaises(GLib.Error) as e:     # a presenter that calls Connect itself: refused, and logged
            self.r.call("org.ofono", card, "org.ofono.HandsfreeAudioCard", "Connect")
        self.assertEqual(dbus_error(e.exception), "org.ofono.Error.NotAllowed")
        self.assertIn(self.r.conn.get_unique_name(), {e["sender"] for e in self.r.log("org.ofono", "Connect")},
                      "the log shows the one who tried")
        self.r.do("org.ivx.test.WirePlumber", "route", to="handset")
        self.assertTrue(self.r.pump(lambda: self.sco() == {card: False}), "handset: the link let go")

    # obexd ------------------------------------------------------------------------------------------------------
    def pull(self, book="pb"):
        s = self.r.call("org.bluez.obex", "/org/bluez/obex", "org.bluez.obex.Client1", "CreateSession", "sa{sv}",
                        ("00:00:5E:00:53:01", {"Target": GLib.Variant("s", "PBAP")}))[0]
        self.r.call("org.bluez.obex", s, "org.bluez.obex.PhonebookAccess1", "Select", "ss", ("int", book))
        target = self.r.dir / "memory" / f"{book}.vcf"     # the presenter's tmpfs folder (RuntimeDirectory) stands here
        target.parent.mkdir(exist_ok=True)
        t, props = self.r.call("org.bluez.obex", s, "org.bluez.obex.PhonebookAccess1", "PullAll", "sa{sv}",
                               (str(target), {"Format": GLib.Variant("s", "vcard30")}))
        status = lambda: [x[3][1]["Status"] for x in self.r.seen("PropertiesChanged", t) if "Status" in x[3][1]]  # noqa: E731
        self.r.pump(lambda: status() and status()[-1] in ("complete", "error"))
        return target, status()

    def test_contacts_pulled_where_asked(self):
        target, status = self.pull()
        self.assertEqual(status, ["active", "complete"])
        self.assertEqual(target.read_text().count("BEGIN:VCARD"), 5, "the book is written where the presenter asked")
        self.assertEqual(self.r.do("org.bluez.obex", "written")["written"], [str(target)], "and nowhere else")
        self.assertFalse((self.r.dir / "obexd-cache").exists())

    def test_page_refused(self):
        for at in ("session", "select"):
            self.r.do("org.bluez.obex", "refuse", at=at)
            with self.assertRaises(GLib.Error, msg=f"refused at {at}") as e:
                self.pull()
            self.assertEqual(dbus_error(e.exception), "org.bluez.obex.Error.Forbidden")
            self.r.do("org.bluez.obex", "refuse", at=at, off=True)
        self.r.do("org.bluez.obex", "refuse", at="transfer")
        target, status = self.pull()
        self.assertEqual(status, ["active", "error"], "the transfer ends in error")
        self.assertFalse(target.exists(), "and nothing is written")

    # BlueZ ------------------------------------------------------------------------------------------------------
    def agent(self, answer=True):
        """The presenter's agent stands here: RequestConfirmation answered at once (or never), Cancel noted."""
        self.asked, self.cancelled = [], []

        def method(conn, sender, path, iface, member, params, inv):
            if member == "RequestConfirmation":
                self.asked.append(params.unpack())
                if answer:
                    inv.return_value(None)
                else:
                    self.pending = inv
            else:
                self.cancelled.append(member)
                inv.return_value(None)
        info = Gio.DBusNodeInfo.new_for_xml(AGENT_XML).interfaces[0]
        self.r.conn.register_object("/ivx/phone/agent", info, method, None, None)
        self.r.call("org.bluez", "/org/bluez", "org.bluez.AgentManager1", "RegisterAgent", "os",
                    ("/ivx/phone/agent", "DisplayYesNo"))
        self.r.call("org.bluez", "/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent", "o", ("/ivx/phone/agent",))

    def paired(self):
        return self.r.call("org.bluez", DEVICE, "org.freedesktop.DBus.Properties", "Get", "ss",
                           ("org.bluez.Device1", "Paired"))[0]

    def test_pairing_confirmed(self):
        self.agent(answer=True)
        self.r.do("org.bluez", "pair_from_phone", passkey=314159)
        self.assertTrue(self.r.pump(lambda: self.asked), "the agent is asked")
        self.assertEqual(self.asked[0], (DEVICE, 314159))
        self.assertTrue(self.r.pump(lambda: self.paired()), "confirmed: paired")
        self.assertEqual(self.r.do("org.bluez", "pairing")["pairing"]["result"], "confirmed")
        objs = self.r.call("org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects")[0]
        self.assertTrue(objs[DEVICE]["org.bluez.Device1"]["Connected"])

    def test_pairing_cancelled_by_the_phone(self):
        self.agent(answer=False)
        self.r.do("org.bluez", "pair_from_phone")
        self.assertTrue(self.r.pump(lambda: self.asked))
        self.r.do("org.bluez", "cancel_pairing")
        self.assertTrue(self.r.pump(lambda: self.cancelled == ["Cancel"]), "the agent is told Cancel")
        self.pending.return_value(None)          # a Yes that comes too late
        self.r.pump(timeout=0.3)
        self.assertFalse(self.paired(), "nothing is paired")
        self.assertEqual(self.r.do("org.bluez", "pairing")["pairing"]["result"], "cancelled")

    def test_adapter_properties_set_are_logged(self):
        self.r.call("org.bluez", "/org/bluez/hci0", "org.freedesktop.DBus.Properties", "Set", "ssv",
                    ("org.bluez.Adapter1", "Powered", GLib.Variant("b", True)))
        self.assertTrue(self.r.pump(lambda: self.r.seen("PropertiesChanged", "/org/bluez/hci0")))
        self.assertEqual([e["args"] for e in self.r.log("org.bluez", "Set")], [["org.bluez.Adapter1", "Powered", True]])

    def test_profile_connection_hands_a_socket(self):
        got = []

        def method(conn, sender, path, iface, member, params, inv):
            if member == "NewConnection":
                fd = inv.get_message().get_unix_fd_list().get(params.unpack()[1])
                s = socket.socket(fileno=fd)
                s.sendall(b"AT+BRSF=0\r")
                s.close()
                got.append(params.unpack()[0])
            inv.return_value(None)
        info = Gio.DBusNodeInfo.new_for_xml(PROFILE_XML).interfaces[0]
        self.r.conn.register_object("/ivx/phone/profile/aa", info, method, None, None)
        uuid = "4de17a00-52cb-11e6-bdf4-0800200c9a66"     # Android Auto's wireless start (M5)
        self.r.call("org.bluez", "/org/bluez", "org.bluez.ProfileManager1", "RegisterProfile", "osa{sv}",
                    ("/ivx/phone/profile/aa", uuid, {"Role": GLib.Variant("s", "server")}))
        self.r.do("org.bluez", "phone")
        self.r.do("org.bluez", "profile_connection", uuid=uuid)
        self.assertTrue(self.r.pump(lambda: got), "NewConnection reaches the profile")
        self.assertEqual(got, [DEVICE])
        self.assertTrue(self.r.pump(lambda: self.r.do("org.bluez", "profile_says")["said"] == ["AT+BRSF=0\r"]),
                        "what the profile writes reaches the far end")


class BusNotUpYet(unittest.TestCase):
    def test_a_daemon_comes_after_the_bus(self):
        r = Rig(serve="ofono", after=1.0, start_bus=False)
        self.addCleanup(r.close)
        flags = Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION
        with self.assertRaises(GLib.Error, msg="no bus yet: a client cannot connect"):
            Gio.DBusConnection.new_for_address_sync(r.bus.address, flags, None, None)
        r.up(wait_ready=False)
        owner = lambda: r.call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",  # noqa: E731
                               "NameHasOwner", "s", ("org.ofono",))[0]
        time.sleep(0.4)   # well after a stand-in that does not wait would own its name; well before 1.0 s
        self.assertFalse(owner(), "the bus is up and the stand-in started, oFono not yet")
        self.assertTrue(r.pump(owner, timeout=4), "oFono comes late")
        self.assertTrue(r.pump(lambda: any(s[2] == "NameOwnerChanged" and s[3][0] == "org.ofono" for s in r.signals)))


class NotTheSystemBus(unittest.TestCase):
    def test_refuses_the_system_bus(self):
        breaks = [f"--break={b}" for b in os.environ.get("STANDIN_BREAK", "").split(",") if b]
        p = subprocess.run([PY, "-I", str(ROOT / "standins/standin.py"), "--address",
                            "unix:path=/run/dbus/system_bus_socket", *breaks], capture_output=True, text=True, timeout=10)
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("not on the system bus", p.stderr)


if __name__ == "__main__":
    unittest.main()
