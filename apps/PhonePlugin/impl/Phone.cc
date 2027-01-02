// Apache-2.0, with logic ported from TrailCurrentGodwit (https://github.com/trailcurrentoss/TrailCurrentGodwit, commit
// c63285a4e21ef073a00bd27c37c37ab3ef57e051; what was taken: see Phone.hh), under the MIT licence (also in NOTICE):
//
//   Copyright (c) 2026 TrailCurrent Open Source
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
//   documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
//   rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
//   persons to whom the Software is furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
//   Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
//   WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
//   COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
//   OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
// Everything below runs on the bus thread, except the public methods, which only ask it.
#include "impl/Phone.hh"

#include "impl/Names.hh"
#include "impl/Paging.hh"

#include <dirent.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/vfs.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>

namespace phone {
namespace {

constexpr const char* kBluez = "org.bluez";
constexpr const char* kOfono = "org.ofono";
constexpr const char* kObex = "org.bluez.obex";
constexpr const char* kAgentPath = "/org/ivx/phone/agent";
// Android Auto's RFCOMM profile (IVX-IMP-003 step 4, WP01): the phone plugin, the one owner of Bluetooth, registers it and
// hands each connection to the Android Auto plugin (its engine patch 0006, IVX_AA_BT_HANDOFF).
constexpr const char* kProfilePath = "/org/ivx/phone/android_auto";
constexpr const char* kAaUuid = "4de17a00-52cb-11e6-bdf4-0800200c9a66";
constexpr uint16_t kAaChannel = 12;   // the engine's own, before patch 0006
constexpr const char* kHfpAg = "0000111f-0000-1000-8000-00805f9b34fb";   // the phone's hands-free audio gateway
constexpr const char* kPbapPse = "0000112f-0000-1000-8000-00805f9b34fb"; // the phone's phonebook server
constexpr int kAsk = 5000;              // how long the node's thread waits for an answer from the bus thread
constexpr int kEndedShownMs = 10000;    // an ended call stays in the state this long, with its reason
constexpr int kTransferMs = 120000;     // Godwit's: a phonebook transfer that stalls is given up
constexpr int kConfirmMs = 30000;       // Godwit's: a phone that went quiet after our Yes

// An opaque id of this unit's for a phone: never its address (the address is in no log and no message).
std::string device_id(const std::string& address) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : address) h = (h ^ c) * 1099511628211ull;
    char out[16];
    std::snprintf(out, sizeof out, "p%011llx", static_cast<unsigned long long>(h & 0xfffffffffffull));
    return out;
}

bool lower_contains(std::string hay, std::string needle) {
    for (auto& c : hay) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (auto& c : needle) c = char(std::tolower(static_cast<unsigned char>(c)));
    return hay.find(needle) != std::string::npos;
}

CallState state_of(const std::string& s) {
    if (s == "incoming") return CallState::Incoming;
    if (s == "waiting") return CallState::Waiting;
    if (s == "dialing") return CallState::Dialling;
    if (s == "alerting") return CallState::Alerting;
    if (s == "active") return CallState::Active;
    if (s == "held") return CallState::Held;
    if (s == "disconnected") return CallState::Ended;
    return CallState::Unset;
}

bool ringing(CallState s) { return s == CallState::Incoming || s == CallState::Waiting; }
bool standing(CallState s) { return s != CallState::Ended && s != CallState::Unset; }

// a{sa{sv}}: an object's interfaces and their properties (ObjectManager)
int read_ifaces(sd_bus_message* m, std::map<std::string, Props>& out) {
    int r = sd_bus_message_enter_container(m, 'a', "{sa{sv}}");
    if (r < 0) return r;
    while ((r = sd_bus_message_enter_container(m, 'e', "sa{sv}")) > 0) {
        const char* iface = nullptr;
        if ((r = sd_bus_message_read_basic(m, 's', &iface)) < 0) return r;
        Props p;
        if ((r = read_props(m, p)) < 0) return r;
        out[iface] = std::move(p);
        if ((r = sd_bus_message_exit_container(m)) < 0) return r;
    }
    if (r < 0) return r;
    return sd_bus_message_exit_container(m);
}

Fn refused_or_failed(const std::string& error, const std::string& message) {
    if (error.find("Forbidden") != std::string::npos || error.find("NotAuthorized") != std::string::npos ||
        error.find("Rejected") != std::string::npos || lower_contains(message, "refused"))
        return Fn::Refused;
    return Fn::Failed;
}

}  // namespace

struct Phone::Impl {
    Config cfg;
    std::function<void()> changed;
    Phone* self = nullptr;
    std::unique_ptr<Bus> bus;

    // BlueZ
    std::string adapter;
    bool powered = false;
    std::map<std::string, Device> devices;    // by path
    std::string selected;                      // device id
    std::set<std::string> connecting, declined;
    Paging paging;                             // by path: the lost phones still paged
    uint64_t page_timer = 0;
    sd_bus_message* pending = nullptr;         // an agent's request waiting for the person
    std::string pending_device;
    Pairing pairing = Pairing::Closed;
    std::string code;
    uint64_t pairing_timer = 0, confirm_timer = 0;
    bool parked = false;
    uint64_t parked_timer = 0;
    bool agent_registered = false;

    // oFono
    std::map<std::string, Props> modems;
    std::string modem;
    uint32_t session = 0;
    std::map<uint32_t, Call> calls;            // by our id
    uint32_t next_call = 1;
    uint32_t ninas_call = 0;                   // the last call Nina dialled, and what became of it
    Dialled dialled = Dialled::None;
    std::optional<std::string> last_out;       // the last number called on this link, here or on the phone; "": not told us
    names::Offer offer;                        // the contacts Nina was last given to ask about: `chosen` is of these alone
    bool phone_muted = false;
    int signal = -1, battery = -1;
    std::string op;

    // obexd, and what memory holds of the phone
    std::string book_of;                       // the address the contacts are of
    Fn fn_contacts = Fn::Unset, fn_history = Fn::Unset;
    std::vector<Contact> contacts;
    std::vector<vcard::Recent> recents;
    std::chrono::steady_clock::time_point read_at{};
    bool syncing = false;
    uint64_t sync_gen = 0;
    std::string obex_session, transfer, transfer_file, book;
    std::vector<std::string> steps;
    uint64_t transfer_timer = 0, again_timer = 0;
    uint64_t kept_timer = 0;                   // the link is lost: what memory holds goes when it fires
    uint64_t file_serial = 0;
    bool in_memory = false;

    // -------------------------------------------------------------------------------------------------------------
    void tell() {
        profile_check();
        if (changed) changed();
    }

    // ---- Android Auto's profile ---------------------------------------------------------------------------------
    // Registered only while a paired phone is selected and the Android Auto plugin is there (its hand-over socket
    // listens); unregistered as soon as either is not. A connection is handed over only from the selected phone.
    bool profile_registered = false, profile_asked = false;
    uint64_t profile_timer = 0;
    // The selected phone: the one whose modem is in use, or else the one chosen; paired, or none
    const Device* chosen() {
        const auto it = modems.find(modem);
        const std::string address = it == modems.end() || !it->second.count("Serial") ? "" : it->second.at("Serial").s();
        const Device* d = device_by_address(address);
        if (!d && !selected.empty()) d = device_by_id(selected);
        return d && d->paired ? d : nullptr;
    }
    bool aa_there() const {
        struct stat st{};
        return !cfg.aa_handoff.empty() && stat(cfg.aa_handoff.c_str(), &st) == 0 && S_ISSOCK(st.st_mode);
    }
    void profile_check() {
        if (!bus || !bus->connected()) return;
        const bool want = !adapter.empty() && chosen() && aa_there();
        if (want && !profile_registered && !profile_asked) {
            profile_asked = true;
            bus->call(kBluez, "/org/bluez", "org.bluez.ProfileManager1", "RegisterProfile", [](sd_bus_message* m) {
                int r = sd_bus_message_append(m, "os", kProfilePath, kAaUuid);
                if (r >= 0) r = sd_bus_message_open_container(m, 'a', "{sv}");
                if (r >= 0) r = sd_bus_message_append(m, "{sv}", "Name", "s", "Android Auto");
                if (r >= 0) r = sd_bus_message_append(m, "{sv}", "Role", "s", "server");
                if (r >= 0) r = sd_bus_message_append(m, "{sv}", "Channel", "q", kAaChannel);
                if (r >= 0) r = sd_bus_message_append(m, "{sv}", "Service", "s", kAaUuid);
                // Only a bonded phone may connect (the engine asked for nothing); the agent is not asked
                if (r >= 0) r = sd_bus_message_append(m, "{sv}", "RequireAuthentication", "b", 1);
                if (r >= 0) r = sd_bus_message_append(m, "{sv}", "RequireAuthorization", "b", 0);
                if (r >= 0) r = sd_bus_message_append(m, "{sv}", "AutoConnect", "b", 1);
                if (r >= 0) r = sd_bus_message_close_container(m);
                return r;
            }, [this](const Reply& r) {
                profile_asked = false;
                if (r.ok() || r.error == "org.bluez.Error.AlreadyExists") profile_registered = true;
                else std::fprintf(stderr, "phone: Android Auto's profile was refused: %s\n", r.error.c_str());
                if (profile_registered) profile_check();   // things may have changed meanwhile
            });
        } else if (!want && profile_registered) {
            profile_registered = false;
            bus->call(kBluez, "/org/bluez", "org.bluez.ProfileManager1", "UnregisterProfile",
                      [](sd_bus_message* m) { return sd_bus_message_append(m, "o", kProfilePath); }, {});
        }
    }
    // Whether the Android Auto plugin comes or goes is seen here, once a second
    void profile_tick() {
        profile_check();
        profile_timer = bus->after(1000, [this] { profile_tick(); });
    }
    int profile(sd_bus_message* m, const std::string& member) {
        if (member == "Release") {
            profile_registered = false;
            return sd_bus_reply_method_return(m, "");
        }
        if (member == "RequestDisconnection") return sd_bus_reply_method_return(m, "");
        const char* path = nullptr;
        int fd = -1;
        if (sd_bus_message_read(m, "oh", &path, &fd) < 0) return sd_bus_reply_method_errorf(m, "org.bluez.Error.Rejected", "bad");
        const Device* d = chosen();
        if (!d || d->path != path) {
            std::fprintf(stderr, "phone: an Android Auto connection refused: not the selected phone\n");
            return sd_bus_reply_method_errorf(m, "org.bluez.Error.Rejected", "Not the selected phone");
        }
        if (!hand_over(fd, path)) {
            std::fprintf(stderr, "phone: Android Auto did not take the connection\n");
            return sd_bus_reply_method_errorf(m, "org.bluez.Error.Failed", "Android Auto did not take it");
        }
        return sd_bus_reply_method_return(m, "");
    }
    // One SOCK_SEQPACKET message on the Android Auto plugin's socket: the RFCOMM socket by SCM_RIGHTS, the phone's
    // object path as text (engine patch 0006). Never waits: a full or missing socket is a refusal.
    bool hand_over(int fd, const std::string& path) {
        sockaddr_un a{};
        if (cfg.aa_handoff.size() >= sizeof a.sun_path) return false;
        a.sun_family = AF_UNIX;
        std::memcpy(a.sun_path, cfg.aa_handoff.c_str(), cfg.aa_handoff.size());
        const int s = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (s < 0) return false;
        bool ok = ::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
        if (ok) {
            iovec iov{const_cast<char*>(path.data()), path.size()};
            alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] = {};
            msghdr msg{};
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_control = control;
            msg.msg_controllen = sizeof control;
            cmsghdr* c = CMSG_FIRSTHDR(&msg);
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SCM_RIGHTS;
            c->cmsg_len = CMSG_LEN(sizeof(int));
            std::memcpy(CMSG_DATA(c), &fd, sizeof(int));
            ok = ::sendmsg(s, &msg, MSG_NOSIGNAL) == ssize_t(path.size());
        }
        ::close(s);
        return ok;   // BlueZ's fd is closed with its message; the Android Auto plugin has its own copy
    }

    Device* device_by_id(const std::string& id) {
        for (auto& [p, dv] : devices) if (dv.id == id) return &dv;
        return nullptr;
    }
    Device* device_by_address(const std::string& address) {
        for (auto& [p, dv] : devices) if (dv.address == address) return &dv;
        return nullptr;
    }
    Call* call_by_path(const std::string& path) {
        for (auto& [id, c] : calls) if (c.path == path && standing(c.state)) return &c;
        return nullptr;
    }
    Call* pending_dial() {
        for (auto& [id, c] : calls) if (c.out && c.path.empty() && c.state == CallState::Dialling) return &c;
        return nullptr;
    }
    std::string name_for(const std::string& number) {
        const auto k = vcard::key(number);
        if (k.size() < 7) return {};
        for (const auto& c : contacts)
            for (const auto& n : c.numbers) if (vcard::key(n.number) == k) return c.name;
        return {};
    }

    // A service that owns its name before its objects are there (bluetoothd takes its name first, its agent manager and
    // adapters come a moment later): its first calls are tried again for a few seconds while it settles.
    static bool settling(const Reply& r) {
        return r.error == "org.freedesktop.DBus.Error.UnknownMethod" || r.error == "org.freedesktop.DBus.Error.UnknownObject" ||
               r.error == "org.freedesktop.DBus.Error.UnknownInterface";
    }
    void settled(const char* dest, std::string path, const char* iface, const char* member,
                 std::function<int(sd_bus_message*)> append, std::function<void(const Reply&)> done, int tries = 20) {
        bus->call(dest, path, iface, member, append, [this, dest, path, iface, member, append, done, tries](const Reply& r) {
            if (settling(r) && tries > 1 && owned.count(dest)) {
                bus->after(250, [this, dest, path, iface, member, append, done, tries] { if (owned.count(dest)) settled(dest, path, iface, member, append, done, tries - 1); });
                return;
            }
            done(r);
        });
    }
    std::set<std::string> owned;   // which of the three daemons own their names now

    // ---- the connection -----------------------------------------------------------------------------------------
    void connected() {
        if (profile_timer) bus->cancel(profile_timer);
        profile_tick();
        bus->on_signal("org.freedesktop.DBus", "org.freedesktop.DBus", "NameOwnerChanged", [this](sd_bus_message* m) {
            const char *name = nullptr, *old = nullptr, *now = nullptr;
            if (sd_bus_message_read(m, "sss", &name, &old, &now) < 0) return;
            const bool up = now && *now;
            if (!std::strcmp(name, kBluez) || !std::strcmp(name, kOfono) || !std::strcmp(name, kObex)) {
                if (up) owned.insert(name); else owned.erase(name);
            }
            if (!std::strcmp(name, kBluez)) up ? bluez_up() : bluez_down();
            else if (!std::strcmp(name, kOfono)) up ? ofono_up() : ofono_down();
            else if (!std::strcmp(name, kObex)) up ? obex_up() : obex_down();
        });
        // BlueZ
        bus->on_signal(kBluez, "org.freedesktop.DBus.ObjectManager", "InterfacesAdded", [this](sd_bus_message* m) {
            const char* path = nullptr;
            std::map<std::string, Props> ifs;
            if (sd_bus_message_read_basic(m, 'o', &path) < 0 || read_ifaces(m, ifs) < 0) return;
            bluez_object(path, ifs);
            tell();
        });
        bus->on_signal(kBluez, "org.freedesktop.DBus.ObjectManager", "InterfacesRemoved", [this](sd_bus_message* m) {
            const char* path = nullptr;
            if (sd_bus_message_read_basic(m, 'o', &path) < 0) return;
            if (devices.erase(path)) { connecting.erase(path); declined.erase(path); paging.stop(path); pick_modem(); tell(); }
            if (adapter == path) { adapter.clear(); powered = false; tell(); }
        });
        bus->on_signal("", "org.freedesktop.DBus.Properties", "PropertiesChanged", [this](sd_bus_message* m) {
            const char* sender = sd_bus_message_get_sender(m);
            const char* iface = nullptr;
            Props p;
            if (sd_bus_message_read_basic(m, 's', &iface) < 0 || read_props(m, p) < 0) return;
            const std::string path = sd_bus_message_get_path(m);
            if (!std::strncmp(iface, "org.bluez.obex.", 15)) transfer_changed(path, iface, p);
            else if (!std::strncmp(iface, "org.bluez.", 10)) bluez_changed(path, iface, p);
            (void)sender;
        });
        // oFono
        bus->on_signal(kOfono, "org.ofono.Manager", "ModemAdded", [this](sd_bus_message* m) {
            const char* path = nullptr;
            Props p;
            if (sd_bus_message_read_basic(m, 'o', &path) < 0 || read_props(m, p) < 0) return;
            modems[path] = p;
            pick_modem();
        });
        bus->on_signal(kOfono, "org.ofono.Manager", "ModemRemoved", [this](sd_bus_message* m) {
            const char* path = nullptr;
            if (sd_bus_message_read_basic(m, 'o', &path) < 0) return;
            modems.erase(path);
            pick_modem();
        });
        auto prop = [](sd_bus_message* m, std::string& name, Value& v) {
            const char* n = nullptr;
            if (sd_bus_message_read_basic(m, 's', &n) < 0 || read_variant(m, v) < 0) return false;
            name = n;
            return true;
        };
        bus->on_signal(kOfono, "org.ofono.Modem", "PropertyChanged", [this, prop](sd_bus_message* m) {
            std::string name;
            Value v;
            const std::string path = sd_bus_message_get_path(m);
            if (!prop(m, name, v) || !modems.count(path)) return;
            modems[path][name] = v;
            pick_modem();
        });
        bus->on_signal(kOfono, "org.ofono.VoiceCallManager", "CallAdded", [this](sd_bus_message* m) {
            const char* path = nullptr;
            Props p;
            if (sd_bus_message_get_path(m) != modem || sd_bus_message_read_basic(m, 'o', &path) < 0 || read_props(m, p) < 0) return;
            call_seen(path, p);
            tell();
        });
        bus->on_signal(kOfono, "org.ofono.VoiceCallManager", "CallRemoved", [this](sd_bus_message* m) {
            const char* path = nullptr;
            if (sd_bus_message_get_path(m) != modem || sd_bus_message_read_basic(m, 'o', &path) < 0) return;
            if (Call* c = call_by_path(path)) { end(*c, Ended::Unset); tell(); }
        });
        bus->on_signal(kOfono, "org.ofono.VoiceCall", "PropertyChanged", [this, prop](sd_bus_message* m) {
            std::string name;
            Value v;
            Call* c = call_by_path(sd_bus_message_get_path(m));
            if (!c || !prop(m, name, v)) return;
            if (name == "State") {
                const auto s = state_of(v.s());
                if (s == CallState::Ended) end(*c, Ended::Unset);
                else became(*c, s);
            } else if (name == "Name" && !v.s().empty()) {
                c->name = v.s();
            } else if (name == "LineIdentification" && !v.s().empty()) {
                c->number = v.s();
                if (c->out && last_out && last_out->empty()) last_out = c->number;
            }
            tell();
        });
        bus->on_signal(kOfono, "org.ofono.VoiceCall", "DisconnectReason", [this](sd_bus_message* m) {
            const char* why = nullptr;
            Call* c = call_by_path(sd_bus_message_get_path(m));
            if (c && sd_bus_message_read_basic(m, 's', &why) >= 0) c->reason = why;
        });
        bus->on_signal(kOfono, "org.ofono.CallVolume", "PropertyChanged", [this, prop](sd_bus_message* m) {
            std::string name;
            Value v;
            if (sd_bus_message_get_path(m) != modem || !prop(m, name, v) || name != "Muted") return;
            phone_muted = v.b();
            tell();
        });
        bus->on_signal(kOfono, "org.ofono.NetworkRegistration", "PropertyChanged", [this, prop](sd_bus_message* m) {
            std::string name;
            Value v;
            if (sd_bus_message_get_path(m) != modem || !prop(m, name, v)) return;
            network(name, v);
            tell();
        });
        bus->on_signal(kOfono, "org.ofono.Handsfree", "PropertyChanged", [this, prop](sd_bus_message* m) {
            std::string name;
            Value v;
            if (sd_bus_message_get_path(m) != modem || !prop(m, name, v)) return;
            if (name == "BatteryChargeLevel") { battery = int(std::clamp<int64_t>(v.i(-1), -1, 5)); tell(); }
        });
        // Who is there already
        for (const char* name : {kBluez, kOfono, kObex}) {
            const std::string n = name;
            bus->call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
                      [n](sd_bus_message* m) { return sd_bus_message_append(m, "s", n.c_str()); },
                      [this, n](const Reply& r) {
                          int has = 0;
                          if (!r.ok() || sd_bus_message_read(r.m, "b", &has) < 0 || !has) return;
                          owned.insert(n);
                          if (n == kBluez) bluez_up();
                          else if (n == kOfono) ofono_up();
                          else obex_up();
                      });
        }
    }

    void lost() {
        if (profile_timer) { bus->cancel(profile_timer); profile_timer = 0; }
        owned.clear();
        bluez_down();
        ofono_down();
        obex_down();
    }

    // ---- BlueZ --------------------------------------------------------------------------------------------------
    void bluez_up() {
        agent_registered = false;
        settled(kBluez, "/org/bluez", "org.bluez.AgentManager1", "RegisterAgent",
                  [](sd_bus_message* m) { return sd_bus_message_append(m, "os", kAgentPath, "DisplayYesNo"); },
                  [this](const Reply& r) {
                      if (!r.ok() && r.error != "org.bluez.Error.AlreadyExists") return;
                      agent_registered = true;
                      bus->call(kBluez, "/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent",
                                [](sd_bus_message* m) { return sd_bus_message_append(m, "o", kAgentPath); }, {});
                  });
        settled(kBluez, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", {}, [this](const Reply& r) {
            if (!r.ok()) return;
            devices.clear();
            if (sd_bus_message_enter_container(r.m, 'a', "{oa{sa{sv}}}") < 0) return;
            while (sd_bus_message_enter_container(r.m, 'e', "oa{sa{sv}}") > 0) {
                const char* path = nullptr;
                std::map<std::string, Props> ifs;
                if (sd_bus_message_read_basic(r.m, 'o', &path) < 0 || read_ifaces(r.m, ifs) < 0) return;
                bluez_object(path, ifs);
                sd_bus_message_exit_container(r.m);
            }
            if (!adapter.empty() && !powered) bus->set_property(kBluez, adapter, "org.bluez.Adapter1", "Powered", Value{true});
            pick_modem();
            reconnect();
            tell();
        });
    }

    void bluez_down() {
        profile_registered = profile_asked = false;   // BlueZ forgets it with itself
        if (pending) { sd_bus_message_unref(pending); pending = nullptr; }
        adapter.clear();
        powered = false;
        devices.clear();
        connecting.clear();
        paging.clear();
        agent_registered = false;
        if (pairing != Pairing::Closed) set_pairing(Pairing::Closed);
        pick_modem();
        tell();
    }

    void bluez_object(const std::string& path, const std::map<std::string, Props>& ifs) {
        if (auto a = ifs.find("org.bluez.Adapter1"); a != ifs.end() && (adapter.empty() || adapter == path)) {
            adapter = path;
            powered = a->second.count("Powered") && a->second.at("Powered").b();
        }
        if (auto dv = ifs.find("org.bluez.Device1"); dv != ifs.end()) {
            Device& d = devices[path];
            d.path = path;
            device_props(d, dv->second);
        }
    }

    void device_props(Device& d, const Props& p) {
        if (auto it = p.find("Address"); it != p.end()) { d.address = it->second.s(); d.id = device_id(d.address); }
        if (auto it = p.find("Alias"); it != p.end()) d.label = it->second.s();
        if (auto it = p.find("Paired"); it != p.end()) d.paired = it->second.b();
        if (auto it = p.find("Connected"); it != p.end()) d.connected = it->second.b();
        if (auto it = p.find("Trusted"); it != p.end()) d.trusted = it->second.b();
        if (auto it = p.find("UUIDs"); it != p.end()) d.uuids = it->second.strings();
    }

    void bluez_changed(const std::string& path, const std::string& iface, const Props& p) {
        if (iface == "org.bluez.Adapter1" && path == adapter) {
            if (auto it = p.find("Powered"); it != p.end()) {
                powered = it->second.b();
                if (powered && (pairing == Pairing::Open || pairing == Pairing::Confirm)) visible(true, 0);
                reconnect();
            }
            tell();
            return;
        }
        if (iface != "org.bluez.Device1" || !devices.count(path)) return;
        Device& d = devices[path];
        const bool was_paired = d.paired, was_connected = d.connected;
        device_props(d, p);
        if (!was_connected && d.connected) { declined.erase(path); paging.stop(path); }
        if (!was_paired && d.paired) {
            // Trusted: the phone reconnects later without asking again (Godwit's)
            bus->set_property(kBluez, path, "org.bluez.Device1", "Trusted", Value{true});
            if (pairing == Pairing::Open || pairing == Pairing::Confirm) {
                if (confirm_timer) { bus->cancel(confirm_timer); confirm_timer = 0; }
                close_pairing(Pairing::Done);
            }
        }
        pick_modem();
        if (was_connected && !d.connected) { page(path); pump(); }   // lost
        tell();
    }

    // A paired phone in range again is asked for hands-free, as a car does; one that refused is left until it connects.
    // A lost one is paged again with growing pauses (Paging.hh), never while another phone is in use. At the start and
    // when the adapter comes back every paired phone counts as lost.
    void reconnect() {
        for (const auto& [path, d] : devices) page(path);
        pump();
    }
    void page(const std::string& path) {
        const auto it = devices.find(path);
        if (it != devices.end() && it->second.paired && !it->second.connected && !declined.count(path)) paging.begin(path, ms());
    }
    static uint64_t ms() {
        return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    bool in_use_but(const std::string& path) {
        for (const auto& [p, d] : devices) if (p != path && d.paired && d.connected) return true;
        return false;
    }
    void pump() {
        if (page_timer) { bus->cancel(page_timer); page_timer = 0; }
        if (!powered || pairing == Pairing::Open || pairing == Pairing::Confirm) return;   // closing and power begin anew
        for (const auto& path : paging.due(ms())) {
            const auto it = devices.find(path);
            if (it == devices.end() || !it->second.paired || it->second.connected || declined.count(path)) {
                paging.stop(path);
                continue;
            }
            if (connecting.count(path) || in_use_but(path)) { paging.paged(path, ms()); continue; }
            connecting.insert(path);
            const std::string p = path;
            bus->call(kBluez, p, "org.bluez.Device1", "ConnectProfile",
                      [](sd_bus_message* m) { return sd_bus_message_append(m, "s", kHfpAg); },
                      [this, p](const Reply& r) {
                          connecting.erase(p);
                          if (!r.ok() && lower_contains(r.message, "refused")) { declined.insert(p); paging.stop(p); }
                          else paging.paged(p, ms());
                          pump();
                      },
                      30000);
        }
        if (const auto next = paging.next()) {
            const uint64_t now = ms();
            page_timer = bus->after(int(*next > now ? *next - now : 0), [this] { page_timer = 0; pump(); });
        }
    }

    void visible(bool on, uint32_t seconds) {
        if (adapter.empty()) return;
        if (on) bus->set_property(kBluez, adapter, "org.bluez.Adapter1", "DiscoverableTimeout", Value{int64_t(seconds)});
        bus->set_property(kBluez, adapter, "org.bluez.Adapter1", "Pairable", Value{on});
        bus->set_property(kBluez, adapter, "org.bluez.Adapter1", "Discoverable", Value{on});
    }

    void set_pairing(Pairing p, const std::string& c = {}) {
        pairing = p;
        code = c;
        tell();
    }

    void reply_pending(bool yes) {
        if (!pending) return;
        if (yes) sd_bus_reply_method_return(pending, "");
        else sd_bus_reply_method_errorf(pending, "org.bluez.Error.Rejected", "Declined");
        sd_bus_message_unref(pending);
        pending = nullptr;
        pending_device.clear();
    }

    void close_pairing(Pairing to) {
        if (pairing_timer) { bus->cancel(pairing_timer); pairing_timer = 0; }
        reply_pending(false);
        visible(false, 0);
        set_pairing(to);
        reconnect();
    }

    int agent(sd_bus_message* m, const std::string& member) {
        const char* path = nullptr;
        const bool open = pairing == Pairing::Open || pairing == Pairing::Confirm;
        if (member == "Release") return sd_bus_reply_method_return(m, "");
        if (member == "Cancel") {
            if (pending) { sd_bus_message_unref(pending); pending = nullptr; pending_device.clear(); }
            if (open) set_pairing(Pairing::Failed);
            return sd_bus_reply_method_return(m, "");
        }
        if (sd_bus_message_read_basic(m, 'o', &path) < 0) return sd_bus_reply_method_errorf(m, "org.bluez.Error.Rejected", "bad");
        const std::string device = path;
        if (member == "AuthorizeService") {
            // Services only for a paired phone, or during pairing (Godwit's agent)
            auto it = devices.find(device);
            if ((it != devices.end() && it->second.paired) || open) return sd_bus_reply_method_return(m, "");
            return sd_bus_reply_method_errorf(m, "org.bluez.Error.Rejected", "Not paired");
        }
        if (!open) return sd_bus_reply_method_errorf(m, "org.bluez.Error.Rejected", "Not pairing");
        if (member == "RequestConfirmation" || member == "RequestAuthorization") {
            uint32_t passkey = 0;
            const bool has = member == "RequestConfirmation" && sd_bus_message_read_basic(m, 'u', &passkey) >= 0;
            reply_pending(false);   // a newer request replaces an older one
            pending = sd_bus_message_ref(m);
            pending_device = device;
            char six[8];
            std::snprintf(six, sizeof six, "%06u", passkey % 1000000);
            set_pairing(Pairing::Confirm, has ? six : "");
            return 1;   // answered when the person says
        }
        if (member == "DisplayPasskey" || member == "DisplayPinCode") {
            char six[8] = "";
            if (member == "DisplayPasskey") {
                uint32_t passkey = 0;
                sd_bus_message_read_basic(m, 'u', &passkey);
                std::snprintf(six, sizeof six, "%06u", passkey % 1000000);
            } else {
                const char* pin = nullptr;
                sd_bus_message_read_basic(m, 's', &pin);
                std::snprintf(six, sizeof six, "%.6s", pin ? pin : "");
            }
            set_pairing(Pairing::Confirm, six);
            return sd_bus_reply_method_return(m, "");
        }
        std::random_device rd;
        if (member == "RequestPasskey") {
            const uint32_t passkey = rd() % 1000000;
            char six[8];
            std::snprintf(six, sizeof six, "%06u", passkey);
            set_pairing(Pairing::Confirm, six);
            return sd_bus_reply_method_return(m, "u", passkey);
        }
        if (member == "RequestPinCode") {
            char four[8];
            std::snprintf(four, sizeof four, "%04u", unsigned(rd() % 10000));
            set_pairing(Pairing::Confirm, four);
            return sd_bus_reply_method_return(m, "s", four);
        }
        return sd_bus_reply_method_errorf(m, "org.bluez.Error.Rejected", "Unknown");
    }

    // ---- oFono --------------------------------------------------------------------------------------------------
    void ofono_up() {
        settled(kOfono, "/", "org.ofono.Manager", "GetModems", {}, [this](const Reply& r) {
            if (!r.ok()) return;
            std::vector<std::pair<std::string, Props>> list;
            if (read_objects(r.m, list) < 0) return;
            modems.clear();
            for (auto& [p, props] : list) modems[p] = props;
            pick_modem();
        });
    }

    void ofono_down() {
        modems.clear();
        pick_modem();
    }

    // The selected phone's hands-free modem, or else the first that is online and can make calls (Godwit's choice)
    void pick_modem() {
        const Device* sel = selected.empty() ? nullptr : device_by_id(selected);
        const auto usable = [&](const Props& p) {
            auto get = [&](const char* k) { auto it = p.find(k); return it == p.end() ? Value{} : it->second; };
            const auto ifs = get("Interfaces").strings();
            if (get("Type").s() != "hfp" || !get("Online").b() ||
                std::find(ifs.begin(), ifs.end(), "org.ofono.VoiceCallManager") == ifs.end())
                return false;
            return !sel || get("Serial").s() == sel->address;
        };
        std::string found;
        // The modem in use stays while it serves: another phone takes nothing over, its calls least of all (CON-T01)
        if (const auto it = modems.find(modem); it != modems.end() && usable(it->second)) found = modem;
        for (const auto& [path, p] : modems) {
            if (!found.empty()) break;
            if (usable(p)) found = path;
        }
        if (found == modem) return;
        const bool was_linked = !modem.empty();
        // The link changed: what was standing on the old one ended with it
        for (auto& [id, c] : calls) if (standing(c.state)) end(c, Ended::Link);
        modem = found;
        last_out.reset();
        offer.forget();
        phone_muted = false;
        signal = battery = -1;
        op.clear();
        if (!modem.empty()) {
            ++session;
            refresh_calls();
            const auto it = modems.find(modem);
            const std::string address = it == modems.end() ? "" : (it->second.count("Serial") ? it->second.at("Serial").s() : "");
            if (address != book_of) forget_book();
            book_of = address;
            if (!kept_back()) sync();
        } else if (was_linked && !book_of.empty()) {
            kept_timer = bus->after(int(cfg.book_kept_ms), [this] { kept_timer = 0; forget_book(); tell(); });
        }
        tell();
    }

    // The same phone back after a short break: what memory holds is whole and not read anew before its time
    bool kept_back() {
        if (!kept_timer) return false;
        bus->cancel(kept_timer);
        kept_timer = 0;
        if (syncing || fn_contacts != Fn::Ready || fn_history != Fn::Ready) return false;
        if (!again_timer) {   // its time came while the link was away
            const auto age = std::chrono::steady_clock::now() - read_at;
            if (age >= std::chrono::seconds(cfg.contacts_again_s)) return false;
            again_later(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::seconds(cfg.contacts_again_s) - age).count());
        }
        return true;
    }
    void again_later(int64_t in_ms) {
        if (again_timer) bus->cancel(again_timer);
        again_timer = bus->after(int(in_ms), [this] {
            again_timer = 0;
            if (!modem.empty()) sync();
        });
    }

    void refresh_calls() {
        const std::string m = modem;
        bus->call(kOfono, m, "org.ofono.VoiceCallManager", "GetCalls", {}, [this, m](const Reply& r) {
            std::vector<std::pair<std::string, Props>> list;
            if (!r.ok() || m != modem || read_objects(r.m, list) < 0) return;
            for (auto& [p, props] : list) call_seen(p, props);
            tell();
        });
        bus->call(kOfono, m, "org.ofono.CallVolume", "GetProperties", {}, [this, m](const Reply& r) {
            Props p;
            if (!r.ok() || m != modem || read_props(r.m, p) < 0) return;
            if (p.count("Muted")) phone_muted = p["Muted"].b();
            tell();
        });
        bus->call(kOfono, m, "org.ofono.NetworkRegistration", "GetProperties", {}, [this, m](const Reply& r) {
            Props p;
            if (!r.ok() || m != modem || read_props(r.m, p) < 0) return;
            for (auto& [k, v] : p) network(k, v);
            tell();
        });
        bus->call(kOfono, m, "org.ofono.Handsfree", "GetProperties", {}, [this, m](const Reply& r) {
            Props p;
            if (!r.ok() || m != modem || read_props(r.m, p) < 0) return;
            if (p.count("BatteryChargeLevel")) battery = int(std::clamp<int64_t>(p["BatteryChargeLevel"].i(-1), -1, 5));
            tell();
        });
    }

    void network(const std::string& name, const Value& v) {
        if (name == "Strength") signal = int((std::clamp<int64_t>(v.i(0), 0, 100) + 10) / 20);   // 0..100 to 0..5
        else if (name == "Name") op = v.s();
        else if (name == "Status" && v.s() != "registered" && v.s() != "roaming") signal = 0;
    }

    void call_seen(const std::string& path, const Props& p) {
        auto get = [&](const char* k) { auto it = p.find(k); return it == p.end() ? std::string() : it->second.s(); };
        const auto s = state_of(get("State"));
        if (Call* c = call_by_path(path)) {
            if (s == CallState::Ended) end(*c, Ended::Unset); else became(*c, s);
            return;
        }
        if (s == CallState::Ended || s == CallState::Unset) return;
        // Our own Dial, seen before its answer: the same call (one dial, one call)
        if (Call* d = pending_dial(); d && (s == CallState::Dialling || s == CallState::Alerting) &&
                                      (vcard::key(get("LineIdentification")) == vcard::key(d->number) || get("LineIdentification").empty())) {
            d->path = path;
            became(*d, s);
            return;
        }
        Call c;
        c.id = next_call++;
        c.path = path;
        c.out = s == CallState::Dialling || s == CallState::Alerting;
        c.number = get("LineIdentification");
        c.name = get("Name").empty() ? name_for(c.number) : get("Name");
        c.state = CallState::Unset;
        if (c.out) last_out = c.number;
        else if (!ringing(s)) last_out = "";   // it stood before this link: who called whom is not told
        auto& in = calls[c.id] = c;
        became(in, s);
    }

    void became(Call& c, CallState s) {
        if (s == CallState::Active && !c.was_active) { c.was_active = true; c.active_at = std::chrono::steady_clock::now(); }
        c.state = s;
        if (c.id == ninas_call && s == CallState::Alerting) dialled = Dialled::Rings;
        if (c.id == ninas_call && s == CallState::Active) dialled = Dialled::Answered;
    }

    // Nina's call has ended: over when it rang or was answered, else why it never came to that
    void ninas_ended(Ended why) {
        if (dialled != Dialled::Asked) { dialled = Dialled::Over; return; }
        switch (why) {
            case Ended::Local: dialled = Dialled::EndedHere; break;
            case Ended::Network: dialled = Dialled::NoNetwork; break;
            case Ended::Link: dialled = Dialled::LinkLost; break;
            case Ended::Refused: dialled = Dialled::Refused; break;
            case Ended::Unconfirmed: dialled = Dialled::Unconfirmed; break;
            default: dialled = Dialled::EndedThere; break;
        }
    }

    void end(Call& c, Ended why) {
        if (!standing(c.state)) return;
        if (why == Ended::Unset) {
            why = c.ours_to_end ? Ended::Local
                : c.reason == "local" ? Ended::Local
                : c.reason == "network" ? Ended::Network
                : Ended::Remote;
        }
        c.state = CallState::Ended;
        c.ended = why;
        if (c.id == ninas_call) ninas_ended(why);
        const uint32_t id = c.id;
        bus->after(kEndedShownMs, [this, id] { if (calls.erase(id)) tell(); });
    }

    // ---- obexd: the contacts and the recent calls ---------------------------------------------------------------
    void obex_up() {
        if (!book_of.empty() && !modem.empty() && !syncing) sync();
    }

    void obex_down() {
        if (syncing) finish("obexd went away");
        obex_session.clear();
    }

    void forget_book() {
        if (kept_timer) { bus->cancel(kept_timer); kept_timer = 0; }
        if (syncing) finish("");
        contacts.clear();
        offer.forget();
        recents.clear();
        fn_contacts = fn_history = Fn::Unset;
        read_at = {};
        book_of.clear();
    }

    // Checked at start: the directory obexd writes the vCards into is in memory. Where it is not, nothing is read.
    void check_memory() {
        struct statfs s{};
        in_memory = !cfg.vcards.empty() && statfs(cfg.vcards.c_str(), &s) == 0 &&
                    (s.f_type == 0x01021994 /* TMPFS_MAGIC */ || s.f_type == static_cast<decltype(s.f_type)>(0x858458f6) /* RAMFS */);
        if (!in_memory) {
            std::fprintf(stderr, "phone: the contacts are not read: their directory is not in memory\n");
            return;
        }
        // What an earlier run may have left there (a crash between the write and the unlink)
        if (DIR* d = opendir(cfg.vcards.c_str())) {
            while (const dirent* e = readdir(d)) {
                const std::string n = e->d_name;
                if (n.size() > 4 && n.compare(n.size() - 4, 4, ".vcf") == 0) unlink((cfg.vcards + "/" + n).c_str());
            }
            closedir(d);
        }
    }

    void sync() {
        if (book_of.empty() || syncing) return;
        if (!in_memory) { fn_contacts = fn_history = Fn::Failed; tell(); return; }
        const Device* d = device_by_address(book_of);
        if (d && !d->uuids.empty() && std::find(d->uuids.begin(), d->uuids.end(), kPbapPse) == d->uuids.end()) {
            fn_contacts = fn_history = Fn::NotOffered;
            tell();
            return;
        }
        syncing = true;
        const uint64_t gen = ++sync_gen;
        steps = {"pb", "cch"};
        const std::string address = book_of;
        bus->call(kObex, "/org/bluez/obex", "org.bluez.obex.Client1", "CreateSession",
                  [address](sd_bus_message* m) {
                      return sd_bus_message_append(m, "sa{sv}", address.c_str(), 1, "Target", "s", "PBAP");
                  },
                  [this, gen](const Reply& r) {
                      if (gen != sync_gen) return;
                      const char* s = nullptr;
                      if (!r.ok() || sd_bus_message_read_basic(r.m, 'o', &s) < 0) {
                          const Fn f = r.ok() ? Fn::Failed : refused_or_failed(r.error, r.message);
                          fn_contacts = fn_history = f;
                          drop_book("pb");
                          drop_book("cch");
                          finish("session");
                          return;
                      }
                      obex_session = s;
                      next(gen);
                  },
                  30000);
    }

    void next(uint64_t gen) {
        if (gen != sync_gen) return;
        if (steps.empty()) { finish(""); return; }
        book = steps.front();
        steps.erase(steps.begin());
        const std::string b = book, s = obex_session;
        bus->call(kObex, s, "org.bluez.obex.PhonebookAccess1", "Select",
                  [b](sd_bus_message* m) { return sd_bus_message_append(m, "ss", "int", b.c_str()); },
                  [this, gen, b](const Reply& r) {
                      if (gen != sync_gen) return;
                      if (!r.ok()) { book_failed(b, refused_or_failed(r.error, r.message)); next(gen); return; }
                      pull(gen, b);
                  });
    }

    void pull(uint64_t gen, const std::string& b) {
        char name[64];
        std::snprintf(name, sizeof name, "/%s-%llu.vcf", b.c_str(), static_cast<unsigned long long>(++file_serial));
        transfer_file = cfg.vcards + name;
        unlink(transfer_file.c_str());
        const std::string target = transfer_file, s = obex_session;
        bus->call(kObex, s, "org.bluez.obex.PhonebookAccess1", "PullAll",
                  [target, b](sd_bus_message* m) {
                      int r = sd_bus_message_append(m, "s", target.c_str());
                      if (r < 0) return r;
                      if ((r = sd_bus_message_open_container(m, 'a', "{sv}")) < 0) return r;
                      if ((r = sd_bus_message_append(m, "{sv}", "Format", "s", "vcard30")) < 0) return r;
                      if ((r = sd_bus_message_open_container(m, 'e', "sv")) < 0) return r;
                      if ((r = sd_bus_message_append(m, "s", "Fields")) < 0) return r;
                      if ((r = sd_bus_message_open_container(m, 'v', "as")) < 0) return r;
                      if (b == "cch") r = sd_bus_message_append(m, "as", 4, "FN", "N", "TEL", "X-IRMC-CALL-DATETIME");
                      else r = sd_bus_message_append(m, "as", 3, "FN", "N", "TEL");   // no ADR (section 9)
                      if (r < 0) return r;
                      if ((r = sd_bus_message_close_container(m)) < 0) return r;
                      if ((r = sd_bus_message_close_container(m)) < 0) return r;
                      return sd_bus_message_close_container(m);
                  },
                  [this, gen, b](const Reply& r) {
                      if (gen != sync_gen) return;
                      const char* t = nullptr;
                      if (!r.ok() || sd_bus_message_read_basic(r.m, 'o', &t) < 0) {
                          book_failed(b, r.ok() ? Fn::Failed : refused_or_failed(r.error, r.message));
                          gone_file();
                          next(gen);
                          return;
                      }
                      transfer = t;
                      transfer_timer = bus->after(kTransferMs, [this, gen, b] {
                          if (gen != sync_gen || transfer.empty()) return;
                          transfer.clear();
                          book_failed(b, Fn::Failed);
                          gone_file();
                          next(gen);
                      });
                  });
    }

    void transfer_changed(const std::string& path, const std::string& iface, const Props& p) {
        if (iface != "org.bluez.obex.Transfer1" || path != transfer) return;
        auto it = p.find("Status");
        if (it == p.end()) return;
        const auto status = it->second.s();
        const uint64_t gen = sync_gen;
        if (status == "complete") {
            transfer.clear();
            if (transfer_timer) { bus->cancel(transfer_timer); transfer_timer = 0; }
            std::string text;
            {
                std::ifstream f(transfer_file, std::ios::binary);
                std::ostringstream all;
                all << f.rdbuf();
                text = all.str();
            }
            gone_file();   // unlinked at once: what is read lives in memory only
            loaded(book, text);
            next(gen);
        } else if (status == "error") {
            transfer.clear();
            if (transfer_timer) { bus->cancel(transfer_timer); transfer_timer = 0; }
            gone_file();
            book_failed(book, Fn::Failed);
            next(gen);
        }
    }

    void gone_file() {
        if (!transfer_file.empty()) unlink(transfer_file.c_str());
        transfer_file.clear();
    }

    // Refused or not read: what was held of it goes, so that no name comes from a book taken back (CON-T04)
    void drop_book(const std::string& b) {
        if (b == "pb") {
            contacts.clear();
            offer.forget();
        } else {
            recents.clear();
        }
    }

    void book_failed(const std::string& b, Fn f) {
        drop_book(b);
        (b == "pb" ? fn_contacts : fn_history) = f;
        tell();
    }

    void loaded(const std::string& b, const std::string& text) {
        if (b == "pb") {
            std::vector<Contact> read;
            uint32_t n = 0;
            for (auto& c : vcard::contacts(text)) read.push_back({"c" + std::to_string(++n), c.name, c.numbers});
            // Read again every ten minutes, mostly the same: only a change makes the names offered old ones
            const auto one = [](const vcard::Number& a, const vcard::Number& b) { return a.label == b.label && a.number == b.number; };
            const auto same = [one](const Contact& a, const Contact& b) {
                return a.name == b.name && std::equal(a.numbers.begin(), a.numbers.end(), b.numbers.begin(), b.numbers.end(), one);
            };
            if (!std::equal(contacts.begin(), contacts.end(), read.begin(), read.end(), same)) offer.forget();
            contacts = std::move(read);
            fn_contacts = Fn::Ready;
            // A ringing number that the book now names
            for (auto& [id, c] : calls) if (c.name.empty()) c.name = name_for(c.number);
        } else {
            recents = vcard::recents(text);
            fn_history = Fn::Ready;
        }
        tell();
    }

    void finish(const std::string& why) {
        (void)why;
        if (!obex_session.empty()) {
            const std::string s = obex_session;
            bus->call(kObex, "/org/bluez/obex", "org.bluez.obex.Client1", "RemoveSession",
                      [s](sd_bus_message* m) { return sd_bus_message_append(m, "o", s.c_str()); }, {});
        }
        obex_session.clear();
        transfer.clear();
        gone_file();
        steps.clear();
        syncing = false;
        ++sync_gen;
        read_at = std::chrono::steady_clock::now();
        // Read again while the phone is connected: a phone sends no word of a changed contact (Godwit's ten minutes)
        again_later(int64_t(std::min<uint32_t>(cfg.contacts_again_s, 86400)) * 1000);
        tell();
    }

    // ---- what the node reads ------------------------------------------------------------------------------------
    View view() {
        View v;
        v.adapter = !adapter.empty() && powered;
        // The paired phones, and the one asking to pair while it asks (PairingConfirm names it)
        for (const auto& [p, d] : devices) if (d.paired && !(pending && p == pending_device)) v.devices.push_back(d);
        // The phone that asks to pair comes last: the view shows its digits as that one's
        if (auto it = devices.find(pending_device); pending && it != devices.end()) v.devices.push_back(it->second);
        std::sort(v.devices.begin(), v.devices.end(), [](const Device& a, const Device& b) {
            return a.connected != b.connected ? a.connected : a.label < b.label;
        });
        const auto it = modems.find(modem);
        const std::string address = it == modems.end() || !it->second.count("Serial") ? "" : it->second.at("Serial").s();
        if (const Device* d = device_by_address(address)) v.selected = d->id;
        else v.selected = selected;
        v.session = session;
        v.calls = modem.empty() ? Fn::Unset : Fn::Ready;
        v.contacts = fn_contacts;
        v.history = fn_history;
        v.signal = modem.empty() ? -1 : signal;
        v.battery = modem.empty() ? -1 : battery;
        v.op = op;
        for (const auto& [id, c] : calls) v.active.push_back(c);
        v.dialled = dialled;
        v.phone_muted = phone_muted;
        v.pairing = pairing;
        v.code = code;
        v.parked = parked;
        return v;
    }

    Result refused(const char* why) { return Result{Said::Refused, why}; }

    // Session and call checks shared by the call deeds
    Call* the_call(uint32_t s, uint32_t id, Result& out) {
        if (modem.empty()) { out = refused("no phone is connected for calls"); return nullptr; }
        if (s != session) { out = refused("that was an earlier link of the phone"); return nullptr; }
        auto it = calls.find(id);
        if (it == calls.end() || !standing(it->second.state)) { out = Result{Said::NoSuch, "no such call"}; return nullptr; }
        return &it->second;
    }

    void ask(const std::string& path, const char* iface, const char* member, std::function<void(Result)> done,
             std::function<int(sd_bus_message*)> append = {}) {
        bus->call(kOfono, path, iface, member, std::move(append), [done](const Reply& r) {
            done(r.ok() ? Result{} : Result{Said::Refused, "the phone said no"});
        });
    }
};

Phone::Phone(Config config, std::function<void()> changed) : d(std::make_unique<Impl>()) {
    d->cfg = std::move(config);
    d->paging = Paging(d->cfg.page_unit_ms);
    d->changed = std::move(changed);
    d->self = this;
    d->bus = std::make_unique<Bus>(d->cfg.bus, [this] { d->connected(); }, [this] { d->lost(); });
    static const sd_bus_vtable vtable[] = {
        SD_BUS_VTABLE_START(0),
        SD_BUS_METHOD("Release", "", "", [](sd_bus_message* m, void* u, sd_bus_error*) { return static_cast<Phone*>(u)->agent(m, "Release"); }, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("RequestPinCode", "o", "s", [](sd_bus_message* m, void* u, sd_bus_error*) { return static_cast<Phone*>(u)->agent(m, "RequestPinCode"); }, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("DisplayPinCode", "os", "", [](sd_bus_message* m, void* u, sd_bus_error*) { return static_cast<Phone*>(u)->agent(m, "DisplayPinCode"); }, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("RequestPasskey", "o", "u", [](sd_bus_message* m, void* u, sd_bus_error*) { return static_cast<Phone*>(u)->agent(m, "RequestPasskey"); }, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("DisplayPasskey", "ouq", "", [](sd_bus_message* m, void* u, sd_bus_error*) { return static_cast<Phone*>(u)->agent(m, "DisplayPasskey"); }, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("RequestConfirmation", "ou", "", [](sd_bus_message* m, void* u, sd_bus_error*) { return static_cast<Phone*>(u)->agent(m, "RequestConfirmation"); }, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("RequestAuthorization", "o", "", [](sd_bus_message* m, void* u, sd_bus_error*) { return static_cast<Phone*>(u)->agent(m, "RequestAuthorization"); }, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("AuthorizeService", "os", "", [](sd_bus_message* m, void* u, sd_bus_error*) { return static_cast<Phone*>(u)->agent(m, "AuthorizeService"); }, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("Cancel", "", "", [](sd_bus_message* m, void* u, sd_bus_error*) { return static_cast<Phone*>(u)->agent(m, "Cancel"); }, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_VTABLE_END,
    };
    d->bus->add_object(kAgentPath, "org.bluez.Agent1", vtable, this);
    static const sd_bus_vtable profile[] = {
        SD_BUS_VTABLE_START(0),
        SD_BUS_METHOD("Release", "", "", [](sd_bus_message* m, void* u, sd_bus_error*) { return static_cast<Phone*>(u)->profile(m, "Release"); }, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("NewConnection", "oha{sv}", "", [](sd_bus_message* m, void* u, sd_bus_error*) { return static_cast<Phone*>(u)->profile(m, "NewConnection"); }, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("RequestDisconnection", "o", "", [](sd_bus_message* m, void* u, sd_bus_error*) { return static_cast<Phone*>(u)->profile(m, "RequestDisconnection"); }, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_VTABLE_END,
    };
    d->bus->add_object(kProfilePath, "org.bluez.Profile1", profile, this);
}

Phone::~Phone() { d->bus.reset(); }

void Phone::start() {
    d->bus->run([this] { d->check_memory(); });
    d->bus->start();
}

int Phone::agent(sd_bus_message* m, const char* member) { return d->agent(m, member); }
int Phone::profile(sd_bus_message* m, const char* member) { return d->profile(m, member); }

View Phone::now() { return d->bus->ask<View>([this] { return d->view(); }, kAsk).value_or(View{}); }

namespace {
Result late() { return Result{Said::Refused, "the phone did not answer in time"}; }
}

// Dial's answer waits for oFono's first word, at most this long: a refusal said at once is REFUSED in the answer; past it
// the answer is OK with the dial standing as asked, and what oFono says later is in the state (ENDED REFUSED or
// UNCONFIRMED). revisor's ruling, step 3.
static constexpr int kDialAnswerMs = 2000;

Result Phone::dial(uint32_t session, const std::string& number, const std::string& contact) {
    return d->bus->ask_later<Result>([this, session, number, contact](std::function<void(Result)> answer) {
        if (auto now = dial_now(session, number, contact, answer)) answer(*now);
    }, kAsk).value_or(late());
}

// On the bus thread. Returns a refusal at once, or nothing: then `answer` is given OK or REFUSED later (only its first
// call counts).
std::optional<Result> Phone::dial_now(uint32_t session, const std::string& number, const std::string& contact,
                       std::function<void(Result)> answer) {
    {
        auto& x = *d;
        if (x.modem.empty()) return x.refused("no phone is connected for calls");
        if (session != x.session) return x.refused("that was an earlier link of the phone");
        if (number.empty() == contact.empty()) return Result{Said::Invalid, "a number or a contact, one of the two"};
        std::string to = number;
        std::string name;
        if (!contact.empty()) {
            auto it = std::find_if(x.contacts.begin(), x.contacts.end(), [&](const Contact& c) { return c.id == contact; });
            if (it == x.contacts.end() || it->numbers.empty()) return Result{Said::NoSuch, "no such contact"};
            to = it->numbers.front().number;
            name = it->name;
        }
        return dial_to(to, name, false, std::move(answer));
    }
}

// The one place that dials: for the view (dial_now) and for Nina (dial_for_nina), once each.
std::optional<Result> Phone::dial_to(const std::string& to, const std::string& name, bool ninas, std::function<void(Result)> answer) {
    {
        auto& x = *d;
        if (to.find_first_not_of("+0123456789*#- ()") != std::string::npos) return Result{Said::Invalid, "not a number"};
        // Dialled once: while a dial stands, another is refused here, never sent
        for (const auto& [id, c] : x.calls)
            if (c.out && (c.state == CallState::Dialling || c.state == CallState::Alerting))
                return x.refused("a call is being dialled already");
        Call c;
        c.id = x.next_call++;
        c.out = true;
        c.state = CallState::Dialling;   // from our asking (rule 1: shown as asked, not as done)
        c.number = to;
        c.name = name.empty() ? x.name_for(to) : name;
        x.calls[c.id] = c;
        x.last_out = to;
        x.offer.forget();                // a question is answered by one call, whoever made it
        if (ninas) { x.ninas_call = c.id; x.dialled = Dialled::Asked; }
        const uint32_t id = c.id;
        const std::string m = x.modem;
        const uint64_t waited = x.bus->after(kDialAnswerMs, [answer] { answer(Result{}); });
        x.bus->call(kOfono, m, "org.ofono.VoiceCallManager", "Dial",
                    [to](sd_bus_message* msg) { return sd_bus_message_append(msg, "ss", to.c_str(), "default"); },
                    [this, id, m, answer, waited](const Reply& r) {
                        auto& x = *d;
                        x.bus->cancel(waited);
                        auto it = x.calls.find(id);
                        if (it == x.calls.end() || !standing(it->second.state)) return answer(Result{});
                        Call& c = it->second;
                        const char* path = nullptr;
                        if (r.ok() && sd_bus_message_read_basic(r.m, 'o', &path) >= 0) {
                            if (c.path.empty()) c.path = path;
                            x.tell();
                            return answer(Result{});
                        }
                        if (r.error == "org.freedesktop.DBus.Error.NoReply" || r.error == "org.freedesktop.DBus.Error.Timeout" ||
                            r.error == "org.freedesktop.DBus.Error.TimedOut") {
                            // No answer to our Dial: the phone is asked what stands, never dialled again
                            answer(Result{});
                            if (!c.path.empty()) return;
                            x.bus->call(kOfono, m, "org.ofono.VoiceCallManager", "GetCalls", {}, [this, id](const Reply& g) {
                                auto& x = *d;
                                auto it = x.calls.find(id);
                                if (it == x.calls.end() || !standing(it->second.state) || !it->second.path.empty()) return;
                                std::vector<std::pair<std::string, Props>> list;
                                if (g.ok()) read_objects(g.m, list);
                                for (auto& [p, props] : list) {
                                    if (x.call_by_path(p)) continue;
                                    const auto s = props.count("State") ? state_of(props["State"].s()) : CallState::Unset;
                                    const auto n = props.count("LineIdentification") ? props["LineIdentification"].s() : "";
                                    if (standing(s) && !ringing(s) && vcard::key(n) == vcard::key(it->second.number)) {
                                        it->second.path = p;
                                        x.became(it->second, s);
                                        x.tell();
                                        return;
                                    }
                                }
                                x.end(it->second, Ended::Unconfirmed);
                                x.tell();
                            });
                            return;
                        }
                        // The phone refused the dial outright: its words in the log are oFono's error name only
                        std::fprintf(stderr, "phone: the phone refused the dial: %s\n", r.error.c_str());
                        x.end(c, Ended::Refused);
                        x.tell();
                        answer(x.refused("the phone refused the dial"));
                    },
                    uint64_t(x.cfg.dial_wait_ms));
        x.tell();
        return std::nullopt;
    }
}

namespace {
constexpr size_t kMatches = 5;      // spec v0.1 section 3: at most five

// A text as the model's field holds it (`size` bytes with its closing zero), cut between two characters: Nina's side takes
// no broken UTF-8, and a long name that she gives back is still that name.
std::string held(const std::string& s, size_t size) {
    if (s.size() < size) return s;
    size_t n = size - 1;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xc0) == 0x80) --n;
    return s.substr(0, n);
}
std::string lower(std::string s) {
    for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
// One space between words, none around them
std::string words(const std::string& s) {
    std::istringstream in(s);
    std::string out, w;
    while (in >> w) out += (out.empty() ? "" : " ") + w;
    return out;
}
// As her answer shows it
std::string shown(const Contact& c) { return held(c.name, 48); }
std::string whole_name(const Contact& c) { return names::fold(shown(c)); }
// The whole number, its writing left out: two numbers that differ in the country only are two
std::string digits(const std::string& number) {
    std::string out;
    for (char c : number) if (std::isdigit(static_cast<unsigned char>(c)) || (c == '+' && out.empty())) out += c;
    return out;
}
Matches given(Said said, Why why, const std::vector<const Contact*>& hits, bool with_numbers) {
    Matches out;
    out.said = said;
    out.why = why;
    out.total = uint32_t(hits.size());
    for (const auto* c : hits) {
        if (out.rows.size() == kMatches) break;
        out.rows.push_back({"", shown(*c), c->numbers});
        if (!with_numbers) for (auto& n : out.rows.back().numbers) n.number.clear();
    }
    return out;
}
Called not_dialled(Matches m) { return Called{std::move(m), "", ""}; }
Called not_dialled(Said said, Why why) { return not_dialled(given(said, why, {}, false)); }
// `name` folded. Those of whom it is the whole name come first: beyond the fifth they would never be offered.
std::vector<const Contact*> named(const std::vector<Contact>& all, const std::string& name) {
    std::vector<const Contact*> hits;
    for (const auto& c : all) if (whole_name(c).find(name) != std::string::npos) hits.push_back(&c);
    std::stable_partition(hits.begin(), hits.end(), [&](const Contact* c) { return whole_name(*c) == name; });
    return hits;
}
}  // namespace

Matches Phone::find(const std::string& name, bool with_numbers) {
    return d->bus->ask<Matches>([this, name = names::fold(name), with_numbers]() -> Matches {
        auto& x = *d;
        if (x.modem.empty()) return given(Said::Refused, Why::NoPhone, {}, false);
        if (x.fn_contacts != Fn::Ready) return given(Said::Refused, Why::NoContacts, {}, false);
        if (name.empty()) return given(Said::Invalid, Why::NotSaid, {}, false);   // never the book
        const auto hits = named(x.contacts, name);
        if (hits.empty()) return given(Said::NoSuch, Why::NoSuchName, {}, false);
        // No offer: a look-up asks nobody which one is meant, so `chosen` is not believed on it
        return given(Said::Ok, Why::Unset, hits, with_numbers);
    }, kAsk).value_or(given(Said::Refused, Why::NoAnswer, {}, false));
}

void Phone::dial_for_nina(const std::string& to, const std::string& name, const std::string& label, std::function<void(Called)> answer) {
    const auto n = digits(to);
    // A number and no code of the network's (*#): a forwarding set by a misheard word would be no call at all
    if (to.find_first_not_of("+0123456789- ()") != std::string::npos || n.size() < 3) return answer(not_dialled(Said::Invalid, Why::NotANumber));
    auto told = [answer, name, label](Result r) {
        if (r.said != Said::Ok) return answer(not_dialled(r.said, Why::PhoneSaidNo));
        Called out;
        out.not_dialled.said = Said::Ok;
        out.name = held(name, 48);
        out.label = label;
        answer(out);
    };
    if (auto now = dial_to(to, name, true, told)) told(*now);
}

Called Phone::call_to(const std::string& asked, const std::string& label, const std::string& number, bool chosen) {
    return d->bus->ask_later<Called>([this, name = names::fold(asked), spelled = names::spelled(asked), label = lower(words(label)), number,
                                      chosen](std::function<void(Called)> answer) {
        auto& x = *d;
        if (x.modem.empty()) return answer(not_dialled(Said::Refused, Why::NoPhone));
        for (const auto& [id, c] : x.calls) if (standing(c.state)) return answer(not_dialled(Said::Refused, Why::CallStands));
        if (name.empty()) {
            if (number.empty() || !label.empty()) return answer(not_dialled(Said::Invalid, Why::NotSaid));
            return dial_for_nina(number, "", "", answer);
        }
        if (x.fn_contacts != Fn::Ready) return answer(not_dialled(Said::Refused, Why::NoContacts));
        auto hits = named(x.contacts, name);
        if (hits.empty()) return answer(not_dialled(Said::NoSuch, Why::NoSuchName));
        std::vector<const Contact*> whole;
        for (const auto* c : hits) if (whole_name(*c) == name) whole.push_back(c);
        // A doubtful match is her question, never a call: several contacts, or one whose name was said in part
        if (hits.size() > 1) {
            const auto now = names::Offer::Clock::now();
            std::vector<std::string> meant;
            for (const auto* c : whole) meant.push_back(shown(*c));
            // `chosen` is the model's word: believed only of names it was given to ask about, all that sound like this one
            if (!chosen || !x.offer.covers(meant, now)) {
                auto several = given(Said::Refused, Why::Several, hits, false);
                std::vector<std::string> offered;   // those shown, not the rest of `total`
                for (const auto& c : several.rows) offered.push_back(c.name);
                x.offer.made(std::move(offered), now);
                return answer(not_dialled(std::move(several)));
            }
            x.offer.again(now);
            // "Stefan" or "Ștefan" was the question: the one written as it is given back. Unasked, the marks decide nothing:
            // speech leaves them out.
            std::vector<const Contact*> written;
            for (const auto* c : whole) if (names::spelled(shown(*c)) == spelled) written.push_back(c);
            if (!written.empty()) whole = std::move(written);
        }
        if (whole.empty()) return answer(not_dialled(given(Said::Refused, Why::Weak, hits, false)));
        const vcard::Number* one = nullptr;
        size_t fits = 0;
        for (const auto* c : whole)
            for (const auto& n : c->numbers) {
                if (!label.empty() && lower(n.label) != label) continue;
                if (!number.empty() && digits(n.number) != digits(number)) continue;
                if (one && digits(one->number) == digits(n.number)) continue;   // the same number twice is one
                one = &n;
                ++fits;
            }
        if (fits != 1)
            return answer(not_dialled(given(Said::Refused, whole.size() > 1 ? Why::Several : Why::WhichNumber, whole, false)));
        dial_for_nina(one->number, whole.front()->name, one->label, answer);
    }, kAsk).value_or(not_dialled(Said::Refused, Why::NoAnswer));
}

// The last number called: on this link, or else the newest outgoing one of the phone's own list. Whom is not said: her
// sentences read nothing out of the call history unasked.
Called Phone::redial() {
    return d->bus->ask_later<Called>([this](std::function<void(Called)> answer) {
        auto& x = *d;
        if (x.modem.empty()) return answer(not_dialled(Said::Refused, Why::NoPhone));
        for (const auto& [id, c] : x.calls) if (standing(c.state)) return answer(not_dialled(Said::Refused, Why::CallStands));
        std::string to;
        if (x.last_out) {
            to = *x.last_out;   // empty: the phone called somebody and did not say whom, so an older number would be a wrong one
        } else if (x.fn_history != Fn::Ready) {
            return answer(not_dialled(Said::Refused, Why::NoContacts));
        } else {
            const vcard::Recent* last = nullptr;
            for (const auto& r : x.recents)
                if (r.kind == vcard::Kind::Out && (!last || r.when > last->when)) last = &r;
            if (last) to = last->number;
        }
        if (to.empty()) return answer(not_dialled(Said::NoSuch, Why::NothingBefore));
        dial_for_nina(to, "", "", answer);
    }, kAsk).value_or(not_dialled(Said::Refused, Why::NoAnswer));
}

Result Phone::answer(uint32_t session, uint32_t call) {
    return d->bus->ask_later<Result>([this, session, call](std::function<void(Result)> done) {
        auto& x = *d;
        Result out;
        Call* c = x.the_call(session, call, out);
        if (!c) return done(out);
        if (c->state == CallState::Incoming) return x.ask(c->path, "org.ofono.VoiceCall", "Answer", done);
        if (c->state == CallState::Waiting) return x.ask(x.modem, "org.ofono.VoiceCallManager", "HoldAndAnswer", done);
        done(x.refused("only a ringing call is answered"));
    }, kAsk).value_or(late());
}

Result Phone::decline(uint32_t session, uint32_t call) {
    return d->bus->ask_later<Result>([this, session, call](std::function<void(Result)> done) {
        auto& x = *d;
        Result out;
        Call* c = x.the_call(session, call, out);
        if (!c) return done(out);
        if (!ringing(c->state)) return done(x.refused("only a ringing call is declined; a call is hung up"));
        c->ours_to_end = true;
        x.ask(c->path, "org.ofono.VoiceCall", "Hangup", done);
    }, kAsk).value_or(late());
}

Result Phone::hang_up(uint32_t session, uint32_t call) {
    return d->bus->ask_later<Result>([this, session, call](std::function<void(Result)> done) {
        auto& x = *d;
        Result out;
        Call* c = x.the_call(session, call, out);
        if (!c) return done(out);
        if (ringing(c->state)) return done(x.refused("a ringing call is declined, not hung up"));
        if (c->path.empty()) return done(x.refused("the phone has not confirmed the dial yet"));
        c->ours_to_end = true;
        x.ask(c->path, "org.ofono.VoiceCall", "Hangup", done);
    }, kAsk).value_or(late());
}

Result Phone::hold(uint32_t session, uint32_t call) {
    return d->bus->ask_later<Result>([this, session, call](std::function<void(Result)> done) {
        auto& x = *d;
        Result out;
        Call* c = x.the_call(session, call, out);
        if (!c) return done(out);
        if (c->state != CallState::Active) return done(x.refused("only an active call is held"));
        x.ask(x.modem, "org.ofono.VoiceCallManager", "SwapCalls", done);
    }, kAsk).value_or(late());
}

Result Phone::swap(uint32_t session, uint32_t call) {
    return d->bus->ask_later<Result>([this, session, call](std::function<void(Result)> done) {
        auto& x = *d;
        Result out;
        Call* c = x.the_call(session, call, out);
        if (!c) return done(out);
        if (c->state != CallState::Active && c->state != CallState::Held) return done(x.refused("nothing to swap with"));
        x.ask(x.modem, "org.ofono.VoiceCallManager", "SwapCalls", done);
    }, kAsk).value_or(late());
}

Result Phone::tones(uint32_t session, uint32_t call, const std::string& digits) {
    return d->bus->ask_later<Result>([this, session, call, digits](std::function<void(Result)> done) {
        auto& x = *d;
        Result out;
        Call* c = x.the_call(session, call, out);
        if (!c) return done(out);
        if (c->state != CallState::Active) return done(x.refused("tones go to an active call"));
        if (digits.empty() || digits.find_first_not_of("0123456789*#ABCD") != std::string::npos)
            return done(Result{Said::Invalid, "digits, * and # only"});
        x.ask(x.modem, "org.ofono.VoiceCallManager", "SendTones", done,
              [digits](sd_bus_message* m) { return sd_bus_message_append(m, "s", digits.c_str()); });
    }, kAsk).value_or(late());
}

ContactPage Phone::contacts(uint32_t session, const std::string& query, uint32_t from, uint32_t count) {
    return d->bus->ask<ContactPage>([this, session, query, from, count]() -> ContactPage {
        auto& x = *d;
        ContactPage out;
        if (x.modem.empty() || session != x.session || x.fn_contacts != Fn::Ready) { out.said = Said::Refused; return out; }
        // Opening the phone reads it again, when the last read is a minute old (Godwit's "when Phone opens")
        if (from == 0 && !x.syncing && std::chrono::steady_clock::now() - x.read_at > std::chrono::minutes(1)) x.sync();
        const auto digits = vcard::key(query);
        // A name as Nina's phone_find compares it (names::fold): "stefan" finds "Ștefan", "emile" "Émile"
        const auto name = names::fold(query);
        std::vector<const Contact*> hits;
        for (const auto& c : x.contacts) {
            bool hit = name.empty() || names::fold(c.name).find(name) != std::string::npos;
            if (!hit && digits.size() >= 3)
                for (const auto& n : c.numbers) hit = hit || vcard::key(n.number).find(digits) != std::string::npos;
            if (hit) hits.push_back(&c);
        }
        out.total = uint32_t(hits.size());
        for (uint32_t i = from; i < hits.size() && out.rows.size() < std::min<uint32_t>(count, 10); ++i) out.rows.push_back(*hits[i]);
        return out;
    }, kAsk).value_or(ContactPage{Said::Refused});
}

RecentPage Phone::recents(uint32_t session, uint32_t from, uint32_t count) {
    return d->bus->ask<RecentPage>([this, session, from, count]() -> RecentPage {
        auto& x = *d;
        RecentPage out;
        if (x.modem.empty() || session != x.session || x.fn_history != Fn::Ready) { out.said = Said::Refused; return out; }
        out.total = uint32_t(x.recents.size());
        const std::time_t now = std::time(nullptr);
        for (uint32_t i = from; i < x.recents.size() && out.rows.size() < std::min<uint32_t>(count, 10); ++i) {
            const auto& r = x.recents[i];
            RecentRow row;
            row.out = r.kind == vcard::Kind::Out;
            row.missed = r.kind == vcard::Kind::Missed;
            row.number = r.number;
            row.name = r.name.empty() ? x.name_for(r.number) : r.name;
            row.ago_s = r.when && r.when <= now ? uint32_t(now - r.when) : 0;
            out.rows.push_back(row);
        }
        return out;
    }, kAsk).value_or(RecentPage{Said::Refused});
}

Result Phone::pairing_open(uint32_t seconds) {
    return d->bus->ask<Result>([this, seconds]() -> Result {
        auto& x = *d;
        if (!x.parked) return x.refused("pairing opens only while the car is parked");
        if (x.adapter.empty()) return x.refused("there is no Bluetooth adapter");
        if (seconds == 0 || seconds > 600) return Result{Said::Invalid, "seconds: 1 to 600"};
        x.reply_pending(false);
        if (x.pairing_timer) x.bus->cancel(x.pairing_timer);
        x.visible(true, seconds);
        x.set_pairing(Pairing::Open);
        x.pairing_timer = x.bus->after(int(seconds) * 1000, [this] {
            auto& x = *d;
            x.pairing_timer = 0;
            if (x.pairing == Pairing::Open || x.pairing == Pairing::Confirm || x.pairing == Pairing::Failed) x.close_pairing(Pairing::Closed);
        });
        return Result{};
    }, kAsk).value_or(late());
}

Result Phone::pairing_confirm(const std::string& device, bool yes) {
    return d->bus->ask<Result>([this, device, yes]() -> Result {
        auto& x = *d;
        // Only the request that stands: a Yes after a Cancel changes nothing
        auto it = x.devices.find(x.pending_device);
        if (!x.pending || it == x.devices.end() || it->second.id != device) return x.refused("no pairing of that phone is waiting");
        const std::string path = x.pending_device;
        x.reply_pending(yes);
        if (!yes) { x.set_pairing(Pairing::Open); return Result{}; }
        // If the phone gives up after our Yes, BlueZ may not say so (Godwit's 30 s)
        x.confirm_timer = x.bus->after(kConfirmMs, [this, path] {
            auto& x = *d;
            x.confirm_timer = 0;
            auto it = x.devices.find(path);
            if (x.pairing == Pairing::Confirm && (it == x.devices.end() || !it->second.paired)) x.set_pairing(Pairing::Failed);
        });
        return Result{};
    }, kAsk).value_or(late());
}

Result Phone::select(const std::string& device) {
    return d->bus->ask<Result>([this, device]() -> Result {
        auto& x = *d;
        Device* dv = x.device_by_id(device);
        if (!dv || !dv->paired) return Result{Said::NoSuch, "no such paired phone"};
        // A switch waits for the call to end (IVX-CON 3.1)
        const auto link = x.modems.find(x.modem);
        const bool other = link == x.modems.end() || !link->second.count("Serial") || link->second.at("Serial").s() != dv->address;
        for (const auto& [id, c] : x.calls) if (other && standing(c.state)) return x.refused("a call is on: the other phone after it");
        x.selected = device;
        x.pick_modem();
        x.declined.erase(dv->path);   // a person asks: paged anew, if no other phone is in use
        x.page(dv->path);
        x.pump();
        x.tell();
        return Result{};
    }, kAsk).value_or(late());
}

Result Phone::forget(const std::string& device) {
    return d->bus->ask_later<Result>([this, device](std::function<void(Result)> done) {
        auto& x = *d;
        Device* dv = x.device_by_id(device);
        if (!dv || x.adapter.empty()) return done(Result{Said::NoSuch, "no such phone"});
        const std::string path = dv->path, address = dv->address;
        x.declined.insert(path);   // never paged again
        x.paging.stop(path);
        // What memory held of it goes at once, whatever BlueZ answers
        if (x.book_of == address) x.forget_book();
        if (x.selected == device) x.selected.clear();
        x.bus->call(kBluez, x.adapter, "org.bluez.Adapter1", "RemoveDevice",
                    [path](sd_bus_message* m) { return sd_bus_message_append(m, "o", path.c_str()); },
                    [this, done](const Reply& r) {
                        d->tell();
                        done(r.ok() ? Result{} : Result{Said::Refused, "Bluetooth did not remove the bond"});
                    });
    }, kAsk).value_or(late());
}

Result Phone::car(bool parked, uint32_t lasts_ms) {
    return d->bus->ask<Result>([this, parked, lasts_ms]() -> Result {
        auto& x = *d;
        if (x.parked_timer) { x.bus->cancel(x.parked_timer); x.parked_timer = 0; }
        x.parked = parked;
        if (parked && lasts_ms) x.parked_timer = x.bus->after(int(lasts_ms), [this] {
            auto& x = *d;
            x.parked_timer = 0;
            x.parked = false;
            if (x.pairing == Pairing::Open || x.pairing == Pairing::Confirm) x.close_pairing(Pairing::Closed);
            x.tell();
        });
        if (!parked && (x.pairing == Pairing::Open || x.pairing == Pairing::Confirm)) x.close_pairing(Pairing::Closed);
        x.tell();
        return Result{};
    }, kAsk).value_or(late());
}

}  // namespace phone
