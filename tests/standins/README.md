# Stand-ins of BlueZ, oFono and obexd, for the phone presenter's unit tests

For IVX M4 (IVX-IMP-003 v0.2, step 3): the phone presenter `system.phone` speaks D-Bus to BlueZ, oFono and obexd.
Its unit tests run it against these stand-ins on a **private bus**: `dbus-daemon` with a configuration of its own, on a
socket in the test's folder. Never the system bus (the stand-in refuses it), never the person's session bus.

A scratch tree until `ivx-dev/ivx-phone-plugin` exists; then it moves there under `tests/standins/`.

| File | What |
|---|---|
| `standins/privbus.py` | the private bus: `PrivateBus(folder)`, or `python3 privbus.py DIR` (prints its address) |
| `standins/standin.py` | the three daemons: `--address ADDR --serve bluez,ofono,obex [--after S] [--settling N] [--break CASE]` |
| `standins/vcards/` | a phonebook and recent calls, made up: invented names, `+1-555-01xx` (two Adas, for a choice) |
| `tests/test_standins.py` | the stand-ins' own tests: each case below played and seen from a client |
| `tests/controls.py` | each test with the behaviour it checks turned off (`--break`) must fail |

They need the system's `python3` with `python3-gi` (GDBus) and `dbus-daemon`, as Ubuntu and the AGL image have them:
nothing is fetched. GDBus serves several interfaces at one path (oFono's modem has five, each with its own
`GetProperties`), which dbus-python cannot.

## What they answer

| Daemon (name) | Objects and interfaces |
|---|---|
| BlueZ (`org.bluez`) | `/` ObjectManager; `/org/bluez` AgentManager1, ProfileManager1; `/org/bluez/hci0` Adapter1 (class 0x200420); devices `…/dev_00_00_5E_00_53_xx` Device1; D-Bus Properties with PropertiesChanged |
| oFono (`org.ofono`) | `/` Manager and HandsfreeAudioManager; cards `/card_N` HandsfreeAudioCard (type `gateway`); the HFP modem `/hfp/org/bluez/hci0/dev_…` with Modem, VoiceCallManager, CallVolume, Handsfree, NetworkRegistration; calls `…/voicecallNN` VoiceCall; oFono's own GetProperties and PropertyChanged |
| WirePlumber (`org.ivx.test.WirePlumber`, `--serve …,wireplumber`) | oFono's audio agent, as in the image: it Registers, holds the SCO link, and carries out the audio service's CALL route: `{"route": {"to": "car"}}` (the card's Connect) or `"handset"` (the link let go); `{"agent": {}}` tells its state |
| obexd (`org.bluez.obex`) | `/org/bluez/obex` Client1; sessions with Session1 and PhonebookAccess1; transfers with Transfer1 (queued, active, complete or error) |

## Playing a case

Each daemon has `/org/ivx/test/Standin`, interface `org.ivx.test.Standin`: `Do(s json) -> s json`, `Log() -> s json`
(every call it was given, in order, with its arguments and sender; and what came of the calls it made itself),
`Clear()`. From a shell: `busctl --address=ADDR call org.ofono /org/ivx/test/Standin org.ivx.test.Standin Do s '{"ring":{}}'`.

| Godwit's case | Played by |
|---|---|
| the bus not up yet | the test starts the presenter before `PrivateBus.start()` |
| a daemon that still settles | `--settling N`: its first calls (`RegisterAgent`, `GetManagedObjects`, `GetModems`) are answered `UnknownObject` N times each, counted and not timed |
| a daemon that comes late | `--after SECONDS`: the names are owned that late (it prints `started`, then `ready`) |
| a ring, a call waiting | oFono `{"ring": {"number", "name"}}`: incoming, or waiting when another call is on |
| an answer | the presenter's `VoiceCall.Answer`: active, with StartTime |
| dial, alerting, answered | the presenter's `Dial`, then `{"far_alerting": {}}`, `{"far_answer": {}}`; a second Dial while one is dialled is refused, and `Log` counts each Dial |
| decline and hang up | both are oFono's `VoiceCall.Hangup` (reason `local`); `Log` names the call each was asked of |
| a hang-up by the far side | `{"far_hangup": {}}`: DisconnectReason `remote`, CallRemoved |
| the modem gone during a call | `{"modem_gone": {}}`: ModemRemoved with NO CallRemoved (the presenter clears its calls); `calls_first: true` for oFono's tidy order |
| the phone's own mute | `{"handset_mute": {"on": true}}`: CallVolume's PropertyChanged |
| no mute from the hands-free driver | `CallVolume.SetProperty("Muted", …)` answers `org.ofono.Error.NotImplemented`, as oFono 2.19 does for every phone (`drivers/hfpmodem/call-volume.c`: `.mute = NULL`) |
| a call the network drops | `{"far_hangup": {"reason": "network"}}`: DisconnectReason `network` (PHONE_ENDED_NETWORK) |
| a Dial never answered | `{"dial_unanswered": {"dialled": true}}`: the next Dial gets no reply; the phone dialled (or not). Settled by asking the phone, GetCalls, never by dialling again (PHONE_ENDED_UNCONFIRMED) |
| the sound in the car (CAR) | the audio agent (WirePlumber's in the image; a test plays it) Registers with codecs (CVSD mandatory, mSBC), then `HandsfreeAudioCard.Connect`: the agent's NewConnection gets the SCO link's socket and the codec |
| the sound to the handset (HANDSET) | the agent closes its socket (oFono has no Disconnect), or the person moves it on the phone: `{"sound_to_handset": {}}` drops the link and the agent's end reads its end; `{"sco": {}}` tells each card's link |
| who moves the sound (revisor's ruling (a)) | the presenter asks the audio service, never `Card.Connect` itself; oFono's `Log` names every caller of Connect, so a presenter's test sees that only WirePlumber connected (and a presenter that tries is refused NotAllowed, and logged) |
| Connect refused | with no call standing (`Failed`, the phone refuses), from anyone but the agent (`NotAllowed`, oFono 2.19), with no agent (`NotAvailable`); a second agent `InUse` |
| signal, operator, battery | `{"network": {"strength", "name", "status", "battery"}}`: NetworkRegistration's and Handsfree's PropertyChanged |
| a dial refused | `{"refuse_dial": {"error": "org.ofono.Error.Failed"}}` |
| a phone in range, paired, connected | BlueZ `{"phone": {"address", "alias", "paired", "connected", "trusted"}}`, `{"connect": {"on"}}`, `{"refuse_connect": {}}` (page timeout) |
| a pairing from the phone | `{"pair_from_phone": {"passkey"}}`: RequestConfirmation to the registered agent; its Yes pairs and connects |
| a pairing cancelled | `{"cancel_pairing": {}}`: the agent is told Cancel; a late Yes changes nothing; `{"pairing": {}}` tells the result |
| a profile's connection (M5's RegisterProfile) | `{"profile_connection": {"uuid"}}`: the profile's NewConnection gets one end of a socket pair; `{"profile_says": {}}` reads the other |
| contacts and recents | obexd: CreateSession (PBAP), Select (`int`, `pb`/`cch`), PullAll writes the book to the target the presenter gives, and nowhere else; `{"written": {}}` lists every file it wrote. An empty target would go to obexd's own cache: the case the presenter must never cause |
| a page refused | `{"refuse": {"at": "session" or "select" or "transfer"}}`: Forbidden, or the transfer ends in error and nothing is written |

`{"state": {}}` on any daemon gives its objects and properties.

## Tests

    /usr/bin/python3 -I tests/test_standins.py -v       # 22 tests
    /usr/bin/python3 -I tests/controls.py               # each one with its behaviour broken must fail
    bazel test //:standins_test //:standins_controls_test

Made up throughout: numbers `+1-555-01xx`, invented names, Bluetooth addresses of the `00:00:5E:00:53:xx`
documentation block. The daemons' behaviour follows TrailCurrentGodwit's telephony (`hmi/src/ofono.cpp`, `bluez.cpp`,
`phonebook.cpp` at `c63285a`, MIT), read, not copied: no line of it is here.
