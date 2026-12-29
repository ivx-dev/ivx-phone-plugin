import IVX.Catalog
import QtQml

// In a third of the screen: the one thing that a person does now, large (v0.1 section 3, IVX-IMP-003 v0.2 section 7). A ring:
// who, Answer and Decline, and the dial's press. A call: who, the time, End, Mute, the tones, the sound to the handset. Idle: the
// last five calls as large rows and one key to the number pad. No phone: where one is paired. The phones, pairing one, which is used and
// forgetting one, are the node of its menu that Settings opens (view.configure: "phones"). Full.qml takes its place
// from two thirds of the screen on; what is chosen is in the presenter's state, not here.
Content {
    id: simple
    readonly property Talk talk: Talk { model: simple.model }
    readonly property bool phones: simple.model.view === "phones"
    property string picked: ""        // of the phones
    readonly property var device: talk.device(picked)
    property bool pad: false          // the number pad, or the tones' pad in a call
    property var recent: []           // a page of the phone's recent calls, asked again when it changes; kept by nobody
    property string typed: ""         // the number typed on the pad, once the typing has ended

    function refresh() {
        if (!talk.idle || talk.state.history !== "ready") return (recent = [])
        talk.ask("recents", {from: 0, count: 5}, (came, reply) => { if (came && reply.done) simple.recent = reply.rows })
    }
    property Connections watch: Connections {
        target: simple.talk
        function onIdleChanged() { simple.refresh() }
    }
    Component.onCompleted: refresh()

    line: talk.connected ? talk.phone : ""

    Trouble { visible: talk.trouble !== ""; text: talk.trouble }

    // No phone: where one is paired
    Heading { visible: !simple.phones && !talk.connected && talk.pending === null; text: qsTr("No phone") }
    Text { objectName: "phone.where"; visible: !simple.phones && !talk.connected && talk.pending === null; text: talk.where }

    // A phone asks to pair: both screens show the six digits
    Heading { visible: talk.pending !== null; text: qsTr("Pair with %1?").arg(talk.pending ? talk.pending.label : "") }
    Heading { objectName: "phone.code"; visible: talk.pending !== null; text: talk.state.code ?? "" }
    Text { visible: talk.pending !== null; text: qsTr("The same six digits are on the phone.") }
    Controls {
        visible: talk.pending !== null
        Button { objectName: "phone.pair.yes"; text: qsTr("Pair"); onPressed: talk.ask("pairing_confirm", {device: talk.pending.device, yes: true}) }
        Button { objectName: "phone.pair.no"; text: qsTr("No"); ghost: true; onPressed: talk.ask("pairing_confirm", {device: talk.pending.device, yes: false}) }
    }

    // A ring
    Heading { objectName: "phone.ringing"; visible: talk.ringing !== null; text: talk.who(talk.ringing) }
    Text {
        visible: talk.ringing !== null
        text: talk.ringing && talk.ringing.name ? qsTr("%1 · calling you").arg(talk.ringing.number) : qsTr("Calling you")
    }
    Controls {
        visible: talk.ringing !== null
        Button { objectName: "phone.answer"; text: qsTr("Answer"); enabled: talk.available; onPressed: talk.ask("answer", {call: talk.ringing.call}); icon: "handset" }
        Button { objectName: "phone.decline"; text: qsTr("Decline"); ghost: true; enabled: talk.available; onPressed: talk.ask("decline", {call: talk.ringing.call}); icon: "hang_up" }
    }
    Note { visible: talk.ringing !== null; text: qsTr("Press the dial to answer.") }

    // A second call while one stands: Answer holds the first
    Row {
        visible: talk.waiting !== null
        label: qsTr("%1 is waiting").arg(talk.who(talk.waiting))
        Button { objectName: "phone.waiting.answer"; text: qsTr("Answer"); onPressed: talk.ask("answer", {call: talk.waiting.call}); icon: "handset" }
        Button { objectName: "phone.waiting.decline"; text: qsTr("Decline"); ghost: true; onPressed: talk.ask("decline", {call: talk.waiting.call}); icon: "hang_up" }
    }

    // A call
    Heading { objectName: "phone.who"; visible: talk.ringing === null && talk.current !== null; text: talk.who(talk.current) }
    Text { objectName: "phone.status"; visible: talk.ringing === null && talk.current !== null; text: talk.status(talk.current) }
    Controls {
        visible: talk.ringing === null && talk.current !== null
        Button { objectName: "phone.end"; text: qsTr("End"); enabled: talk.available; onPressed: talk.ask("hang_up", {call: talk.current.call}); icon: "hang_up" }
        Button {
            objectName: "phone.mute"
            text: talk.state.muted ? qsTr("Unmute") : qsTr("Mute")
            icon: talk.state.muted ? "microphone_off" : "microphone"
            ghost: true
            enabled: talk.available && talk.current !== null && talk.current.state === "active"
            onPressed: talk.ask("mute", {on: !talk.state.muted})
        }
    }
    // Controls do not wrap: the second row of a call's buttons
    Controls {
        visible: talk.ringing === null && talk.current !== null
        Button {
            objectName: "phone.tones"
            text: qsTr("Keypad")
            icon: "keypad"
            ghost: true
            enabled: talk.current !== null && talk.current.state === "active"
            onPressed: simple.pad = !simple.pad
        }
        Button {
            objectName: "phone.handset"
            text: talk.current && talk.current.sound === "handset" ? qsTr("To the car") : qsTr("To the phone")
            ghost: true
            enabled: talk.available
            onPressed: talk.ask("sound_to", {to: talk.current.sound === "handset" ? "car" : "handset"})
        }
    }
    // The tones' pad inside a call stays while driving (v0.1 rule 5)
    Field {
        objectName: "phone.tones.field"
        visible: simple.pad && talk.current !== null && talk.current.state === "active"
        kind: "number"
        hint: qsTr("Tones")
        onChanged: value => talk.ask("tones", {call: talk.current.call, digits: value})
    }

    // A call that has just ended
    Heading { visible: talk.ended !== null; text: talk.who(talk.ended) }
    Text { visible: talk.ended !== null; text: talk.status(talk.ended) }

    // The phones: the chosen one is used or forgotten, and pairing (only parked)
    List {
        objectName: "phone.phones"
        visible: simple.phones && talk.pending === null && (talk.state.devices ?? []).length > 0
        items: (talk.state.devices ?? []).map(d => ({key: d.device, name: d.label, on: d.selected,
                                                     words: d.connected ? qsTr("Connected") : qsTr("Paired")}))
        onChosen: key => simple.picked = key
    }
    Heading {
        visible: simple.phones && simple.device !== null && talk.pending === null && talk.ringing === null && talk.current === null
        text: simple.device?.label ?? ""
    }
    Controls {
        visible: simple.phones && simple.device !== null && talk.pending === null && talk.ringing === null && talk.current === null
        Button { objectName: "phone.select"; visible: !(simple.device?.selected ?? true); text: qsTr("Use for calls"); enabled: talk.available; onPressed: talk.ask("select", {device: simple.device.device}) }
        Button { objectName: "phone.forget"; text: qsTr("Forget"); ghost: true; enabled: talk.available; onPressed: { talk.ask("forget", {device: simple.device.device}); simple.picked = "" } }
    }
    Empty { visible: simple.phones && (talk.state.devices ?? []).length === 0; text: qsTr("No paired phone") }
    Text { visible: simple.phones && talk.pairing === "open"; text: qsTr("The car is visible. On the phone, choose it in Bluetooth.") }
    Button {
        objectName: "phone.pair"
        visible: simple.phones && talk.pairing !== "open" && talk.pending === null && talk.current === null
        text: talk.parked ? qsTr("Pair a phone") : qsTr("Pair a phone while parked")
        enabled: talk.available && talk.parked
        onPressed: talk.ask("pairing_open", {seconds: 120})
    }

    // Idle: the last five calls, large, and the number pad
    Button {
        objectName: "phone.pad"
        visible: !simple.phones && talk.idle && !simple.pad && talk.state.history === "ready"
        text: qsTr("Number pad")
        icon: "keypad"
        ghost: true
        onPressed: simple.pad = true
    }

    List {
        objectName: "phone.recent"
        visible: !simple.phones && talk.idle && simple.recent.length > 0
        items: talk.recentItems(simple.recent)
        onChosen: key => talk.ask("dial", {number: simple.recent[Number(key)].number})
    }
    Empty { visible: !simple.phones && talk.idle && simple.recent.length === 0; text: talk.state.history === "refused" ? qsTr("The phone keeps its calls to itself") : qsTr("No recent calls") }
    // A new number is typed only while parked (v0.1 rule 5)
    Row {
        visible: !simple.phones && talk.idle && simple.pad
        label: qsTr("Number")
        Field {
            id: number
            objectName: "phone.number"
            kind: "number"
            allowed: simple.model.typing ?? false
            hint: allowed ? qsTr("Type a number") : qsTr("While parked")
            onChanged: value => simple.typed = value
        }
        Button {
            objectName: "phone.call"
            text: qsTr("Call")
            icon: "handset"
            enabled: talk.available && simple.typed !== ""
            onPressed: talk.ask("dial", {number: simple.typed})
        }
    }
}
