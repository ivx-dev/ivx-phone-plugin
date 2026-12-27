# The phone's system part

What the package `ivx-phone-system` brings to the car: only by a bundle, never from the marketplace. The recipe comes beside `files/`.

| File | Goes to |
|---|---|
| ivx-phone.service, ivx-phone-obex.service | /usr/lib/systemd/system/ ; the first is enabled, the second is started by D-Bus |
| org.bluez.obex.service | /usr/share/dbus-1/system-services/ |
| ivx-phone.conf | /usr/share/dbus-1/system.d/ |
| phone.yaml | /etc/ivx/services.d/ |

The users and groups `ivx-phone` (913) and `ivx-android-auto` (914) are the base's: meta-ivx-emu's ivx-service-users. ivx-phone-system asks for that package
(RDEPENDS), so that its bundle does not go into a base without them.
Test, by hand: meta-ivx's `tests/ivx-phone/host.py --plugin files`.
