# The release gate's cases for the phone

The cases are IVX-CON section 7 (ivx-docs, `design/IVX-CON`), asked by the gate of M4. Here they run on a host, against
stand-ins of BlueZ, oFono and obexd (`tests/standins`): V1 and no higher. A test carries the case's id in a comment in
`tests/service/phone_test.cc`.

    scripts/bazel test //tests/service/... //tests/standins:all

| Case | Tests (`phone_test`) | What it shows | What it does not show |
|---|---|---|---|
| CON-T01 pair, cancel, reconnect, another phone, forget | `pairing_only_parked`, `pairing_cancelled`, `forget_drops_memory`, `old_session_refused`, `forget_stops_reconnect`, `second_phone_takes_nothing_over`, `a_lost_phone_is_paged_again`, `paging_test` | Pairing only while parked, the digits shown. A cancelled pairing stays cancelled. A lost phone is paged again after 1, 2, 4 ... 60 s for ten minutes (made-up time), and again at a start, when the adapter comes back or when a person selects it; never while another phone is in use, a forgotten one never. A second phone takes neither the link nor the call; a switch waits for the call to end. An earlier link's request is refused | A real adapter and phone. A switch of the car's profile: the presenter knows none, so nothing here is kept apart by profile |
| CON-T02 calls with contact access denied | `calls_without_contacts`, `dial_unconfirmed` | With the phonebook refused: a ring answered and hung up, a ring declined, a dial once, no name shown. An unanswered dial is never sent again | Sound, either way |
| CON-T03 media from the phone | none | Nothing | A2DP and AVRCP are not built (IVX-IMP-003 leaves them to a later step) |
| CON-T04 contacts revoked | `page_refused`, `contacts_revoked`, `old_transfer_brings_nothing_back` | Refused at the start, during a transfer, or at the next session: nothing held, reads refused, a ring without a name, calls go on. A transfer that ends after Forget brings nothing back | MAP: not built. A real phone's way of taking the permission back. When the link is only lost, the book stays in memory for two minutes, so that a short break reads nothing anew (`a_short_break_keeps_the_book`; no read is answered meanwhile), and then goes |
| CON-T07 a ring during capture, a lost cable during a call | `modem_gone_during_a_call`, `call_takes_the_call_role`, `the_audio_service_is_told_of_a_ring`, `call_turn_test` | The phone's link lost in a call ends it here. A ring alone takes no route; the audio service is told of it at once, and of the call and its end, and anew when it comes back; what was told ends with the presenter. There it ends an assistant's capture (ivx-hmi `//tests/audiod:audio_node_test`) | A real microphone: the capture switch is off in every image, so the ring changes nothing heard until it is on. The cable is Android Auto's (its `tests/GATE.md`) |

Two faults these cases found, mended with them: a second phone whose BlueZ path sorted first took the link and ended the
call; contacts taken back still named callers.

## Needs a phone

For the day a phone is there: the car (or the bench unit) and one phone. One action each.

| # | Do this | Look for | Case |
|---|---|---|---|
| 1 | Parked, pair your phone from the car's Phones page and accept the digits on both. | The same digits; your contacts and recent calls appear. | CON-T01 |
| 2 | On the phone, stop sharing contacts with the car. | Within ten minutes the contacts are gone from the screen. | CON-T04 |
| 3 | Have somebody call you, answer on the car's screen and talk. | No name shown; you hear each other. | CON-T02 |
| 4 | Talk to Nina, and have somebody call you while she is listening. | She stops listening at the first ring. Works once the capture switch (`--audio-capture`) is on; off in every image today. | CON-T07 |
| 5 | Switch the phone's Bluetooth off during a call. | The car shows the call ended and stays usable. | CON-T07 |
| 6 | Forget the phone on the car, then switch its Bluetooth on again. | It does not connect by itself. | CON-T01 |

Steps 7 to 12 are in the Android Auto plugin's `tests/GATE.md`.
