import IVX.Catalog
import QtQml

// From two thirds of the screen on, and over the whole width the same view wider (v0.1 section 3, IVX-IMP-003 v0.2 section 7).
// Left: Recents, Contacts, the number pad. Right: the call, or the chosen contact's numbers. The phones, pairing one, which is used and
// forgetting one, are the node of its menu that Settings opens (view.configure: "phones"), in the same two places.
// Contacts and recent calls are asked a page at a time and kept by nobody (SEC-P08). While driving: no new number typed, no
// search typed, no paging through the whole book, no pairing (v0.1 rule 5, the one conditions table).
Content {
    id: full
    readonly property Talk talk: Talk { model: full.model }
    readonly property bool typing: full.model.typing ?? false
    readonly property bool phones: full.model.view === "phones"
    property string chosen: "recents"
    readonly property string tab: phones ? "phones" : chosen
    property var rows: []             // the page shown on the left
    property int total: 0
    property int from: 0
    property string query: ""
    property var contact: null        // the chosen contact, from the page
    property string picked: ""        // of the phones
    readonly property var device: talk.device(picked)
    property bool tones: false
    property string typed: ""

    function load() {
        rows = []
        total = 0
        if (!talk.connected) return
        const then = (came, reply) => { if (came && reply.done) { full.rows = reply.rows; full.total = reply.total } }
        if (tab === "recents" && talk.state.history === "ready") talk.ask("recents", {from: from, count: 10}, then)
        if (tab === "contacts" && talk.state.contacts === "ready") talk.ask("contacts", {query: query, from: from, count: 10}, then)
    }
    onTabChanged: { from = 0; contact = null; load() }
    onQueryChanged: { from = 0; load() }
    onFromChanged: load()
    property Connections watch: Connections {
        target: full.talk
        function onIdleChanged() { full.load() }
        function onConnectedChanged() { full.load() }
    }
    Component.onCompleted: load()

    line: talk.connected ? [talk.phone, talk.state.carrier, talk.bars(talk.state.signal), talk.charge(talk.state.battery)].filter(w => w).join(" · ")
                         : qsTr("No phone")

    Beside {
        share: 0.45
        first: [
            Choice {
                objectName: "phone.tab"
                visible: !full.phones && (full.talk.connected || (full.talk.state.devices ?? []).length > 0)
                options: [{key: "recents", text: qsTr("Recents")}, {key: "contacts", text: qsTr("Contacts")},
                          {key: "pad", text: qsTr("Number pad")}]
                value: full.tab
                onChosen: key => full.chosen = key
            },
            Field {
                objectName: "phone.search"
                visible: full.tab === "contacts" && full.talk.connected
                hint: full.typing ? qsTr("Search by name or number") : qsTr("Search while parked")
                allowed: full.typing
                onChanged: value => full.query = value
            },
            List {
                objectName: "phone.rows"
                visible: (full.tab === "recents" || full.tab === "contacts") && full.rows.length > 0
                items: full.tab === "recents" ? full.talk.recentItems(full.rows)
                     : full.rows.map((c, i) => ({key: String(i), name: c.name, words: c.numbers.length ? c.numbers[0].label + " · " + c.numbers[0].number : "",
                                                on: full.contact !== null && full.contact.contact === c.contact}))
                onChosen: key => {
                    if (full.tab === "recents") full.talk.ask("dial", {number: full.rows[Number(key)].number})
                    else full.contact = full.rows[Number(key)]
                }
            },
            Empty {
                visible: full.talk.connected && (full.tab === "recents" || full.tab === "contacts") && full.rows.length === 0
                text: !full.talk.connected ? qsTr("No phone")
                    : full.talk.state[full.tab === "recents" ? "history" : "contacts"] === "refused" ? qsTr("The phone keeps this to itself")
                    : full.talk.state[full.tab === "recents" ? "history" : "contacts"] === "not_offered" ? qsTr("The phone does not give this")
                    : qsTr("Nothing here")
            },
            Controls {
                visible: (full.tab === "recents" || full.tab === "contacts") && full.total > 10
                Button { objectName: "phone.earlier"; text: qsTr("Earlier"); ghost: true; enabled: full.from > 0; onPressed: full.from = Math.max(0, full.from - 10) }
                Button { objectName: "phone.later"; text: qsTr("More"); ghost: true; enabled: full.typing && full.from + 10 < full.total; onPressed: full.from += 10 }
            },
            Row {
                visible: full.tab === "pad"
                label: qsTr("Number")
                Field {
                    objectName: "phone.number"
                    kind: "number"
                    allowed: full.typing
                    hint: full.typing ? qsTr("Type a number") : qsTr("While parked")
                    onChanged: value => full.typed = value
                }
                Button { objectName: "phone.call"; text: qsTr("Call"); enabled: full.talk.available && full.talk.connected && full.typed !== ""; onPressed: full.talk.ask("dial", {number: full.typed}); icon: "handset" }
            },
            List {
                objectName: "phone.phones"
                visible: full.phones && (full.talk.state.devices ?? []).length > 0
                items: (full.talk.state.devices ?? []).map(d => ({key: d.device, name: d.label, on: d.selected,
                                                                  words: d.connected ? qsTr("Connected") : qsTr("Paired")}))
                onChosen: key => full.picked = key
            },
            Empty { visible: full.phones && (full.talk.state.devices ?? []).length === 0; text: qsTr("No paired phone") }
        ]

        Trouble { visible: full.talk.trouble !== ""; text: full.talk.trouble }
        // No phone: what a phone needs
        Heading { visible: !full.phones && !full.talk.connected && full.talk.pending === null; text: qsTr("No phone") }
        Text { objectName: "phone.where"; visible: !full.phones && !full.talk.connected && full.talk.pending === null; text: full.talk.where }
        Text {
            visible: full.phones && (full.talk.state.devices ?? []).length === 0 && full.talk.pairing !== "open"
            text: full.talk.parked ? qsTr("Pair a phone: the car becomes visible to it for two minutes.")
                                   : qsTr("A phone is paired while the car is parked.")
        }

        // A ring
        Heading { objectName: "phone.ringing"; visible: full.talk.ringing !== null; text: full.talk.who(full.talk.ringing) }
        Text {
            visible: full.talk.ringing !== null
            text: full.talk.ringing && full.talk.ringing.name ? qsTr("%1 · calling you").arg(full.talk.ringing.number) : qsTr("Calling you")
        }
        Controls {
            visible: full.talk.ringing !== null
            Button { objectName: "phone.answer"; text: qsTr("Answer"); enabled: full.talk.available; onPressed: full.talk.ask("answer", {call: full.talk.ringing.call}); icon: "handset" }
            Button { objectName: "phone.decline"; text: qsTr("Decline"); ghost: true; enabled: full.talk.available; onPressed: full.talk.ask("decline", {call: full.talk.ringing.call}); icon: "hang_up" }
        }
        Note { visible: full.talk.ringing !== null; text: qsTr("Press the dial to answer.") }
        Row {
            visible: full.talk.waiting !== null
            label: qsTr("%1 is waiting").arg(full.talk.who(full.talk.waiting))
            Button { objectName: "phone.waiting.answer"; text: qsTr("Answer"); onPressed: full.talk.ask("answer", {call: full.talk.waiting.call}); icon: "handset" }
            Button { objectName: "phone.waiting.decline"; text: qsTr("Decline"); ghost: true; onPressed: full.talk.ask("decline", {call: full.talk.waiting.call}); icon: "hang_up" }
        }

        // A call
        Heading { objectName: "phone.who"; visible: full.talk.ringing === null && full.talk.current !== null; text: full.talk.who(full.talk.current) }
        Text { objectName: "phone.status"; visible: full.talk.ringing === null && full.talk.current !== null; text: full.talk.status(full.talk.current) }
        Controls {
            visible: full.talk.ringing === null && full.talk.current !== null
            Button { objectName: "phone.end"; text: qsTr("End"); enabled: full.talk.available; onPressed: full.talk.ask("hang_up", {call: full.talk.current.call}); icon: "hang_up" }
            Button {
                objectName: "phone.mute"
                text: full.talk.state.muted ? qsTr("Unmute") : qsTr("Mute")
                icon: full.talk.state.muted ? "microphone_off" : "microphone"
                ghost: true
                enabled: full.talk.available && full.talk.current !== null && full.talk.current.state === "active"
                onPressed: full.talk.ask("mute", {on: !full.talk.state.muted})
            }
            Button {
                objectName: "phone.hold"
                text: full.talk.current && full.talk.current.state === "held" ? qsTr("Resume") : qsTr("Hold")
                ghost: true
                enabled: full.talk.available && full.talk.current !== null && (full.talk.current.state === "active" || full.talk.current.state === "held")
                onPressed: full.talk.ask("hold", {call: full.talk.current.call})
            }
        }
        // Controls do not wrap: the second row of a call's buttons
        Controls {
            visible: full.talk.ringing === null && full.talk.current !== null
            Button {
                objectName: "phone.tones"
                text: qsTr("Keypad")
                icon: "keypad"
                ghost: true
                enabled: full.talk.current !== null && full.talk.current.state === "active"
                onPressed: full.tones = !full.tones
            }
            Button {
                objectName: "phone.handset"
                text: full.talk.current && full.talk.current.sound === "handset" ? qsTr("To the car") : qsTr("To the phone")
                ghost: true
                enabled: full.talk.available
                onPressed: full.talk.ask("sound_to", {to: full.talk.current.sound === "handset" ? "car" : "handset"})
            }
        }
        Field {
            objectName: "phone.tones.field"
            visible: full.tones && full.talk.current !== null && full.talk.current.state === "active"
            kind: "number"
            hint: qsTr("Tones")
            onChanged: value => full.talk.ask("tones", {call: full.talk.current.call, digits: value})
        }
        Heading { visible: full.talk.ended !== null; text: full.talk.who(full.talk.ended) }
        Text { visible: full.talk.ended !== null; text: full.talk.status(full.talk.ended) }

        // A phone asks to pair: both screens show the six digits. Nothing but a call stands over it, so that Pair and No are seen
        // without scrolling, whichever page is open
        Heading { visible: full.talk.pending !== null; text: qsTr("Pair with %1?").arg(full.talk.pending ? full.talk.pending.label : "") }
        Heading { objectName: "phone.code"; visible: full.talk.pending !== null; text: full.talk.state.code ?? "" }
        Text { visible: full.talk.pending !== null; text: qsTr("The same six digits are on the phone.") }
        Controls {
            visible: full.talk.pending !== null
            Button { objectName: "phone.pair.yes"; text: qsTr("Pair"); onPressed: full.talk.ask("pairing_confirm", {device: full.talk.pending.device, yes: true}) }
            Button { objectName: "phone.pair.no"; text: qsTr("No"); ghost: true; onPressed: full.talk.ask("pairing_confirm", {device: full.talk.pending.device, yes: false}) }
        }

        // No call: the chosen contact's numbers
        Heading { objectName: "phone.contact"; visible: full.talk.idle && full.talk.pending === null && full.tab === "contacts" && full.contact !== null; text: full.contact ? full.contact.name : "" }
        List {
            objectName: "phone.numbers"
            visible: full.talk.idle && full.talk.pending === null && full.tab === "contacts" && full.contact !== null
            items: full.contact ? full.contact.numbers.map((n, i) => ({key: String(i), name: n.number, words: n.label})) : []
            onChosen: key => full.talk.ask("dial", {contact: "", number: full.contact.numbers[Number(key)].number})
        }

        // The phones: the chosen one, and pairing (only parked); not while one asks to pair
        Heading {
            visible: full.phones && full.device !== null && full.talk.pending === null && full.talk.ringing === null && full.talk.current === null
            text: full.device?.label ?? ""
        }
        Controls {
            visible: full.phones && full.device !== null && full.talk.pending === null && full.talk.ringing === null && full.talk.current === null
            Button { objectName: "phone.select"; visible: !(full.device?.selected ?? true); text: qsTr("Use for calls"); enabled: full.talk.available; onPressed: full.talk.ask("select", {device: full.device.device}) }
            Button { objectName: "phone.forget"; text: qsTr("Forget"); ghost: true; enabled: full.talk.available; onPressed: { full.talk.ask("forget", {device: full.device.device}); full.picked = "" } }
        }
        Text {
            visible: full.phones && full.talk.pairing === "open"
            text: qsTr("The car is visible. On the phone, choose it in Bluetooth.")
        }
        Button {
            objectName: "phone.pair"
            visible: full.phones && full.talk.pairing !== "open" && full.talk.pending === null && full.talk.current === null
            text: full.talk.parked ? qsTr("Pair a phone") : qsTr("Pair a phone while parked")
            enabled: full.talk.available && full.talk.parked
            onPressed: full.talk.ask("pairing_open", {seconds: 120})
        }

        // Idle and nothing chosen: the phone itself
        Heading { visible: full.talk.idle && full.talk.pending === null && full.tab !== "phones" && !(full.tab === "contacts" && full.contact !== null); text: full.talk.phone }
        Note {
            visible: full.talk.idle && full.talk.pending === null && full.tab !== "phones" && !(full.tab === "contacts" && full.contact !== null)
            text: full.tab === "contacts" ? qsTr("Choose a contact to see their numbers.") : qsTr("Choose a call to call back.")
        }
    }
}
