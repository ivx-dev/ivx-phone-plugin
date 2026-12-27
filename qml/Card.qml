import IVX.Catalog

// On Home (v0.1 section 3): no phone, "No phone" and nothing else; connected, signal and battery; a ring, who and Answer; in a
// call, who, how long, and End. The ring itself comes to the front through the shell (EXP-T21, T22), not through this card.
Content {
    id: card
    readonly property Talk talk: Talk { model: card.model }
    readonly property var call: talk.ringing ?? talk.current

    line: !talk.connected ? qsTr("No phone")
        : talk.ringing ? qsTr("%1 is calling").arg(talk.who(talk.ringing))
        : talk.current ? talk.who(talk.current) + " · " + talk.status(talk.current)
        : [talk.phone, talk.bars(talk.state.signal), talk.charge(talk.state.battery)].filter(w => w).join(" · ")
    over: call !== null
    act: talk.ringing ? answer : talk.current ? end : null

    Button {
        id: answer
        objectName: "phone.card.answer"
        visible: talk.ringing !== null
        text: qsTr("Answer")
        icon: "handset"
        enabled: talk.available
        onPressed: talk.ask("answer", {call: talk.ringing.call})
    }
    Button {
        id: end
        objectName: "phone.card.end"
        visible: talk.ringing === null && talk.current !== null
        text: qsTr("End")
        icon: "hang_up"
        ghost: true
        enabled: talk.available
        onPressed: talk.ask("hang_up", {call: talk.current.call})
    }
}
