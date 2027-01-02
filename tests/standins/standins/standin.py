"""Stand-ins of BlueZ, oFono and obexd for the phone presenter's unit tests, on a PRIVATE bus (privbus.py), never the
system bus. Each owns its daemon's name there (org.bluez, org.ofono, org.bluez.obex) and answers the interfaces the
presenter speaks (IVX-IMP-003 v0.2 section 3), with the behaviour of the daemons as TrailCurrentGodwit's telephony
reads it (hmi/src/ofono.cpp, bluez.cpp, phonebook.cpp at c63285a), so that each case Godwit handles can be played:
the bus not up yet, a daemon that comes late, the modem gone during a call, a page refused, a pairing cancelled, a
ring, an answer, a hang-up by the far side.

    python3 standin.py --address unix:path=DIR/bus --serve ofono,bluez,obex [--after SECONDS] [--settling N] [--break CASE...]

Each daemon has its own connection (its own unique name), as the real ones do, and an object of the tests' own:
/org/ivx/test/Standin, interface org.ivx.test.Standin, on its daemon's name:

    Do(s json) -> s json      plays one thing: {"ring": {"number": "+1-555-0101"}}, {"far_hangup": {}}, ... (ACTIONS)
    Log() -> s json           every call it was given, in order: {"iface", "member", "path", "args", "sender"}, and what
                              came of the calls it made itself (an agent's answer, a profile's connection)
    Clear()                   forgets the log

From a shell: busctl --address=ADDR call org.ofono /org/ivx/test/Standin org.ivx.test.Standin Do s '{"ring":{}}'

--break CASE turns one behaviour off, for the controls of the tests (a check that must fail): see BREAKS.
Everything here is made up: numbers +1-555-01xx, invented names, addresses of the 00:00:5E documentation block.
Contacts are held in memory and written only where the presenter asks (PullAll's target), as obexd does.
"""
import argparse
import itertools
import json
import os
import pathlib
import socket
import sys
import time

import gi
gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib  # noqa: E402

HERE = pathlib.Path(__file__).resolve().parent

# The behaviours a control may turn off. Each is named where it is played.
BREAKS = {
    "ring": "a ring adds no call",
    "dial": "Dial answers but adds no call",
    "answer": "Answer leaves the call incoming",
    "far_hangup": "the far side's hang-up removes nothing",
    "modem_gone": "the modem stays when it should go",
    "page_refused": "a refused page is sent anyway",
    "pairing_cancel": "the phone's cancel does not reach the agent",
    "vcard_write": "a pulled book is not written to the target",
    "agent_ask": "a pairing never asks the agent",
    "after": "--after is not kept: the names are owned at once",
    "profile": "a profile's connection is never handed over",
    "handset_mute": "the handset's mute is not told",
    "mute_driver": "CallVolume.Muted is set, as no hands-free driver of oFono 2.19 does",
    "set_log": "a property set is not logged",
    "unanswered": "a Dial left unanswered is answered after all",
    "network": "a change of the network or the battery is not told",
    "sco": "Connect answers but hands the agent no connection",
    "no_call": "Connect goes through with no call standing",
    "agent_only": "Connect is taken from anyone, not only the audio agent",
    "handset": "the sound moved to the handset is not noticed",
    "codecs": "an audio agent is taken whatever its codecs, and a second one too",
    "guard": "the system bus is not refused (the stand-in then ends before it connects: a control never touches it)",
}
broken = set()

LOG = []


def record(**entry):
    entry["at"] = round(time.monotonic(), 3)
    LOG.append(entry)


def plain(v):
    """A GLib.Variant's value as JSON can carry it."""
    if isinstance(v, GLib.Variant):
        v = v.unpack()
    if isinstance(v, dict):
        return {str(k): plain(x) for k, x in v.items()}
    if isinstance(v, (list, tuple)):
        return [plain(x) for x in v]
    if isinstance(v, bytes):
        return v.decode(errors="replace")
    return v


class Held(Exception):
    """The call gets no answer at all (the caller's own timeout settles it)."""


class Err(Exception):
    def __init__(self, name, text=""):
        super().__init__(text)
        self.name, self.text = name, text or name.rsplit(".", 1)[-1]


# --- interfaces: methods {name: (in, out)}, signals {name: sig}, properties {name: (sig, access)} -------------------

def split(sig):
    """A D-Bus signature cut into its complete types."""
    out, i = [], 0
    while i < len(sig):
        j = i
        while sig[j] == "a":
            j += 1
        if sig[j] in "({":
            depth, close = 0, {"(": ")", "{": "}"}[sig[j]]
            for k in range(j, len(sig)):
                depth += sig[k] in "({"
                depth -= sig[k] in ")}"
                if depth == 0:
                    j = k
                    break
        out.append(sig[i:j + 1])
        i = j + 1
    return out


PROPS = "org.freedesktop.DBus.Properties"
OFONO_PROPS = {"GetProperties": ("", "a{sv}"), "SetProperty": ("sv", "")}
IFACES = {
    "org.freedesktop.DBus.ObjectManager": {
        "methods": {"GetManagedObjects": ("", "a{oa{sa{sv}}}")},
        "signals": {"InterfacesAdded": "oa{sa{sv}}", "InterfacesRemoved": "oas"}},
    "org.bluez.AgentManager1": {
        "methods": {"RegisterAgent": ("os", ""), "UnregisterAgent": ("o", ""), "RequestDefaultAgent": ("o", "")}},
    "org.bluez.ProfileManager1": {
        "methods": {"RegisterProfile": ("osa{sv}", ""), "UnregisterProfile": ("o", "")}},
    "org.bluez.Adapter1": {
        "methods": {"StartDiscovery": ("", ""), "StopDiscovery": ("", ""), "RemoveDevice": ("o", ""),
                    "SetDiscoveryFilter": ("a{sv}", ""), "GetDiscoveryFilters": ("", "as")},
        "props": {"Address": ("s", "read"), "AddressType": ("s", "read"), "Name": ("s", "read"),
                  "Alias": ("s", "readwrite"), "Class": ("u", "read"), "Powered": ("b", "readwrite"),
                  "Discoverable": ("b", "readwrite"), "DiscoverableTimeout": ("u", "readwrite"),
                  "Pairable": ("b", "readwrite"), "PairableTimeout": ("u", "readwrite"), "Discovering": ("b", "read"),
                  "UUIDs": ("as", "read")}},
    "org.bluez.Device1": {
        "methods": {"Connect": ("", ""), "Disconnect": ("", ""), "ConnectProfile": ("s", ""),
                    "DisconnectProfile": ("s", ""), "Pair": ("", ""), "CancelPairing": ("", "")},
        "props": {"Address": ("s", "read"), "AddressType": ("s", "read"), "Name": ("s", "read"),
                  "Alias": ("s", "readwrite"), "Class": ("u", "read"), "Icon": ("s", "read"), "Paired": ("b", "read"),
                  "Bonded": ("b", "read"), "Trusted": ("b", "readwrite"), "Blocked": ("b", "readwrite"),
                  "LegacyPairing": ("b", "read"), "Connected": ("b", "read"), "UUIDs": ("as", "read"),
                  "Adapter": ("o", "read"), "ServicesResolved": ("b", "read")}},
    "org.ofono.Manager": {
        "methods": {"GetModems": ("", "a(oa{sv})")},
        "signals": {"ModemAdded": "oa{sv}", "ModemRemoved": "o"}},
    "org.ofono.Modem": {"methods": dict(OFONO_PROPS), "signals": {"PropertyChanged": "sv"}},
    "org.ofono.VoiceCallManager": {
        "methods": {"GetProperties": ("", "a{sv}"), "Dial": ("ss", "o"), "Transfer": ("", ""), "SwapCalls": ("", ""),
                    "ReleaseAndAnswer": ("", ""), "ReleaseAndSwap": ("", ""), "HoldAndAnswer": ("", ""),
                    "HangupAll": ("", ""), "SendTones": ("s", ""), "GetCalls": ("", "a(oa{sv})")},
        "signals": {"CallAdded": "oa{sv}", "CallRemoved": "o", "PropertyChanged": "sv"}},
    "org.ofono.VoiceCall": {
        "methods": {"GetProperties": ("", "a{sv}"), "Deflect": ("s", ""), "Hangup": ("", ""), "Answer": ("", "")},
        "signals": {"PropertyChanged": "sv", "DisconnectReason": "s"}},
    "org.ofono.CallVolume": {"methods": dict(OFONO_PROPS), "signals": {"PropertyChanged": "sv"}},
    "org.ofono.HandsfreeAudioManager": {
        "methods": {"GetCards": ("", "a(oa{sv})"), "Register": ("oay", ""), "Unregister": ("o", "")},
        "signals": {"CardAdded": "oa{sv}", "CardRemoved": "o"}},
    "org.ofono.HandsfreeAudioCard": {
        "methods": {"GetProperties": ("", "a{sv}"), "Connect": ("", ""), "Acquire": ("", "hy")},
        "signals": {"PropertyChanged": "sv"}},
    "org.ofono.Handsfree": {"methods": {**OFONO_PROPS, "RequestPhoneNumber": ("", "s")},
                            "signals": {"PropertyChanged": "sv"}},
    "org.ofono.NetworkRegistration": {"methods": {"GetProperties": ("", "a{sv}"), "Register": ("", "")},
                                      "signals": {"PropertyChanged": "sv"}},
    "org.bluez.obex.Client1": {"methods": {"CreateSession": ("sa{sv}", "o"), "RemoveSession": ("o", "")}},
    "org.bluez.obex.Session1": {
        "props": {"Source": ("s", "read"), "Destination": ("s", "read"), "Target": ("s", "read"), "Root": ("s", "read")}},
    "org.bluez.obex.PhonebookAccess1": {
        "methods": {"Select": ("ss", ""), "PullAll": ("sa{sv}", "oa{sv}"), "Pull": ("ssa{sv}", "oa{sv}"),
                    "List": ("a{sv}", "a(ss)"), "GetSize": ("", "q"), "UpdateVersion": ("", ""),
                    "ListFilterFields": ("", "as")}},
    "org.bluez.obex.Transfer1": {
        "methods": {"Cancel": ("", ""), "Suspend": ("", ""), "Resume": ("", "")},
        "props": {"Status": ("s", "read"), "Session": ("o", "read"), "Name": ("s", "read"), "Type": ("s", "read"),
                  "Size": ("t", "read"), "Transferred": ("t", "read"), "Filename": ("s", "read")}},
    "org.ivx.test.Standin": {"methods": {"Do": ("s", "s"), "Log": ("", "s"), "Clear": ("", "")}},
}


def info(name):
    spec = IFACES[name]
    x = [f'<node><interface name="{name}">']
    for m, (i, o) in spec.get("methods", {}).items():
        x.append(f'<method name="{m}">')
        x += [f'<arg type="{t}" direction="in"/>' for t in split(i)]
        x += [f'<arg type="{t}" direction="out"/>' for t in split(o)]
        x.append("</method>")
    for s, sig in spec.get("signals", {}).items():
        x.append(f'<signal name="{s}">' + "".join(f'<arg type="{t}"/>' for t in split(sig)) + "</signal>")
    for p, (t, access) in spec.get("props", {}).items():
        x.append(f'<property name="{p}" type="{t}" access="{access}"/>')
    x.append("</interface></node>")
    return Gio.DBusNodeInfo.new_for_xml("".join(x)).interfaces[0]


def typed(iface, prop, value):
    return GLib.Variant(IFACES[iface]["props"][prop][0], value)


# --- one daemon: its connection, its objects, the dispatch of the calls it gets --------------------------------------

settling = 0    # --settling
SETTLING = ("RegisterAgent", "GetManagedObjects", "GetModems")    # the first calls a client makes of a daemon


class Daemon:
    name = ""

    def __init__(self, address):
        self.address = address
        self.conn = None
        self.held = []        # invocations never to be answered
        self.refused = {}     # member -> how often it was refused while settling
        self.objects = {}     # path -> {iface: {prop: Variant}} for the interfaces with D-Bus properties, else {}
        self.ids = {}         # path -> [registration ids]

    def up(self):
        flags = Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION
        self.conn = Gio.DBusConnection.new_for_address_sync(self.address, flags, None, None)
        got = self.conn.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
                                  GLib.Variant("(su)", (self.name, 4)), GLib.VariantType("(u)"),
                                  Gio.DBusCallFlags.NONE, -1, None).unpack()[0]
        if got != 1:
            raise RuntimeError(f"{self.name} is owned already on this bus")
        self.export("/org/ivx/test/Standin", {"org.ivx.test.Standin": {}})
        self.start()

    def start(self):
        pass

    # objects
    def export(self, path, ifaces):
        self.objects.setdefault(path, {})
        for iface, props in ifaces.items():
            self.objects[path][iface] = dict(props)
            rid = self.conn.register_object(path, info(iface), self.call, self.get, self.set)
            self.ids.setdefault(path, []).append(rid)

    def unexport(self, path):
        for rid in self.ids.pop(path, []):
            self.conn.unregister_object(rid)
        return self.objects.pop(path, {})

    def prop(self, path, iface, name):
        return self.objects[path][iface][name]

    def change(self, path, iface, **values):
        """D-Bus properties (BlueZ, obexd): set and told by PropertiesChanged."""
        changed = {}
        for k, v in values.items():
            val = typed(iface, k, v)
            if self.objects[path][iface].get(k) != val:
                self.objects[path][iface][k] = val
                changed[k] = val
        if changed:
            self.signal(path, PROPS, "PropertiesChanged", "(sa{sv}as)", (iface, changed, []))

    def signal(self, path, iface, member, sig, args):
        self.conn.emit_signal(None, path, iface, member, GLib.Variant(sig, args))

    # dispatch
    def call(self, conn, sender, path, iface, member, params, invocation):
        args = params.unpack()
        if iface != "org.ivx.test.Standin":
            record(iface=iface, member=member, path=path, args=plain(args), sender=sender)
        handler = getattr(self, f"on_{iface.rsplit('.', 1)[-1]}_{member}", None)
        # A daemon that still settles: its name is owned and its objects are not there yet. Counted, not timed.
        if member in SETTLING and self.refused.get(member, 0) < settling:
            self.refused[member] = self.refused.get(member, 0) + 1
            invocation.return_dbus_error("org.freedesktop.DBus.Error.UnknownObject", "not there yet")
            return
        try:
            if handler is None:
                out = None   # a method of the interface this stand-in does nothing with: an empty answer
            else:
                out = handler(path, *args, sender=sender)
            o = IFACES[iface]["methods"][member][1]
            invocation.return_value(GLib.Variant(f"({o})", out if isinstance(out, tuple) else (out,)) if o else None)
        except Err as e:
            invocation.return_dbus_error(e.name, e.text)
        except Held:
            self.held.append(invocation)   # kept, never answered: a reply that was lost
        except Exception as e:  # noqa: BLE001 - a stand-in's own fault is told to the caller, not swallowed
            invocation.return_dbus_error("org.ivx.test.Error.StandinFault", f"{type(e).__name__}: {e}")

    def get(self, conn, sender, path, iface, name):
        return self.objects[path][iface][name]

    def set(self, conn, sender, path, iface, name, value):
        if "set_log" not in broken:
            record(iface=PROPS, member="Set", path=path, args=[iface, name, plain(value)], sender=sender)
        self.change(path, iface, **{name: value.unpack()})
        return True

    # the tests' own object
    def on_Standin_Do(self, path, text, sender=None):
        try:
            asked = json.loads(text)
            (action, what), = asked.items()
        except (ValueError, AttributeError):
            return json.dumps({"error": 'one action, as {"name": {...}}'})
        fn = getattr(self, f"do_{action}", None)
        if fn is None:
            return json.dumps({"error": f"{self.name} has no action {action}"})
        try:
            return json.dumps({"ok": True, **(fn(**(what or {})) or {})})
        except Err as e:
            return json.dumps({"error": e.text})

    def on_Standin_Log(self, path, sender=None):
        return json.dumps(LOG)

    def on_Standin_Clear(self, path, sender=None):
        LOG.clear()

    def do_state(self):
        return {"objects": {p: {i: plain(v) for i, v in ifs.items()} for p, ifs in self.objects.items()}}


def dev_path(address):
    return "/org/bluez/hci0/dev_" + address.upper().replace(":", "_")


# --- BlueZ ----------------------------------------------------------------------------------------------------------

class Bluez(Daemon):
    name = "org.bluez"
    ADAPTER = "/org/bluez/hci0"

    def start(self):
        self.agent = None        # (sender, path, capability)
        self.default = False
        self.profiles = {}       # uuid -> (sender, path, options)
        self.pairing = None      # {"address", "passkey", "result"}
        self.kept = []           # the far ends of the profiles' connections
        self.unreachable = set() # devices whose Connect fails (a page timeout)
        self.export("/", {"org.freedesktop.DBus.ObjectManager": {}})
        self.export("/org/bluez", {"org.bluez.AgentManager1": {}, "org.bluez.ProfileManager1": {}})
        self.export(self.ADAPTER, {"org.bluez.Adapter1": {k: typed("org.bluez.Adapter1", k, v) for k, v in {
            "Address": "00:00:5E:00:53:00", "AddressType": "public", "Name": "ivx", "Alias": "ivx",
            "Class": 0x200420, "Powered": False, "Discoverable": False, "DiscoverableTimeout": 180,
            "Pairable": False, "PairableTimeout": 0, "Discovering": False, "UUIDs": []}.items()}})
        self.added(self.ADAPTER)

    def managed(self, path):
        return {i: p for i, p in self.objects[path].items() if i.startswith("org.bluez.")}

    def added(self, path):
        self.signal("/", "org.freedesktop.DBus.ObjectManager", "InterfacesAdded", "(oa{sa{sv}})",
                    (path, self.managed(path)))

    def on_ObjectManager_GetManagedObjects(self, path, sender=None):
        return {p: self.managed(p) for p in self.objects if p.startswith("/org/bluez/") and self.managed(p)}

    def on_AgentManager1_RegisterAgent(self, path, agent, capability, sender=None):
        if self.agent and self.agent[0] != sender:
            raise Err("org.bluez.Error.AlreadyExists")
        self.agent = (sender, agent, capability)

    def on_AgentManager1_UnregisterAgent(self, path, agent, sender=None):
        if not self.agent or self.agent[:2] != (sender, agent):
            raise Err("org.bluez.Error.DoesNotExist")
        self.agent, self.default = None, False

    def on_AgentManager1_RequestDefaultAgent(self, path, agent, sender=None):
        if not self.agent or self.agent[:2] != (sender, agent):
            raise Err("org.bluez.Error.DoesNotExist")
        self.default = True

    def on_ProfileManager1_RegisterProfile(self, path, profile, uuid, options, sender=None):
        if uuid in self.profiles:
            raise Err("org.bluez.Error.AlreadyExists")
        self.profiles[uuid] = (sender, profile, options)

    def on_ProfileManager1_UnregisterProfile(self, path, profile, sender=None):
        for uuid, (s, p, _) in list(self.profiles.items()):
            if (s, p) == (sender, profile):
                del self.profiles[uuid]
                return
        raise Err("org.bluez.Error.DoesNotExist")

    def on_Adapter1_RemoveDevice(self, path, device, sender=None):
        if device not in self.objects:
            raise Err("org.bluez.Error.DoesNotExist")
        self.unexport(device)
        self.signal("/", "org.freedesktop.DBus.ObjectManager", "InterfacesRemoved", "(oas)",
                    (device, ["org.bluez.Device1"]))

    def connected(self, path, on):
        self.change(path, "org.bluez.Device1", Connected=on, ServicesResolved=on)

    def on_Device1_Connect(self, path, sender=None):
        if path in self.unreachable:
            raise Err("org.bluez.Error.Failed", "Page Timeout")
        self.connected(path, True)

    def on_Device1_ConnectProfile(self, path, uuid, sender=None):
        self.on_Device1_Connect(path)

    def on_Device1_Disconnect(self, path, sender=None):
        self.connected(path, False)

    # what the tests play
    def do_phone(self, address="00:00:5E:00:53:01", alias="Test phone", paired=False, connected=False, trusted=False):
        """A phone in range (or already paired), as BlueZ shows a device."""
        path = dev_path(address)
        self.export(path, {"org.bluez.Device1": {k: typed("org.bluez.Device1", k, v) for k, v in {
            "Address": address, "AddressType": "public", "Name": alias, "Alias": alias, "Class": 0x5A020C,
            "Icon": "phone", "Paired": paired, "Bonded": paired, "Trusted": trusted, "Blocked": False,
            "LegacyPairing": False, "Connected": connected, "Adapter": self.ADAPTER, "ServicesResolved": connected,
            "UUIDs": ["0000111f-0000-1000-8000-00805f9b34fb", "0000112f-0000-1000-8000-00805f9b34fb"]}.items()}})
        self.added(path)
        return {"path": path}

    def do_pair_from_phone(self, address="00:00:5E:00:53:01", passkey=123456):
        """The phone starts a pairing: both sides show six digits, and BlueZ asks the agent (RequestConfirmation)."""
        path = dev_path(address)
        if path not in self.objects:
            self.do_phone(address)
        if not self.agent:
            raise Err("org.bluez.Error.AuthenticationRejected", "no agent")
        self.pairing = {"address": address, "passkey": passkey, "result": "asked"}
        if "agent_ask" in broken:
            return {"path": path}
        mine = self.pairing

        def answered(conn, res):
            try:
                conn.call_finish(res)
                result = "confirmed"
            except GLib.Error as e:
                result = "refused: " + Gio.DBusError.get_remote_error(e) if Gio.DBusError.is_remote_error(e) else str(e)
            record(iface="org.bluez.Agent1", member="RequestConfirmation:answer", path=self.agent and self.agent[1],
                   args=[result], sender=None)
            if mine is not self.pairing or mine["result"] != "asked":
                return   # cancelled meanwhile: what the agent says now changes nothing
            mine["result"] = result
            if result == "confirmed":
                self.change(path, "org.bluez.Device1", Paired=True, Bonded=True)
                self.connected(path, True)

        sender, agent, _ = self.agent
        self.conn.call(sender, agent, "org.bluez.Agent1", "RequestConfirmation", GLib.Variant("(ou)", (path, passkey)),
                       None, Gio.DBusCallFlags.NONE, 30000, None, answered)
        return {"path": path}

    def do_cancel_pairing(self):
        """The phone gives the pairing up (or it times out): BlueZ tells the agent Cancel, and nothing is paired."""
        if not self.pairing or self.pairing["result"] != "asked":
            raise Err("org.bluez.Error.DoesNotExist", "no pairing is being asked")
        self.pairing["result"] = "cancelled"
        if "pairing_cancel" not in broken and self.agent:
            sender, agent, _ = self.agent
            self.conn.call(sender, agent, "org.bluez.Agent1", "Cancel", None, None, Gio.DBusCallFlags.NONE, 5000, None,
                           None)
        else:
            self.pairing["result"] = "asked"
        return {}

    def do_pairing(self):
        return {"pairing": self.pairing}

    def do_connect(self, address="00:00:5E:00:53:01", on=True):
        """The phone comes into range and connects (or goes)."""
        self.connected(dev_path(address), on)
        return {}

    def do_refuse_connect(self, address="00:00:5E:00:53:01", refuse=True):
        (self.unreachable.add if refuse else self.unreachable.discard)(dev_path(address))
        return {}

    def do_profile_connection(self, uuid, address="00:00:5E:00:53:01"):
        """A phone connects to a registered profile: its NewConnection gets one end of a socket pair."""
        if uuid not in self.profiles:
            raise Err("org.bluez.Error.DoesNotExist", f"no profile {uuid}")
        sender, profile, _ = self.profiles[uuid]
        if "profile" in broken:
            return {}
        ours, theirs = socket.socketpair()
        self.kept.append(ours)
        fds = Gio.UnixFDList.new()
        fds.append(theirs.fileno())

        def answered(conn, res):
            try:
                conn.call_with_unix_fd_list_finish(res)
                result = "taken"
            except GLib.Error as e:
                result = "refused: " + str(e)
            record(iface="org.bluez.Profile1", member="NewConnection:answer", path=profile, args=[result], sender=None)
            theirs.close()

        self.conn.call_with_unix_fd_list(sender, profile, "org.bluez.Profile1", "NewConnection",
                                         GLib.Variant("(oha{sv})", (dev_path(address), 0, {})), None,
                                         Gio.DBusCallFlags.NONE, 5000, fds, None, answered)
        return {}

    def do_profile_says(self):
        """What came over the profiles' connections (the far ends'), for a test that writes into one."""
        got = []
        for s in self.kept:
            s.setblocking(False)
            try:
                got.append(s.recv(4096).decode(errors="replace"))
            except BlockingIOError:
                got.append("")
        return {"said": got}


# --- oFono ----------------------------------------------------------------------------------------------------------

class Ofono(Daemon):
    name = "org.ofono"
    CALLS = ("org.ofono.VoiceCallManager", "org.ofono.CallVolume", "org.ofono.Handsfree", "org.ofono.NetworkRegistration")

    def start(self):
        self.modems = {}      # path -> {"props": {...}, "volume": {...}, "hf": {...}, "net": {...}}
        self.calls = {}       # path -> {"modem": path, "props": {...}}
        self.serial = itertools.count(1)
        self.cards = {}       # path -> {"modem", "props", "sco": None or our end of the link}
        self.card_ids = itertools.count(1)
        self.audio_agent = None   # (owner, path, codecs): WirePlumber's in the image; the test plays it here
        self.export("/", {"org.ofono.Manager": {}, "org.ofono.HandsfreeAudioManager": {}})
        self.conn.signal_subscribe("org.freedesktop.DBus", "org.freedesktop.DBus", "NameOwnerChanged",
                                   "/org/freedesktop/DBus", None, Gio.DBusSignalFlags.NONE, self.owner_changed, None)

    @staticmethod
    def v(d):
        types = {bool: "b", str: "s", int: "u"}
        out = {}
        for k, x in d.items():
            if isinstance(x, list):
                out[k] = GLib.Variant("as", x)
            elif k in ("SpeakerVolume", "MicrophoneVolume", "Strength", "BatteryChargeLevel", "Icon"):
                out[k] = GLib.Variant("y", x)
            else:
                out[k] = GLib.Variant(types[type(x)], x)
        return out

    def told(self, path, iface, name, value):
        self.signal(path, iface, "PropertyChanged", "(sv)", (name, self.v({name: value})[name]))

    def on_Manager_GetModems(self, path, sender=None):
        return [(p, self.v(m["props"])) for p, m in self.modems.items()]

    def on_Modem_GetProperties(self, path, sender=None):
        return self.v(self.modems[path]["props"])

    def on_Modem_SetProperty(self, path, name, value, sender=None):
        m = self.modems[path]["props"]
        if name not in ("Powered", "Online"):
            raise Err("org.ofono.Error.InvalidArguments")
        m[name] = value
        self.told(path, "org.ofono.Modem", name, value)

    def on_VoiceCallManager_GetProperties(self, path, sender=None):
        return self.v({"EmergencyNumbers": ["112", "911"]})

    def on_VoiceCallManager_GetCalls(self, path, sender=None):
        return [(p, self.v(c["props"])) for p, c in self.calls.items() if c["modem"] == path]

    def new_call(self, modem, number, name, state):
        path = f"{modem}/voicecall{next(self.serial):02d}"
        props = {"LineIdentification": number, "IncomingLine": "", "Name": name, "Multiparty": False, "State": state,
                 "StartTime": "", "Information": "", "Icon": 0, "Emergency": False, "RemoteHeld": False,
                 "RemoteMultiparty": False}
        self.calls[path] = {"modem": modem, "props": props}
        self.export(path, {"org.ofono.VoiceCall": {}})
        self.signal(modem, "org.ofono.VoiceCallManager", "CallAdded", "(oa{sv})", (path, self.v(props)))
        return path

    def state(self, path, state):
        c = self.calls[path]["props"]
        c["State"] = state
        if state == "active" and not c["StartTime"]:
            c["StartTime"] = time.strftime("%Y-%m-%dT%H:%M:%S%z")
            self.told(path, "org.ofono.VoiceCall", "StartTime", c["StartTime"])
        self.told(path, "org.ofono.VoiceCall", "State", state)

    def gone(self, path, reason):
        """A call ends: its reason, then CallRemoved, as oFono does."""
        c = self.calls.pop(path)
        self.signal(path, "org.ofono.VoiceCall", "DisconnectReason", "(s)", (reason,))
        self.unexport(path)
        self.signal(c["modem"], "org.ofono.VoiceCallManager", "CallRemoved", "(o)", (path,))

    def modem_of(self, path):
        if path not in self.modems or not self.modems[path]["props"]["Online"]:
            raise Err("org.ofono.Error.NotAvailable")
        return path

    def on_VoiceCallManager_Dial(self, path, number, hide, sender=None):
        self.modem_of(path)
        if self.modems[path].get("refuse_dial"):
            raise Err(self.modems[path]["refuse_dial"])
        if any(c["props"]["State"] in ("dialing", "alerting") for c in self.calls.values() if c["modem"] == path):
            raise Err("org.ofono.Error.Failed", "a call is being dialled already")
        if "dial" in broken:
            return f"{path}/voicecall99"
        hold = self.modems[path].pop("unanswered", None)
        if hold is not None and "unanswered" not in broken:
            if hold:
                self.new_call(path, number, "", "dialing")   # the phone dialled; its answer to us was lost
            raise Held()
        return self.new_call(path, number, "", "dialing")

    def on_VoiceCallManager_HangupAll(self, path, sender=None):
        for p in [p for p, c in self.calls.items() if c["modem"] == path]:
            self.gone(p, "local")

    def on_VoiceCallManager_SwapCalls(self, path, sender=None):
        for p, c in self.calls.items():
            if c["modem"] == path and c["props"]["State"] in ("active", "held"):
                self.state(p, "held" if c["props"]["State"] == "active" else "active")

    def on_VoiceCallManager_HoldAndAnswer(self, path, sender=None):
        waiting = [p for p, c in self.calls.items() if c["modem"] == path and c["props"]["State"] == "waiting"]
        if not waiting:
            raise Err("org.ofono.Error.Failed")
        for p, c in list(self.calls.items()):
            if c["modem"] == path and c["props"]["State"] == "active":
                self.state(p, "held")
        self.state(waiting[0], "active")

    def on_VoiceCallManager_ReleaseAndAnswer(self, path, sender=None):
        waiting = [p for p, c in self.calls.items() if c["modem"] == path and c["props"]["State"] == "waiting"]
        if not waiting:
            raise Err("org.ofono.Error.Failed")
        for p, c in list(self.calls.items()):
            if c["modem"] == path and c["props"]["State"] == "active":
                self.gone(p, "local")
        self.state(waiting[0], "active")

    def on_VoiceCall_GetProperties(self, path, sender=None):
        return self.v(self.calls[path]["props"])

    def on_VoiceCall_Answer(self, path, sender=None):
        if path not in self.calls:
            raise Err("org.ofono.Error.NotFound")
        if self.calls[path]["props"]["State"] != "incoming":
            raise Err("org.ofono.Error.Failed", "not ringing")
        if "answer" not in broken:
            self.state(path, "active")

    def on_VoiceCall_Hangup(self, path, sender=None):
        """oFono's Hangup ends an active call and also declines a ringing one: the presenter's Decline and HangUp
        both come here, which is why the log is what tells them apart."""
        if path not in self.calls:
            raise Err("org.ofono.Error.NotFound")
        self.gone(path, "local")

    def on_CallVolume_GetProperties(self, path, sender=None):
        return self.v(self.modems[path]["volume"])

    def on_CallVolume_SetProperty(self, path, name, value, sender=None):
        # oFono 2.19's hands-free driver has no mute (drivers/hfpmodem/call-volume.c, .mute = NULL): src/call-volume.c
        # answers Muted with NotImplemented on every phone (ivx-image's reading, revisor's ruling, step 6)
        if name == "Muted" and "mute_driver" not in broken:
            raise Err("org.ofono.Error.NotImplemented")
        self.volume(path, name, value)

    def volume(self, path, name, value):
        self.modems[path]["volume"][name] = value
        self.told(path, "org.ofono.CallVolume", name, value)

    def on_Handsfree_GetProperties(self, path, sender=None):
        return self.v(self.modems[path]["hf"])

    def on_Handsfree_RequestPhoneNumber(self, path, sender=None):
        return "+1-555-0100"

    def on_NetworkRegistration_GetProperties(self, path, sender=None):
        return self.v(self.modems[path]["net"])

    # hands-free audio, as oFono 2.19's src/handsfree-audio.c: one agent (WirePlumber's in the image), cards, SCO
    def owner_changed(self, conn, sender, path, iface, member, params, _):
        name, old, new = params.unpack()
        if self.audio_agent and name == self.audio_agent[0] and not new:
            record(iface="org.ofono.HandsfreeAudioManager", member="agent:gone", path=self.audio_agent[1], args=[],
                   sender=name)
            self.audio_agent = None

    def on_HandsfreeAudioManager_GetCards(self, path, sender=None):
        return [(c, self.v(x["props"])) for c, x in self.cards.items()]

    def on_HandsfreeAudioManager_Register(self, path, agent, codecs, sender=None):
        if self.audio_agent:
            raise Err("org.ofono.Error.InUse")
        codecs = list(codecs)
        if "codecs" in broken:
            self.audio_agent = (sender, agent, codecs or [1])
            return
        if not codecs or any(c not in (1, 2) for c in codecs):     # 1 CVSD, 2 mSBC
            raise Err("org.ofono.Error.InvalidArguments")
        if 1 not in codecs:
            raise Err("org.ofono.Error.InvalidArguments", "CVSD codec is mandatory")
        self.audio_agent = (sender, agent, codecs)

    def on_HandsfreeAudioManager_Unregister(self, path, agent, sender=None):
        if not self.audio_agent:
            raise Err("org.ofono.Error.NotFound")
        if sender != self.audio_agent[0]:
            raise Err("org.ofono.Error.NotAllowed")
        if agent != self.audio_agent[1]:
            raise Err("org.ofono.Error.NotFound")
        self.audio_agent = None

    def on_HandsfreeAudioCard_GetProperties(self, path, sender=None):
        return self.v(self.cards[path]["props"])

    def on_HandsfreeAudioCard_Acquire(self, path, sender=None):
        raise Err("org.ofono.Error.NotImplemented", "Acquire is not played by the stand-ins: Connect and the agent are")

    def on_HandsfreeAudioCard_Connect(self, path, sender=None):
        """The SCO link up, the sound in the car. Only the registered agent may ask (oFono: NotAllowed to anyone else),
        and the phone takes it only while a call stands."""
        card = self.cards[path]
        if not self.audio_agent:
            raise Err("org.ofono.Error.NotAvailable")
        if sender != self.audio_agent[0] and "agent_only" not in broken:
            raise Err("org.ofono.Error.NotAllowed")
        if card["busy"]:
            raise Err("org.ofono.Error.InProgress")
        calls = [c for c in self.calls.values() if c["modem"] == card["modem"]
                 and c["props"]["State"] in ("incoming", "dialing", "alerting", "active", "held")]
        if not calls and "no_call" not in broken:
            raise Err("org.ofono.Error.Failed", "the phone refuses an audio link with no call")
        if card["sco"] is not None:
            return    # already up
        self.sco_up(path)

    def sco_up(self, path):
        card = self.cards[path]
        ours, theirs = socket.socketpair()
        card["sco"] = ours
        if "sco" in broken:
            theirs.close()
            return
        codec = 2 if 2 in self.audio_agent[2] else 1
        fds = Gio.UnixFDList.new()
        fds.append(theirs.fileno())
        owner, agent, _ = self.audio_agent

        def answered(conn, res):
            try:
                conn.call_with_unix_fd_list_finish(res)
                result = "taken"
            except GLib.Error as e:
                result = "refused: " + str(e)
            record(iface="org.ofono.HandsfreeAudioAgent", member="NewConnection:answer", path=agent, args=[result],
                   sender=None)
            theirs.close()
        self.conn.call_with_unix_fd_list(owner, agent, "org.ofono.HandsfreeAudioAgent", "NewConnection",
                                         GLib.Variant("(ohy)", (path, 0, codec)), None, Gio.DBusCallFlags.NONE, 5000,
                                         fds, None, answered)
        # the agent closing its end is the link going down (oFono has no Disconnect: the sound goes to the handset)
        if "handset" not in broken:
            GLib.io_add_watch(ours.fileno(), GLib.PRIORITY_DEFAULT, GLib.IO_HUP | GLib.IO_IN | GLib.IO_ERR,
                              lambda fd, cond: self.sco_watch(path, ours, cond))

    def sco_watch(self, path, sock, cond):
        card = self.cards.get(path)
        if not card or card["sco"] is not sock:
            return False
        try:
            data = sock.recv(4096, socket.MSG_DONTWAIT)
        except BlockingIOError:
            return True
        except OSError:
            data = b""
        if data:
            return True          # sound, as it would flow: ignored
        self.sco_down(path, "agent")
        return False

    def sco_down(self, path, by):
        card = self.cards.get(path)
        if card and card["sco"] is not None:
            card["sco"].close()
            card["sco"] = None
            record(iface="org.ofono.HandsfreeAudioCard", member="sco:down", path=path, args=[by], sender=None)

    def do_sound_to_handset(self, card=None):
        """The person moves the sound to the phone on the phone itself: the phone drops the SCO link; the agent's end
        reads its end."""
        card = card or next(iter(self.cards), None)
        if card is None:
            raise Err("org.ofono.Error.NotFound", "no card")
        if "handset" not in broken:
            self.sco_down(card, "phone")
        return {}

    def do_sco(self):
        return {"sco": {c: x["sco"] is not None for c, x in self.cards.items()}}

    # what the tests play
    def do_modem(self, address="00:00:5E:00:53:01", name="Test phone", online=True):
        """The phone's hands-free link is up: oFono's HFP modem for it."""
        path = "/hfp" + dev_path(address)
        props = {"Powered": True, "Online": online, "Lockdown": False, "Emergency": False, "Name": name,
                 "Manufacturer": "Example", "Model": "Stand-in", "Serial": address, "Type": "hfp",
                 "Features": ["net"], "Interfaces": ["org.ofono.Modem", *self.CALLS] if online else ["org.ofono.Modem"]}
        self.modems[path] = {"props": props, "volume": {"Muted": False, "SpeakerVolume": 50, "MicrophoneVolume": 50},
                             "hf": {"Features": ["voice-recognition"], "InbandRinging": True, "VoiceRecognition": False,
                                    "EchoCancelingNoiseReduction": True, "BatteryChargeLevel": 4},
                             "net": {"Status": "registered", "Name": "Example Net", "Strength": 80}}
        self.export(path, {i: {} for i in ("org.ofono.Modem", *self.CALLS)})
        self.signal("/", "org.ofono.Manager", "ModemAdded", "(oa{sv})", (path, self.v(props)))
        card = f"/card_{next(self.card_ids)}"          # oFono's own naming (handsfree-audio.c)
        self.cards[card] = {"modem": path, "sco": None, "busy": False,
                            "props": {"Type": "gateway", "RemoteAddress": address, "LocalAddress": "00:00:5E:00:53:00"}}
        self.export(card, {"org.ofono.HandsfreeAudioCard": {}})
        self.signal("/", "org.ofono.HandsfreeAudioManager", "CardAdded", "(oa{sv})",
                    (card, self.v(self.cards[card]["props"])))
        return {"path": path, "card": card}

    def only_modem(self, modem=None):
        if modem:
            return modem
        if len(self.modems) != 1:
            raise Err("org.ofono.Error.Failed", f"{len(self.modems)} modems: name one")
        return next(iter(self.modems))

    def do_modem_gone(self, modem=None, calls_first=False):
        """The phone's link drops (out of range, Bluetooth off), during a call or not. By default the modem goes with no
        CallRemoved for its calls: the case Godwit has to clear its call list for. calls_first: oFono's tidy order."""
        modem = self.only_modem(modem)
        if "modem_gone" in broken:
            return {}
        for p in [p for p, c in self.calls.items() if c["modem"] == modem]:
            if calls_first:
                self.gone(p, "remote")
            else:
                self.calls.pop(p)
                self.unexport(p)
        for card in [c for c, x in self.cards.items() if x["modem"] == modem]:
            self.sco_down(card, "link")
            del self.cards[card]
            self.unexport(card)
            self.signal("/", "org.ofono.HandsfreeAudioManager", "CardRemoved", "(o)", (card,))
        self.unexport(modem)
        del self.modems[modem]
        self.signal("/", "org.ofono.Manager", "ModemRemoved", "(o)", (modem,))
        return {}

    def do_ring(self, number="+1-555-0101", name="", modem=None):
        """A call comes in: incoming, or waiting when another call is on."""
        modem = self.only_modem(modem)
        if "ring" in broken:
            return {}
        busy = any(c["props"]["State"] in ("active", "held", "dialing", "alerting") for c in self.calls.values()
                   if c["modem"] == modem)
        return {"path": self.new_call(modem, number, name, "waiting" if busy else "incoming")}

    def latest(self, states):
        calls = [p for p, c in self.calls.items() if c["props"]["State"] in states]
        if not calls:
            raise Err("org.ofono.Error.Failed", f"no call in {states}")
        return calls[-1]

    def do_far_alerting(self, call=None):
        self.state(call or self.latest(("dialing",)), "alerting")
        return {}

    def do_far_answer(self, call=None):
        """The person called picks up."""
        self.state(call or self.latest(("dialing", "alerting")), "active")
        return {}

    def do_far_hangup(self, call=None, reason="remote"):
        """The far side ends the call (or gives up ringing); reason "network" when the network drops it."""
        call = call or self.latest(("incoming", "waiting", "dialing", "alerting", "active", "held"))
        if reason not in ("remote", "network"):
            raise Err("org.ivx.test.Error", "reason: remote or network")
        if "far_hangup" not in broken:
            self.gone(call, reason)
        return {}

    def do_dial_unanswered(self, dialled=True, modem=None):
        """The next Dial gets no answer: the phone dialled (dialled) or not. The presenter settles it by asking the
        phone (GetCalls, CallAdded), never by dialling again (PHONE_ENDED_UNCONFIRMED)."""
        self.modems[self.only_modem(modem)]["unanswered"] = dialled
        return {}

    def do_network(self, strength=None, name=None, status=None, battery=None, modem=None):
        """The phone's signal, operator, registration or battery change: oFono tells each (Handsfree's battery 0-5)."""
        m = self.modems[self.only_modem(modem)]
        path = self.only_modem(modem)
        for key, value, iface, part in (("Strength", strength, "org.ofono.NetworkRegistration", "net"),
                                        ("Name", name, "org.ofono.NetworkRegistration", "net"),
                                        ("Status", status, "org.ofono.NetworkRegistration", "net"),
                                        ("BatteryChargeLevel", battery, "org.ofono.Handsfree", "hf")):
            if value is None:
                continue
            m[part][key] = value
            if "network" not in broken:
                self.told(path, iface, key, value)
        return {}

    def do_handset_mute(self, on=True, modem=None):
        """The person mutes on the phone itself: CallVolume tells it."""
        if "handset_mute" in broken:
            return {}
        self.volume(self.only_modem(modem), "Muted", on)
        return {}

    def do_refuse_dial(self, error="org.ofono.Error.Failed", modem=None):
        self.modems[self.only_modem(modem)]["refuse_dial"] = error
        return {}

    def do_calls(self):
        return {"calls": {p: c["props"] for p, c in self.calls.items()}}


# --- obexd ----------------------------------------------------------------------------------------------------------

class Obex(Daemon):
    name = "org.bluez.obex"
    ROOT = "/org/bluez/obex"

    def start(self, books=None):
        self.sessions = {}     # path -> {"dest", "selected"}
        self.serial = itertools.count(1)
        self.refused = {}      # where -> error name: "session", "select", "transfer"
        self.delay = 50        # ms from queued to complete
        self.books = {k: (HERE / "vcards" / f"{k}.vcf").read_text() for k in ("pb", "cch")}
        self.written = []      # every file this stand-in wrote, and where
        self.export(self.ROOT, {"org.bluez.obex.Client1": {}})

    def on_Client1_CreateSession(self, path, dest, args, sender=None):
        target = str(args.get("Target", "")).upper()
        if target != "PBAP":
            raise Err("org.bluez.obex.Error.InvalidArguments", "only PBAP here")
        if "session" in self.refused and "page_refused" not in broken:
            raise Err(self.refused["session"], "the phone refused the phonebook")
        s = f"{self.ROOT}/client/session{next(self.serial)}"
        self.sessions[s] = {"dest": dest, "selected": None}
        self.export(s, {"org.bluez.obex.Session1": {k: typed("org.bluez.obex.Session1", k, v) for k, v in {
            "Source": "00:00:5E:00:53:00", "Destination": dest, "Target": "pbap", "Root": ""}.items()},
            "org.bluez.obex.PhonebookAccess1": {}})
        return s

    def on_Client1_RemoveSession(self, path, session, sender=None):
        if session not in self.sessions:
            raise Err("org.bluez.obex.Error.InvalidArguments")
        del self.sessions[session]
        self.unexport(session)

    def on_PhonebookAccess1_Select(self, path, location, book, sender=None):
        if "select" in self.refused and "page_refused" not in broken:
            raise Err(self.refused["select"], "the phone refused the phonebook")
        if location not in ("int", "internal", "sim1") or book not in ("pb", "cch", "ich", "och", "mch"):
            raise Err("org.bluez.obex.Error.InvalidArguments")
        self.sessions[path]["selected"] = book

    def on_PhonebookAccess1_PullAll(self, path, target, filters, sender=None):
        book = self.sessions[path]["selected"]
        if book is None:
            raise Err("org.bluez.obex.Error.Forbidden", "nothing selected")
        text = self.books.get(book, "")
        if not target:     # obexd then writes into its own cache: the case the presenter must never let happen
            target = str(pathlib.Path(os.environ.get("STANDIN_OBEX_CACHE", "/nonexistent")) / f"{book}-{time.time()}.vcf")
        t = f"{path}/transfer{next(self.serial)}"
        props = {"Status": "queued", "Session": path, "Name": f"telecom/{book}.vcf", "Type": "x-bt/phonebook",
                 "Size": len(text.encode()), "Transferred": 0, "Filename": target}
        self.export(t, {"org.bluez.obex.Transfer1": {k: typed("org.bluez.obex.Transfer1", k, v)
                                                     for k, v in props.items()}})

        def run():
            if t not in self.objects:
                return False
            fail = "transfer" in self.refused and "page_refused" not in broken   # said also while it runs
            self.change(t, "org.bluez.obex.Transfer1", Status="active")
            if fail:
                self.change(t, "org.bluez.obex.Transfer1", Status="error")
                return False
            if "vcard_write" not in broken:
                try:
                    pathlib.Path(target).write_text(text)
                    self.written.append(target)
                except OSError as e:
                    record(iface="org.bluez.obex.Transfer1", member="write:failed", path=t, args=[target, str(e)],
                           sender=None)
                    self.change(t, "org.bluez.obex.Transfer1", Status="error")
                    return False
            self.change(t, "org.bluez.obex.Transfer1", Transferred=len(text.encode()), Status="complete")
            GLib.timeout_add(2000, lambda: (self.unexport(t), False)[1])  # obexd drops a finished transfer's object
            return False

        GLib.timeout_add(self.delay, run)
        return t, {k: typed("org.bluez.obex.Transfer1", k, v) for k, v in props.items()}

    def on_PhonebookAccess1_GetSize(self, path, sender=None):
        return self.books.get(self.sessions[path]["selected"] or "pb", "").count("BEGIN:VCARD")

    def on_Transfer1_Cancel(self, path, sender=None):
        self.change(path, "org.bluez.obex.Transfer1", Status="error")

    # what the tests play
    def do_refuse(self, at="session", error="org.bluez.obex.Error.Forbidden", off=False):
        """The phone refuses the page: at CreateSession, at Select, or the transfer ends in error."""
        if at not in ("session", "select", "transfer"):
            raise Err("org.ivx.test.Error", "at: session, select or transfer")
        if off:
            self.refused.pop(at, None)
        else:
            self.refused[at] = error
        return {}

    def do_slow(self, ms=1000):
        """From queued to complete in this long."""
        self.delay = ms
        return {}

    def do_book(self, book="pb", vcards=""):
        self.books[book] = vcards
        return {}

    def do_written(self):
        return {"written": self.written}


# --- WirePlumber's side of the call's sound (revisor's ruling (a), 27 December 2026) ---------------------------------

class WirePlumber(Daemon):
    """oFono's audio agent, as WirePlumber is in the image: it holds the SCO link. The audio service (ivx-audiod) routes
    the CALL role's sound through it: to the car (the card's Connect, and the agent's socket) or to the handset (the
    socket let go). Here the tests (or the presenter's tests' stand-in of ivx-audiod) ask it by Do {"route": ...}.
    The presenter never calls Card.Connect itself: oFono refuses anyone but the agent, and oFono's log names each caller."""
    name = "org.ivx.test.WirePlumber"
    AGENT = "/org/freedesktop/pipewire/hfp"
    XML = ("org.ofono.HandsfreeAudioAgent", {"methods": {"NewConnection": ("ohy", ""), "Release": ("", "")}})

    def start(self):
        IFACES.setdefault(self.XML[0], self.XML[1])
        self.links = {}      # card -> socket
        self.registered = None
        self.export(self.AGENT, {"org.ofono.HandsfreeAudioAgent": {}})
        self.register()

    def register(self):
        def done(conn, res):
            try:
                conn.call_finish(res)
                self.registered = "yes"
            except GLib.Error as e:
                self.registered = "refused: " + str(e)
                GLib.timeout_add(200, lambda: (self.register(), False)[1])   # oFono not up yet: again, as WirePlumber does
        self.conn.call("org.ofono", "/", "org.ofono.HandsfreeAudioManager", "Register",
                       GLib.Variant("(oay)", (self.AGENT, bytes((1, 2)))), None, Gio.DBusCallFlags.NONE, 3000, None, done)

    def call(self, conn, sender, path, iface, member, params, invocation):
        if iface == "org.ofono.HandsfreeAudioAgent" and member == "NewConnection":
            card, index, codec = params.unpack()
            fds = invocation.get_message().get_unix_fd_list().steal_fds()
            self.links[card] = socket.socket(fileno=fds[index])
            record(iface=iface, member=member, path=card, args=[codec], sender=sender)
            invocation.return_value(None)
            return
        super().call(conn, sender, path, iface, member, params, invocation)

    def do_route(self, to="car", card=None):
        """The audio service's CALL route: "car" connects the card (the agent's right), "handset" lets the link go."""
        if to not in ("car", "handset"):
            raise Err("org.ivx.test.Error", "to: car or handset")
        if to == "handset":
            for c in [card] if card else list(self.links):
                link = self.links.pop(c, None)
                if link:
                    link.close()
            return {}
        def connect(c):
            def done(conn, res):
                try:
                    conn.call_finish(res)
                    result = "connected"
                except GLib.Error as e:
                    result = "refused: " + (Gio.DBusError.get_remote_error(e) or str(e))
                record(iface="org.ivx.test.WirePlumber", member="route:car", path=c, args=[result], sender=None)
            self.conn.call("org.ofono", c, "org.ofono.HandsfreeAudioCard", "Connect", None, None,
                           Gio.DBusCallFlags.NONE, 5000, None, done)

        def cards(conn, res):    # asynchronous throughout: oFono may be served by this same process and loop
            try:
                for c, _ in conn.call_finish(res).unpack()[0]:
                    connect(c)
            except GLib.Error as e:
                record(iface="org.ivx.test.WirePlumber", member="route:car", path="", args=["no cards: " + str(e)],
                       sender=None)
        if card:
            connect(card)
        else:
            self.conn.call("org.ofono", "/", "org.ofono.HandsfreeAudioManager", "GetCards", None, None,
                           Gio.DBusCallFlags.NONE, 3000, None, cards)
        return {"asked": True}

    def do_agent(self):
        return {"registered": self.registered, "links": sorted(self.links)}


DAEMONS = {"bluez": Bluez, "ofono": Ofono, "obex": Obex, "wireplumber": WirePlumber}


def main():
    a = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    a.add_argument("--address", required=True, help="the private bus (privbus.py); never the system bus")
    a.add_argument("--serve", default="bluez,ofono,obex")
    a.add_argument("--after", type=float, default=0, help="own the names this many seconds late (a daemon comes late)")
    a.add_argument("--break", dest="breaks", action="append", default=[], choices=sorted(BREAKS))
    a.add_argument("--settling", type=int, default=0, help="refuse each daemon's first calls this often (it still settles)")
    o = a.parse_args()
    if "guard" in o.breaks:
        sys.exit(0)    # the control of the guard: as if it had gone on, and it never connects anywhere
    if "/run/dbus/system_bus_socket" in o.address or o.address == os.environ.get("DBUS_SESSION_BUS_ADDRESS"):
        sys.exit("standin: not on the system bus nor the person's session bus: give a private bus (privbus.py)")
    broken.update(o.breaks)
    global settling
    settling = o.settling
    loop = GLib.MainLoop()
    daemons = [DAEMONS[n](o.address) for n in o.serve.split(",") if n]

    def begin():
        for d in daemons:
            d.up()
        print("ready " + " ".join(d.name for d in daemons), flush=True)
        return False

    print("started", flush=True)    # before its names are owned: a test of a late daemon reads this line first
    GLib.timeout_add(0 if "after" in broken else int(o.after * 1000), begin)
    GLib.unix_signal_add(GLib.PRIORITY_DEFAULT, 15, lambda: (loop.quit(), False)[1])
    loop.run()


if __name__ == "__main__":
    main()
