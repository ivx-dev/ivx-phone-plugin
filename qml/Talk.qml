import QtQml

// What the three roots (Card, Simple, Full) read of the presenter's state, in words, and how they ask it. Nothing is kept here
// that a change of size would lose: the calls, the devices and the pairing are the state; a page of contacts or recent calls is
// asked again. A deed is shown when the phone's state says so, never when it is asked (v0.1 section 3, rule 1).
QtObject {
    id: talk
    required property QtObject model

    readonly property var state: model.state ?? ({})
    readonly property bool available: model.available ?? false
    readonly property var calls: state.list ?? []           // the calls; `active` is Core's: something goes on
    readonly property string phone: state.phone ?? ""          // the selected phone's label, when it is connected
    readonly property bool connected: phone !== ""
    readonly property bool parked: state.parked ?? false
    readonly property string pairing: state.pairing ?? ""
    // The phone that asks to pair: the presenter lists it after the paired ones while the six digits are shown
    readonly property var pending: pairing === "confirm" && (state.devices ?? []).length ? state.devices[state.devices.length - 1] : null

    readonly property var ringing: calls.find(c => c.state === "incoming") ?? null
    readonly property var waiting: calls.find(c => c.state === "waiting") ?? null
    // The call that stands: active first, then held, then one being dialled or ringing at the other side
    readonly property var current: calls.find(c => c.state === "active") ?? calls.find(c => c.state === "held")
                                   ?? calls.find(c => c.state === "dialling" || c.state === "alerting") ?? null
    readonly property var ended: (!ringing && !current) ? calls.find(c => c.state === "ended") ?? null : null
    readonly property bool idle: connected && !ringing && !current && !ended

    // Of the phones the one that was picked, else the one in use, which a list does not let anybody press
    function device(picked) {
        const all = state.devices ?? []
        return all.find(d => d.device === picked) ?? all.find(d => d.selected) ?? null
    }

    // No phone is connected: where the phones are
    readonly property string where: (state.devices ?? []).length ? qsTr("None of your phones is connected. They are in Settings, Plugins, Phone.")
                                                                 : qsTr("Pair one in Settings, Plugins, Phone.")

    // What went wrong with the last thing asked, in one line; gone with the next one.
    property string trouble: ""

    // The seconds of an active call go on between the presenter's tellings.
    property double now: Date.now()
    property Timer clock: Timer { interval: 1000; repeat: true; running: talk.current !== null; onTriggered: talk.now = Date.now() }

    function who(c) { return c ? (c.name || c.number || qsTr("Unknown number")) : "" }
    function initials(c) {
        const words = (c && c.name ? c.name : "").split(" ").filter(w => w.length)
        return words.length ? words.slice(0, 2).map(w => w[0].toUpperCase()).join("") : "#"
    }
    function seconds(c) { return Math.max(0, c.since_s + Math.floor((now - (state.told_ms ?? now)) / 1000)) }
    function time(c) {
        const s = seconds(c), m = Math.floor(s / 60), h = Math.floor(m / 60)
        const two = n => (n < 10 ? "0" : "") + n
        return (h ? h + ":" + two(m % 60) : m) + ":" + two(s % 60)
    }
    function status(c) {
        if (!c) return ""
        switch (c.state) {
        case "dialling": return qsTr("Calling %1").arg(c.number)
        case "alerting": return qsTr("Ringing at the other end")
        case "incoming": return qsTr("Calling you")
        case "waiting": return qsTr("Waiting")
        case "held": return qsTr("On hold")
        case "active": return state.muted ? qsTr("%1 · Mic muted").arg(time(c)) : time(c)
        case "ended": return endedWords(c.ended)
        }
        return ""
    }
    function endedWords(why) {
        switch (why) {
        case "remote": return qsTr("They hung up")
        case "network": return qsTr("The network ended the call")
        case "link": return qsTr("The phone's link was lost")
        case "unconfirmed": return qsTr("The phone did not confirm the call")
        case "refused": return qsTr("The phone refused the call")
        }
        return qsTr("Call ended")
    }
    function bars(n) { return n === undefined ? "" : qsTr("Signal %1 of 5").arg(n) }
    function charge(n) { return n === undefined ? "" : qsTr("Battery %1 of 5").arg(n) }
    function ago(s) {
        if (s < 60) return qsTr("now")
        if (s < 3600) return qsTr("%1 min").arg(Math.floor(s / 60))
        if (s < 86400) return qsTr("%1 h").arg(Math.floor(s / 3600))
        return qsTr("%1 d").arg(Math.floor(s / 86400))
    }
    function recentItems(rows) {
        return rows.map((r, i) => ({key: String(i), name: r.name || r.number,
                                    words: r.missed ? qsTr("Missed") : r.direction === "out" ? qsTr("Called") : qsTr("Answered"),
                                    time: ago(r.ago_s), warn: r.missed}))
    }

    // An operation of the presenter, in this session. `then` gets the reply when it came.
    function ask(operation, args, then) {
        trouble = ""
        const all = Object.assign({session: state.session ?? 0}, args ?? {})
        return model.call(operation, all, function(came, reply) {
            if (!came) talk.trouble = qsTr("The phone did not answer")
            else if (!reply.done && reply.reason === "refused" && ["mute", "sound_to"].indexOf(operation) >= 0)
                talk.trouble = qsTr("Not yet: the car's sound service does not do this yet")
            else if (!reply.done && operation !== "contacts" && operation !== "recents") talk.trouble = qsTr("The phone said no")
            if (then) then(came, reply)
        })
    }
}
