// The phone presenter's process, of the stand-ins of BlueZ, oFono and obexd on a private D-Bus: phone_test PRESENTER STANDIN [CASE]
//
// Each case starts its own private bus, the stand-ins and the presenter, and asks the presenter as the view and Nina would
// (TIPC, the model's operations); the stand-ins are scripted and their log read over the private bus. Nothing here
// touches the system bus. Apache-2.0.
//
// IVX-IMP-003 v0.2 step 3: "states, dial once, decline vs hang up, contacts never on disk (a check of the tmpfs path),
// forget drops memory"; and Godwit's handled cases (section 12): the bus not up yet, the modem gone during a call, a
// phone refusing a page, a pairing cancelled. Revisor's rulings: UNCONFIRMED settled by asking; SoundTo never a card
// connected here; pairing only parked.
#include "NodeRef.hh"
#include "TipcMux.hh"
#include "lib/PhonePlugin.hh"
#include "lib/ivx_plugin_codecs.hh"
#include "system/services/sm/sm.pb.h"

#include <systemd/sd-bus.h>

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <poll.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

extern char** environ;

namespace rt = ::theia::runtime;
using namespace system_phone;
using namespace system_ivx_plugin;
THEIA_DECLARE_REMOTE_CODEC(system_services_sm_SystemBoot)
THEIA_DECLARE_REMOTE_CODEC(system_services_sm_StartupComplete)
THEIA_DECLARE_REMOTE_CODEC(system_services_sm_VehicleObserved)

static std::string presenter_bin, standin_py, audiod_bin, manifest_yaml;
static std::vector<pid_t> children;
static std::vector<std::string> scratch;

static void cleanup() {
    for (pid_t p : children) if (p > 0) kill(p, SIGKILL);
    for (pid_t p : children) if (p > 0) waitpid(p, nullptr, 0);
    children.clear();
    for (const auto& d : scratch) std::system(("rm -rf '" + d + "'").c_str());
    scratch.clear();
}

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "Failed at %d: %s\n", __LINE__, #c); cleanup(); std::_Exit(1); } } while (false)

static void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

static pid_t spawn(const std::vector<std::string>& argv, const std::vector<std::string>& env_extra, int out_fd = -1, int err_fd = -1) {
    std::vector<char*> a;
    for (const auto& s : argv) a.push_back(const_cast<char*>(s.c_str()));
    a.push_back(nullptr);
    std::vector<std::string> env;
    for (char** e = environ; *e; ++e) env.emplace_back(*e);
    for (const auto& e : env_extra) env.push_back(e);
    std::vector<char*> ep;
    for (auto& e : env) ep.push_back(const_cast<char*>(e.c_str()));
    ep.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (out_fd >= 0) posix_spawn_file_actions_adddup2(&fa, out_fd, 1);
    if (err_fd >= 0) posix_spawn_file_actions_adddup2(&fa, err_fd, 2);
    pid_t pid = 0;
    const int r = posix_spawn(&pid, a[0], &fa, nullptr, a.data(), ep.data());
    posix_spawn_file_actions_destroy(&fa);
    CHECK(r == 0);
    children.push_back(pid);
    return pid;
}

static void stop(pid_t pid) {
    kill(pid, SIGTERM);
    waitpid(pid, nullptr, 0);
    for (auto& p : children) if (p == pid) p = 0;
}

static std::string temp_dir(const char* base) {
    std::string t = std::string(base) + "/phone-XXXXXX";
    CHECK(mkdtemp(t.data()));
    scratch.push_back(t);
    return t;
}

static bool in_memory(const std::string& dir) {
    struct statfs s{};
    return statfs(dir.c_str(), &s) == 0 && s.f_type == 0x01021994;
}

static std::vector<std::string> files_in(const std::string& dir) {
    std::vector<std::string> out;
    if (DIR* d = opendir(dir.c_str())) {
        while (const dirent* e = readdir(d)) if (e->d_name[0] != '.') out.emplace_back(e->d_name);
        closedir(d);
    }
    return out;
}

static bool exists(const std::string& path) { struct stat s{}; return stat(path.c_str(), &s) == 0; }

// ---- the rig ---------------------------------------------------------------------------------------------------
struct Rig {
    std::string dir, socket, address, vcards, config, aa;
    pid_t bus = 0, standin = 0, presenter = 0;
    int standin_out = -1;     // kept open: a stand-in that prints into a closed pipe dies of it
    sd_bus* client = nullptr;

    Rig() {
        dir = temp_dir("/tmp");     // a short path: a unix socket's name is at most 107 bytes
        socket = dir + "/bus";
        address = "unix:path=" + socket;
        vcards = temp_dir("/dev/shm");
        CHECK(in_memory(vcards));
        config = dir + "/phone.json";
        aa = dir + "/aa";    // the Android Auto plugin's hand-over socket: there only while a case listens on it
        std::ofstream(config) << "{\"package\": \"system.phone\", \"nodes\": {\"phone_plugin\": {\"bus\": \"" << address
                              << "\", \"contacts_again_s\": 600, \"aa_handoff\": \"" << aa << "\"}}}\n";
    }
    // The config with other times: the pauses between pages in `unit` ms, a lost link's memory kept `kept` ms.
    void times(uint32_t unit, uint32_t kept) {
        std::ofstream(config) << "{\"package\": \"system.phone\", \"nodes\": {\"phone_plugin\": {\"bus\": \"" << address
                              << "\", \"contacts_again_s\": 600, \"aa_handoff\": \"" << aa << "\", \"page_unit_ms\": " << unit
                              << ", \"book_kept_ms\": " << kept << "}}}\n";
    }
    ~Rig() {
        if (client) sd_bus_flush_close_unref(client);
        cleanup();
        if (standin_out >= 0) close(standin_out);
    }

    // `deaf`: a system bus that delivers nothing to its clients, not even the bus driver's own replies.
    void start_bus(bool deaf = false) {
        const std::string conf = dir + "/bus.conf";
        std::ofstream(conf) << "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\" "
                               "\"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n<busconfig><type>" << (system ? "system" : "session") << "</type>"
                            << "<listen>" << address << "</listen><auth>EXTERNAL</auth><policy context=\"default\">"
                            << (deaf ? "<allow send_destination=\"*\"/><allow own=\"*\"/>"
                                       : "<allow send_destination=\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/><allow own=\"*\"/>")
                            << "</policy></busconfig>\n";
        bus = spawn({"/usr/bin/dbus-daemon", "--nofork", "--nopidfile", "--config-file=" + conf}, {});
        for (int i = 0; i < 100 && !exists(socket); ++i) sleep_ms(50);
        CHECK(exists(socket));
    }

    // The three stand-ins; "ready" read from their output before going on.
    void start_standins(const std::vector<std::string>& more = {}) {
        int p[2];
        CHECK(pipe(p) == 0);
        std::vector<std::string> argv = {"/usr/bin/python3", "-I", standin_py, "--address", address, "--serve", "bluez,ofono,obex"};
        for (const auto& m : more) argv.push_back(m);
        standin = spawn(argv, {"STANDIN_OBEX_CACHE=" + dir}, p[1]);
        close(p[1]);
        std::string seen;
        char buf[256];
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        bool want_ready = true;
        for (const auto& m : more) if (m == "--after") want_ready = false;
        while (std::chrono::steady_clock::now() < end) {
            const ssize_t n = read(p[0], buf, sizeof buf);
            if (n <= 0) break;
            seen.append(buf, size_t(n));
            if (seen.find(want_ready ? "ready" : "started") != std::string::npos) break;
        }
        standin_out = p[0];
        CHECK(seen.find(want_ready ? "ready" : "started") != std::string::npos);
        if (!client) {
            CHECK(sd_bus_new(&client) >= 0);
            CHECK(sd_bus_set_address(client, address.c_str()) >= 0);
            CHECK(sd_bus_set_bus_client(client, 1) >= 0);
            CHECK(sd_bus_start(client) >= 0);
        }
    }

    void start_presenter(const std::string& vcard_dir = "") {
        presenter = spawn({presenter_bin}, {"THEIA_CONFIG=" + config, "RUNTIME_DIRECTORY=" + (vcard_dir.empty() ? vcards : vcard_dir)});
    }
    // As the image and ivx-hmi's general check start it: the bus "system", found by DBUS_SYSTEM_BUS_ADDRESS (here ours), and
    // no RUNTIME_DIRECTORY of the test's.
    void start_presenter_as_installed() {
        const std::string installed = dir + "/installed.json";
        std::ofstream(installed) << "{\"package\": \"system.phone\", \"nodes\": {\"phone_plugin\": {\"bus\": \"system\"}}}\n";
        presenter = spawn({presenter_bin}, {"THEIA_CONFIG=" + installed, "DBUS_SYSTEM_BUS_ADDRESS=" + address});
    }

    void up(const std::string& vcard_dir = "") {
        start_bus();
        start_standins();
        start_presenter(vcard_dir);
        CHECK(now().has_stamp);
    }

    // A stand-in's scripted action: {"action": {...}} to the daemon of that name. Its JSON answer.
    std::string doing(const char* daemon, const std::string& json) {
        sd_bus_error e = SD_BUS_ERROR_NULL;
        sd_bus_message* r = nullptr;
        CHECK(sd_bus_call_method(client, daemon, "/org/ivx/test/Standin", "org.ivx.test.Standin", "Do", &e, &r, "s", json.c_str()) >= 0);
        const char* s = nullptr;
        CHECK(sd_bus_message_read(r, "s", &s) >= 0);
        std::string out = s;
        sd_bus_message_unref(r);
        sd_bus_error_free(&e);
        if (out.find("\"error\"") != std::string::npos) std::fprintf(stderr, "stand-in said: %s\n", out.c_str());
        return out;
    }
    std::string log() {
        sd_bus_error e = SD_BUS_ERROR_NULL;
        sd_bus_message* r = nullptr;
        // Before the stand-ins own their names (a late daemon) there is no log to read yet
        if (sd_bus_call_method(client, "org.ofono", "/org/ivx/test/Standin", "org.ivx.test.Standin", "Log", &e, &r, "") < 0) {
            sd_bus_error_free(&e);
            return "[]";
        }
        const char* s = nullptr;
        CHECK(sd_bus_message_read(r, "s", &s) >= 0);
        std::string out = s;
        sd_bus_message_unref(r);
        return out;
    }
    // How many of the log's entries have this member (and, when given, mention this text).
    int called(const std::string& member, const std::string& with = "") {
        const std::string all = log(), key = "\"member\": \"" + member + "\"";
        int n = 0;
        for (size_t at = 0; (at = all.find(key, at)) != std::string::npos; at += key.size()) {
            const size_t from = all.rfind('{', at), to = all.find('}', at);
            if (with.empty() || all.substr(from, to - from).find(with) != std::string::npos) ++n;
        }
        return n;
    }

    // The presenter, asked over TIPC.
    struct Phone { static constexpr const char* kNodeName = "phone_plugin"; };
    template <class Answer, class Request> Answer ask(const Request& m) {
        rt::RemoteRef<Phone, 0xD0495301u, 28u> ref;
        for (int i = 0; i < 100 && !ref.connect(100); ++i) sleep_ms(50);
        const auto r = rt::call<Answer>(ref, m, 0, 8000);
        if (r.tag != rt::CallTag::Reply) {
            int status = 0;
            const bool gone = presenter > 0 && waitpid(presenter, &status, WNOHANG) == presenter;
            std::fprintf(stderr, "the presenter's answer: tag %d%s\n", int(r.tag),
                         gone ? (WIFSIGNALED(status) ? " (it died of a signal)" : " (it exited)") : "");
            if (gone && WIFSIGNALED(status)) std::fprintf(stderr, "signal %d\n", WTERMSIG(status));
        }
        CHECK(r.tag == rt::CallTag::Reply);
        return r.reply;
    }
    PhoneState now() { return ask<PhoneState>(PhoneNow{}); }
    bool until(const std::function<bool(const PhoneState&)>& ok, int ms = 5000) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < end) {
            if (ok(now())) return true;
            sleep_ms(50);
        }
        return ok(now());
    }
    const system_phone_PhoneCall* call(const PhoneState& s, PhoneCallState state) {
        for (size_t i = 0; i < s.active_count; ++i) if (s.active[i].state == state) return &s.active[i];
        return nullptr;
    }
    // A phone paired and connected, its hands-free modem up: calls are READY
    uint32_t phone_connected() {
        doing("org.bluez", "{\"phone\": {\"paired\": true, \"connected\": true, \"trusted\": true}}");
        doing("org.ofono", "{\"modem\": {}}");
        CHECK(until([](const PhoneState& s) { return s.calls == PHONE_READY && s.session > 0; }));
        return now().session;
    }
};

template <size_t N> static void put(char (&to)[N], const std::string& from) { to[from.copy(to, N - 1)] = '\0'; }
template <class M> static M on(uint32_t session, uint32_t call) { M m{}; m.session = session; m.call = call; return m; }

// ivx-audiod's fixture, the audio service on its simulated backend (ivx-hmi audiod/fixture.cpp): the node port at the
// product's address (TIPC's names are this test's namespace's), this plugin's own plugin.yaml in its plugins and the
// platform's entry of the phone's part, and a stand-in of the phone's Bluetooth card. Commands on its stdin, "done" after each.
struct Audio {
    std::string dir;
    pid_t pid = 0;
    int in = -1, out = -1;
    std::string seen;
    bool log_too = false;   // its log in `seen` as well (node.phase); only for a short case, which reads it

    explicit Audio(const std::string& d, bool with_log = false) : dir(d + "/audio"), log_too(with_log) {
#if defined(__aarch64__)
        const std::string arch = "/view/aarch64";
#else
        const std::string arch = "/view/x86_64";
#endif
        std::string version;    // of plugin.yaml: its folder has the view
        std::ifstream lines(manifest_yaml);
        for (std::string line; std::getline(lines, line);)
            if (line.rfind("version: ", 0) == 0) version = line.substr(9, line.find_first_of(" #", 9) - 9);
        const std::string view = "/plugins/phone" + arch + "/" + version;
        for (const std::string& sub : std::vector<std::string>{"", "/state", "/plugins", "/plugins/phone", "/plugins/phone/view", "/plugins/phone" + arch, view, "/services"})
            mkdir((dir + sub).c_str(), 0700);
        std::ofstream(dir + view + "/libPhoneView.so") << "x";   // its view is there, as installed (not loaded here)
        std::ifstream from(manifest_yaml);
        std::ofstream(dir + "/plugins/phone/plugin.yaml") << from.rdbuf();
        std::ofstream(dir + "/services/phone.yaml") << "name: phone\nunit: wireplumber@bluetooth.service\naudio: {role: Call}\n";   // audiod/README.md: the unit that makes the call's sound
        start();
    }
    ~Audio() { end(); }
    void start() {
        int i[2], o[2];
        CHECK(pipe(i) == 0 && pipe(o) == 0);
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, i[0], 0);
        posix_spawn_file_actions_adddup2(&fa, o[1], 1);
        if (log_too) posix_spawn_file_actions_adddup2(&fa, o[1], 2);
        posix_spawn_file_actions_addclose(&fa, i[1]);
        posix_spawn_file_actions_addclose(&fa, o[0]);
        // --call-state: where a call's mute outlives the service's restart, as the product's does in /run/ivx
        const std::vector<std::string> argv = {audiod_bin, "--socket", dir + "/audio.sock", "--plugins", dir + "/plugins", "--services", dir + "/services",
                                               "--node", "--call-state", dir + "/state"};
        std::vector<char*> a;
        for (const auto& x : argv) a.push_back(const_cast<char*>(x.c_str()));
        a.push_back(nullptr);
        char* env[] = {const_cast<char*>("LC_ALL=C.UTF-8"), const_cast<char*>("QT_QPA_PLATFORM=offscreen"), nullptr};
        CHECK(posix_spawn(&pid, a[0], &fa, nullptr, a.data(), env) == 0);
        posix_spawn_file_actions_destroy(&fa);
        children.push_back(pid);
        close(i[0]);
        close(o[1]);
        in = i[1];
        out = o[0];
        seen.clear();
        CHECK(wait_for("listening", 0, 10000));
    }
    void end() {
        if (pid) stop(pid);
        pid = 0;
        if (in >= 0) close(in);
        if (out >= 0) close(out);
        in = out = -1;
    }
    bool wait_for(const std::string& text, size_t from, int ms) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (seen.find(text, from) == std::string::npos) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
            if (left <= 0) return false;
            pollfd f{out, POLLIN, 0};
            if (poll(&f, 1, int(left)) <= 0) continue;
            char buf[512];
            const ssize_t n = read(out, buf, sizeof buf);
            if (n <= 0) return false;
            seen.append(buf, size_t(n));
        }
        return true;
    }
    std::string tell(const std::string& command) {   // what it printed, once carried out
        const size_t from = seen.size();
        const std::string line = command + "\n";
        CHECK(write(in, line.data(), line.size()) == ssize_t(line.size()));
        CHECK(wait_for("done\n", from, 20000));
        return seen.substr(from);
    }
    // The phone's sound as it is heard: 1 while its Call turn is granted, 0 while not
    bool heard(const char* gain, int ms = 4000) {
        const std::string want = std::string("volume wireplumber@bluetooth.service ") + gain + "\n";
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        std::string last;
        do {
            last = tell("volume");
            if (last.find(want) != std::string::npos) return true;
            sleep_ms(100);
        } while (std::chrono::steady_clock::now() < until);
        std::fprintf(stderr, "heard: %s not in %s\n", want.c_str(), last.c_str());
        return false;
    }
};

static uint32_t answered_call(Rig& r, uint32_t s) {
    r.doing("org.ofono", "{\"ring\": {\"number\": \"+1-555-0101\"}}");
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_INCOMING); }));
    const uint32_t id = r.call(r.now(), PHONE_INCOMING)->call;
    CHECK(r.ask<PhoneAnswer>(on<PhoneAnswerAsk>(s, id)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_ACTIVE); }));
    return id;
}

// ---- the cases ---------------------------------------------------------------------------------------------------

// Godwit: the bus retried until it is up. The presenter starts before the bus exists.
static void bus_not_up_yet() {
    Rig r;
    r.start_presenter();
    CHECK(r.now().calls == PHONE_FUNCTION_UNSET);
    sleep_ms(1200);
    r.start_bus();
    r.start_standins();
    r.phone_connected();
}

// A bus that answers nothing, not even its driver's replies: the presenter still answers the node at once, all along (a
// synchronous call to the bus on the thread that serves the node held it 5 s and more).
static void bus_does_not_answer() {
    Rig r;
    r.start_bus(true);
    r.start_presenter_as_installed();
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    long worst = 0;
    while (std::chrono::steady_clock::now() < end) {
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(r.now().calls == PHONE_FUNCTION_UNSET);
        worst = std::max(worst, long(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()));
        sleep_ms(200);
    }
    std::fprintf(stderr, "the slowest answer: %ld ms\n", worst);
    CHECK(worst < 500);
}

// A daemon that comes late: the presenter is on the bus first, BlueZ and oFono own their names a second later.
static void daemons_come_late() {
    Rig r;
    r.start_bus();
    r.start_standins({"--after", "1.0", "--settling", "3"});
    r.start_presenter();
    CHECK(r.now().calls == PHONE_FUNCTION_UNSET);
    // Each first call is refused three times, whatever the machine's speed: only a presenter that tries again gets past
    CHECK(r.until([&](const PhoneState&) { return r.called("RequestDefaultAgent") == 1; }, 10000));
    CHECK(r.called("RegisterAgent") >= 4);
    r.phone_connected();
}

static void ring_then_answer() {
    Rig r;
    r.up();
    const uint32_t s = r.phone_connected();
    r.doing("org.ofono", "{\"ring\": {\"number\": \"+1-555-0101\"}}");
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_INCOMING); }));
    const uint32_t id = r.call(r.now(), PHONE_INCOMING)->call;
    CHECK(r.ask<PhoneAnswer>(on<PhoneAnswerAsk>(s, id)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_ACTIVE); }));
    CHECK(r.called("Answer") == 1);
    // The ringing number is a contact of the phone's book: the call has its name, once the book is read
    CHECK(r.until([&](const PhoneState& st) { const auto* c = r.call(st, PHONE_ACTIVE); return c && std::string(c->name) == "Ada Example"; }));
}

// Decline apart from HangUp: a ring is declined (its own Hangup), never hung up; a call is hung up, never declined.
static void decline_is_not_hang_up() {
    Rig r;
    r.up();
    const uint32_t s = r.phone_connected();
    r.doing("org.ofono", "{\"ring\": {}}");
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_INCOMING); }));
    uint32_t id = r.call(r.now(), PHONE_INCOMING)->call;
    CHECK(r.ask<PhoneAnswer>(on<PhoneHangUpAsk>(s, id)).reason == PLUGIN_REFUSED);
    CHECK(r.called("Hangup") == 0);
    CHECK(r.ask<PhoneAnswer>(on<PhoneDeclineAsk>(s, id)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { const auto* c = r.call(st, PHONE_ENDED); return c && c->ended == PHONE_ENDED_LOCAL; }));
    CHECK(r.called("Hangup") == 1 && r.called("HangupAll") == 0);
    // An answered call: Decline refused, HangUp ends it
    r.doing("org.ofono", "{\"ring\": {\"number\": \"+1-555-0102\"}}");
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_INCOMING); }));
    id = r.call(r.now(), PHONE_INCOMING)->call;
    CHECK(r.ask<PhoneAnswer>(on<PhoneAnswerAsk>(s, id)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_ACTIVE); }));
    CHECK(r.ask<PhoneAnswer>(on<PhoneDeclineAsk>(s, id)).reason == PLUGIN_REFUSED);
    CHECK(r.called("Hangup") == 1);
    CHECK(r.ask<PhoneAnswer>(on<PhoneHangUpAsk>(s, id)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { return !r.call(st, PHONE_ACTIVE); }));
    CHECK(r.called("Hangup") == 2 && r.called("HangupAll") == 0);
}

// Dialled once: DIALLING from our asking; a second Dial while one stands is refused here and never sent.
static void dial_once() {
    Rig r;
    r.up();
    const uint32_t s = r.phone_connected();
    PhoneDial d{};
    d.session = s;
    put(d.number, "+1-555-0110");
    const auto a = r.ask<PhoneAnswer>(d);
    CHECK(a.reason == PLUGIN_OK);
    CHECK(a.state.active_count == 1 && a.state.active[0].state == PHONE_DIALLING && a.state.active[0].direction == PHONE_OUT);
    CHECK(r.ask<PhoneAnswer>(d).reason == PLUGIN_REFUSED);
    put(d.number, "+1-555-0111");
    CHECK(r.ask<PhoneAnswer>(d).reason == PLUGIN_REFUSED);
    sleep_ms(300);
    CHECK(r.called("Dial") == 1);
    r.doing("org.ofono", "{\"far_alerting\": {}}");
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_ALERTING); }));
    r.doing("org.ofono", "{\"far_answer\": {}}");
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_ACTIVE) && st.active_count == 1; }));
    r.doing("org.ofono", "{\"far_hangup\": {}}");
    CHECK(r.until([&](const PhoneState& st) { const auto* c = r.call(st, PHONE_ENDED); return c && c->ended == PHONE_ENDED_REMOTE; }));
    CHECK(r.called("Dial") == 1);
}

// A Dial the phone refuses outright: REFUSED in the answer, the call ENDED REFUSED, never dialled again (revisor, step 3).
// A HangUp before oFono's call object exists is refused; once it exists (DIALLING by oFono), HangUp ends the dial.
static void dial_refused() {
    Rig r;
    r.up();
    const uint32_t s = r.phone_connected();
    r.doing("org.ofono", "{\"refuse_dial\": {\"error\": \"org.ofono.Error.Failed\"}}");
    const int asked = r.called("GetCalls");   // once at connect
    PhoneDial d{};
    d.session = s;
    put(d.number, "+1-555-0110");
    const auto a = r.ask<PhoneAnswer>(d);
    CHECK(a.reason == PLUGIN_REFUSED);
    const auto* c = r.call(a.state, PHONE_ENDED);
    CHECK(c && c->ended == PHONE_ENDED_REFUSED);
    sleep_ms(300);
    CHECK(r.called("Dial") == 1 && r.called("GetCalls") == asked);   // not settled by asking: refused is refused
    // The phone takes dials again: once oFono's call object is there, HangUp ends the dial
    r.doing("org.ofono", "{\"refuse_dial\": {\"error\": \"\"}}");
    const auto b = r.ask<PhoneAnswer>(d);
    CHECK(b.reason == PLUGIN_OK);
    c = r.call(b.state, PHONE_DIALLING);
    CHECK(c != nullptr);
    const uint32_t id = c->call;
    CHECK(r.ask<PhoneAnswer>(on<PhoneHangUpAsk>(s, id)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) {   // the refused one is still shown, ended: this one by its id
        for (size_t i = 0; i < st.active_count; ++i)
            if (st.active[i].call == id) return st.active[i].state == PHONE_ENDED && st.active[i].ended == PHONE_ENDED_LOCAL;
        return false;
    }));
    CHECK(r.called("Dial") == 2 && r.called("Hangup") == 1);
}

// A Dial the phone never answers: settled by asking the phone (GetCalls), never by dialling again.
// CON-T02: no retry on an uncertain dial (tests/GATE.md)
static void dial_unconfirmed() {
    Rig r;
    r.up();
    const uint32_t s = r.phone_connected();
    r.doing("org.ofono", "{\"dial_unanswered\": {\"dialled\": false}}");
    PhoneDial d{};
    d.session = s;
    put(d.number, "+1-555-0112");
    CHECK(r.ask<PhoneAnswer>(d).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { const auto* c = r.call(st, PHONE_ENDED); return c && c->ended == PHONE_ENDED_UNCONFIRMED; }, 40000));
    CHECK(r.called("Dial") == 1 && r.called("GetCalls") >= 2);   // once at the link, once to settle
}

// The phone dialled, but its answer to our Dial was lost: one call, the phone's, never two.
static void dial_answer_lost() {
    Rig r;
    r.up();
    const uint32_t s = r.phone_connected();
    r.doing("org.ofono", "{\"dial_unanswered\": {\"dialled\": true}}");
    PhoneDial d{};
    d.session = s;
    put(d.number, "+1-555-0113");
    CHECK(r.ask<PhoneAnswer>(d).reason == PLUGIN_OK);
    r.doing("org.ofono", "{\"far_alerting\": {}}");
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_ALERTING) && st.active_count == 1; }));
    r.doing("org.ofono", "{\"far_answer\": {}}");
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_ACTIVE) && st.active_count == 1; }));
    CHECK(r.called("Dial") == 1);
}

// Godwit: the modem gone during a call, with no CallRemoved: the call ends, its reason the link.
// CON-T07: the phone's link lost during a call (tests/GATE.md)
static void modem_gone_during_a_call() {
    Rig r;
    r.up();
    const uint32_t s = r.phone_connected();
    r.doing("org.ofono", "{\"ring\": {}}");
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_INCOMING); }));
    CHECK(r.ask<PhoneAnswer>(on<PhoneAnswerAsk>(s, r.call(r.now(), PHONE_INCOMING)->call)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_ACTIVE); }));
    r.doing("org.ofono", "{\"modem_gone\": {}}");
    CHECK(r.until([&](const PhoneState& st) {
        const auto* c = r.call(st, PHONE_ENDED);
        return c && c->ended == PHONE_ENDED_LINK && !r.call(st, PHONE_ACTIVE) && st.calls == PHONE_FUNCTION_UNSET;
    }));
}

static void network_ends_the_call() {
    Rig r;
    r.up();
    const uint32_t s = r.phone_connected();
    r.doing("org.ofono", "{\"ring\": {}}");
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_INCOMING); }));
    CHECK(r.ask<PhoneAnswer>(on<PhoneAnswerAsk>(s, r.call(r.now(), PHONE_INCOMING)->call)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_ACTIVE); }));
    r.doing("org.ofono", "{\"far_hangup\": {\"reason\": \"network\"}}");
    CHECK(r.until([&](const PhoneState& st) { const auto* c = r.call(st, PHONE_ENDED); return c && c->ended == PHONE_ENDED_NETWORK; }));
}

static void signal_carrier_battery() {
    Rig r;
    r.up();
    r.phone_connected();
    CHECK(r.until([](const PhoneState& st) { return st.signal == 4 && st.battery == 4 && std::string(st.carrier) == "Example Net"; }));
    r.doing("org.ofono", "{\"network\": {\"strength\": 20, \"name\": \"Other Net\", \"battery\": 1}}");
    CHECK(r.until([](const PhoneState& st) { return st.signal == 1 && st.battery == 1 && std::string(st.carrier) == "Other Net"; }));
}

// Contacts in memory: obexd writes into the directory in memory, and each file is unlinked as soon as it is read.
static void contacts_in_memory() {
    Rig r;
    r.up();
    const uint32_t s = r.phone_connected();
    CHECK(r.until([](const PhoneState& st) { return st.contacts == PHONE_READY && st.history == PHONE_READY; }));
    const std::string written = r.doing("org.bluez.obex", "{\"written\": {}}");
    CHECK(written.find(r.vcards + "/") != std::string::npos);      // obexd was given our directory, in memory
    CHECK(written.find(r.dir) == std::string::npos);                // and never its own cache
    CHECK(files_in(r.vcards).empty());                               // nothing of it is left there
    CHECK(files_in(r.dir).size() == 3);                              // bus, bus.conf, phone.json: no vCard
    PhoneContactsAsk q{};
    q.session = s;
    q.count = 10;
    auto page = r.ask<PhoneContacts>(q);
    CHECK(page.reason == PLUGIN_OK && page.total == 4 && page.rows_count == 4);
    put(q.query, "ada");
    page = r.ask<PhoneContacts>(q);
    CHECK(page.reason == PLUGIN_OK && page.total == 2);
    q.count = 1;
    q.from = 1;
    page = r.ask<PhoneContacts>(q);
    CHECK(page.total == 2 && page.rows_count == 1);                  // a page at a time
    PhoneRecentsAsk rq{};
    rq.session = s;
    rq.count = 10;
    const auto recent = r.ask<PhoneRecents>(rq);
    CHECK(recent.reason == PLUGIN_OK && recent.total == 3);
    int missed = 0;
    for (size_t i = 0; i < recent.rows_count; ++i) missed += recent.rows[i].missed;
    CHECK(missed == 1);
}

// Where the directory is not in memory, no contact is read at all: the presenter refuses, obexd is never asked.
static void contacts_never_on_disk() {
    Rig r;
    const std::string disk = temp_dir(std::getenv("TEST_TMPDIR") ? std::getenv("TEST_TMPDIR") : "/var/tmp");
    CHECK(!in_memory(disk));
    r.up(disk);
    r.phone_connected();
    CHECK(r.until([](const PhoneState& st) { return st.contacts == PHONE_FAILED && st.history == PHONE_FAILED; }));
    CHECK(r.called("CreateSession") == 0);
    CHECK(files_in(disk).empty());
}

// Godwit: a phone refusing the phonebook. At the session: REFUSED; a transfer that fails: FAILED.
// CON-T04: the refusal at the start (tests/GATE.md)
static void page_refused() {
    {
        Rig r;
        r.up();
        r.doing("org.bluez.obex", "{\"refuse\": {\"at\": \"session\", \"error\": \"org.bluez.obex.Error.Forbidden\"}}");
        r.phone_connected();
        CHECK(r.until([](const PhoneState& st) { return st.contacts == PHONE_REFUSED && st.history == PHONE_REFUSED; }));
    }
    {
        Rig r;
        r.up();
        r.doing("org.bluez.obex", "{\"refuse\": {\"at\": \"transfer\"}}");
        r.phone_connected();
        CHECK(r.until([](const PhoneState& st) { return st.contacts == PHONE_FAILED && st.history == PHONE_FAILED; }));
        CHECK(files_in(r.vcards).empty());
    }
}

// Forget: the bond, and what memory held of the phone.
// CON-T01: forget (tests/GATE.md)
static void forget_drops_memory() {
    Rig r;
    r.up();
    const uint32_t s = r.phone_connected();
    CHECK(r.until([](const PhoneState& st) { return st.contacts == PHONE_READY; }));
    const auto st = r.now();
    CHECK(st.devices_count == 1);
    PhoneForgetAsk f{};
    put(f.device, st.devices[0].device);
    CHECK(std::string(st.devices[0].device).find(':') == std::string::npos);   // an opaque id, never the address
    CHECK(r.ask<PhoneAnswer>(f).reason == PLUGIN_OK);
    CHECK(r.called("RemoveDevice") == 1);
    CHECK(r.until([](const PhoneState& st) { return st.contacts == PHONE_FUNCTION_UNSET && st.history == PHONE_FUNCTION_UNSET; }));
    PhoneContactsAsk q{};
    q.session = s;
    q.count = 10;
    CHECK(r.ask<PhoneContacts>(q).total == 0);
}

// Pairing opens only while parked; the phone's six digits are shown; Yes pairs; the paired phone is Trusted.
// CON-T01: pair (tests/GATE.md)
static void pairing_only_parked() {
    Rig r;
    r.up();
    CHECK(r.until([](const PhoneState& st) { return st.adapter; }));
    PhonePairingOpen o{};
    o.seconds = 60;
    CHECK(r.ask<PhoneAnswer>(o).reason == PLUGIN_REFUSED);
    CHECK(r.called("Set", "Discoverable\", true") == 0);
    PhoneCar car{};
    car.parked = true;
    CHECK(r.ask<PhoneAnswer>(car).reason == PLUGIN_OK);
    CHECK(r.ask<PhoneAnswer>(o).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { return st.pairing == PHONE_PAIRING_OPEN && r.called("Set", "Discoverable\", true") == 1; }));
    r.doing("org.bluez", "{\"pair_from_phone\": {\"passkey\": 123456}}");
    CHECK(r.until([](const PhoneState& st) { return st.pairing == PHONE_PAIRING_CONFIRM && std::string(st.code) == "123456"; }));
    // The phone that asks is listed while it asks: PairingConfirm names it. Yes for another phone changes nothing.
    PhoneState st = r.now();
    CHECK(st.devices_count == 1 && !st.devices[0].connected);
    PhonePairingConfirm c{};
    put(c.device, "p00000000000");
    c.yes = true;
    CHECK(r.ask<PhoneAnswer>(c).reason == PLUGIN_REFUSED);
    CHECK(r.doing("org.bluez", "{\"pairing\": {}}").find("\"asked\"") != std::string::npos);
    put(c.device, st.devices[0].device);
    CHECK(r.ask<PhoneAnswer>(c).reason == PLUGIN_OK);
    CHECK(r.until([](const PhoneState& st) { return st.pairing == PHONE_PAIRING_DONE && st.devices_count == 1; }));
    CHECK(r.until([&](const PhoneState&) { return r.called("Set", "Trusted") == 1; }));   // it reconnects without asking
    CHECK(r.called("Set", "Discoverable\", false") == 1);                                  // invisible again
}

// Godwit: a pairing cancelled. The phone gives up: FAILED; a Yes after that changes nothing.
// CON-T01: cancel (tests/GATE.md)
static void pairing_cancelled() {
    Rig r;
    r.up();
    CHECK(r.until([](const PhoneState& st) { return st.adapter; }));
    PhoneCar car{};
    car.parked = true;
    CHECK(r.ask<PhoneAnswer>(car).reason == PLUGIN_OK);
    PhonePairingOpen o{};
    o.seconds = 60;
    CHECK(r.ask<PhoneAnswer>(o).reason == PLUGIN_OK);
    r.doing("org.bluez", "{\"pair_from_phone\": {}}");
    CHECK(r.until([](const PhoneState& st) { return st.pairing == PHONE_PAIRING_CONFIRM && st.devices_count == 1; }));
    const std::string asking = r.now().devices[0].device;
    r.doing("org.bluez", "{\"cancel_pairing\": {}}");
    CHECK(r.until([](const PhoneState& st) { return st.pairing == PHONE_PAIRING_FAILED; }));
    PhonePairingConfirm c{};
    put(c.device, asking);
    c.yes = true;
    CHECK(r.ask<PhoneAnswer>(c).reason == PLUGIN_REFUSED);
    sleep_ms(300);
    CHECK(r.doing("org.bluez", "{\"pairing\": {}}").find("cancelled") != std::string::npos);
    CHECK(r.now().devices_count == 0);
}

// Parked is State Management's word (ivx-hmi vehicle/state, the one judge): with Theia's State Management, told the car's
// state as the vehicle observer tells it, pairing opens only when it says parked and closes when it says driving; the
// stand-in's Car is refused while it answers, and taken again once it is gone, with parked forgotten (the safe side).
struct SmTest { static constexpr const char* kNodeName = "phone_test"; };
static void parked_from_state_management() {
    const char* sm_bin = std::getenv("PHONE_SM");
    CHECK(sm_bin);
    Rig r;
    r.up();
    CHECK(r.until([](const PhoneState& st) { return st.adapter; }));
    PhoneCar car{};
    car.parked = true;
    PhonePairingOpen o{};
    o.seconds = 60;
    struct Kill { pid_t pid = 0; ~Kill() { if (pid > 0) { kill(pid, SIGKILL); waitpid(pid, nullptr, 0); } } } sm;
    sm.pid = spawn({sm_bin}, {});
    // Once it answers, the stand-in's word is refused
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < end && r.ask<PhoneAnswer>(car).reason == PLUGIN_OK) sleep_ms(200);
    CHECK(r.ask<PhoneAnswer>(car).reason == PLUGIN_REFUSED && !r.now().parked);
    SmTest test;
    const rt::TipcAddr gate{0x8001001Du, 0u};
    rt::cast(test, system_services_sm_SystemBoot{}, gate);
    rt::cast(test, system_services_sm_StartupComplete{}, gate);
    // The observer's part: the car's state twice a second, as vehicle/standin.cc tells it
    std::atomic<int> observed{system_services_sm_VehicleState_VehicleState_VEHICLE_DRIVING};
    std::atomic<bool> stop{false};
    std::thread observer([&] {
        while (!stop) {
            system_services_sm_VehicleObserved m{};
            m.state = system_services_sm_VehicleState(observed.load());
            rt::cast(test, m, gate);
            sleep_ms(500);
        }
    });
    struct Join { std::atomic<bool>& stop; std::thread& t; ~Join() { stop = true; t.join(); } } join{stop, observer};
    sleep_ms(2000);
    CHECK(!r.now().parked && r.ask<PhoneAnswer>(o).reason == PLUGIN_REFUSED);
    observed = system_services_sm_VehicleState_VehicleState_VEHICLE_PARKED;
    CHECK(r.until([](const PhoneState& st) { return st.parked; }, 5000));
    CHECK(r.ask<PhoneAnswer>(o).reason == PLUGIN_OK);
    CHECK(r.until([](const PhoneState& st) { return st.pairing == PHONE_PAIRING_OPEN; }));
    observed = system_services_sm_VehicleState_VehicleState_VEHICLE_DRIVING;
    CHECK(r.until([](const PhoneState& st) { return !st.parked && st.pairing == PHONE_PAIRING_CLOSED; }, 5000));
    observed = system_services_sm_VehicleState_VehicleState_VEHICLE_PARKED;
    CHECK(r.until([](const PhoneState& st) { return st.parked; }, 5000));
    // It is gone: not parked, and the stand-in's word is taken again
    kill(sm.pid, SIGKILL);
    waitpid(sm.pid, nullptr, 0);
    sm.pid = 0;
    CHECK(r.until([](const PhoneState& st) { return !st.parked; }, 5000));
    CHECK(r.ask<PhoneAnswer>(car).reason == PLUGIN_OK && r.now().parked);
}

// Android Auto's plugin, as its engine (patch 0006) listens for the phone plugin's hand-over: one SOCK_SEQPACKET message.
struct AndroidAuto {
    std::string path;
    int s = -1;
    explicit AndroidAuto(const std::string& at) : path(at) {
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        std::memcpy(a.sun_path, path.c_str(), path.size());
        s = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        ::unlink(path.c_str());
        CHECK(s >= 0 && ::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && ::listen(s, 2) == 0);
    }
    ~AndroidAuto() { gone(); }
    void gone() {
        if (s < 0) return;
        ::close(s);
        ::unlink(path.c_str());
        s = -1;
    }
    // What was handed over within ms: the phone's object path, and the socket (-1: nothing)
    std::pair<std::string, int> taken(int ms) {
        pollfd p{s, POLLIN, 0};
        if (::poll(&p, 1, ms) <= 0) return {"", -1};
        const int c = ::accept4(s, nullptr, nullptr, SOCK_CLOEXEC);
        if (c < 0) return {"", -1};
        char text[256] = {};
        alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] = {};
        iovec iov{text, sizeof text - 1};
        msghdr msg{};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = control;
        msg.msg_controllen = sizeof control;
        int fd = -1;
        pollfd q{c, POLLIN, 0};
        if (::poll(&q, 1, 1000) > 0 && ::recvmsg(c, &msg, MSG_CMSG_CLOEXEC) > 0)
            for (cmsghdr* h = CMSG_FIRSTHDR(&msg); h; h = CMSG_NXTHDR(&msg, h))
                if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS) std::memcpy(&fd, CMSG_DATA(h), sizeof(int));
        ::close(c);
        return {text, fd};
    }
};

// Step 4: Android Auto's RFCOMM profile, registered with BlueZ only while a paired phone is selected and the Android Auto
// plugin listens; its connection handed over on the plugin's socket, and only the selected phone's; unregistered when
// either goes.
static void android_auto_profile() {
    const std::string uuid = "4de17a00-52cb-11e6-bdf4-0800200c9a66";
    Rig r;
    r.up();
    r.phone_connected();
    sleep_ms(1500);
    CHECK(r.called("RegisterProfile") == 0);                         // no Android Auto plugin: no profile
    auto aa = std::make_unique<AndroidAuto>(r.aa);
    CHECK(r.until([&](const PhoneState&) { return r.called("RegisterProfile", uuid) == 1; }, 4000));
    CHECK(r.called("RegisterProfile", "\"RequireAuthentication\": true") == 1);
    // Another paired phone, not the selected one: refused, nothing handed over
    r.doing("org.bluez", "{\"phone\": {\"address\": \"00:00:5E:00:53:02\", \"alias\": \"Other phone\", \"paired\": true}}");
    r.doing("org.bluez", "{\"profile_connection\": {\"uuid\": \"" + uuid + "\", \"address\": \"00:00:5E:00:53:02\"}}");
    CHECK(r.until([&](const PhoneState&) { return r.called("NewConnection:answer", "refused") == 1; }));
    CHECK(aa->taken(500).second < 0);
    // The selected phone: handed over, its path and a socket that reaches the phone
    r.doing("org.bluez", "{\"profile_connection\": {\"uuid\": \"" + uuid + "\"}}");
    const auto [path, fd] = aa->taken(3000);
    CHECK(fd >= 0 && path == "/org/bluez/hci0/dev_00_00_5E_00_53_01");
    CHECK(::write(fd, "hello", 5) == 5);
    ::close(fd);
    CHECK(r.until([&](const PhoneState&) { return r.doing("org.bluez", "{\"profile_says\": {}}").find("hello") != std::string::npos; }));
    CHECK(r.until([&](const PhoneState&) { return r.called("NewConnection:answer", "taken") == 1; }));
    // The Android Auto plugin goes: unregistered; it comes back: registered again
    aa->gone();
    CHECK(r.until([&](const PhoneState&) { return r.called("UnregisterProfile") == 1; }, 4000));
    aa = std::make_unique<AndroidAuto>(r.aa);
    CHECK(r.until([&](const PhoneState&) { return r.called("RegisterProfile", uuid) == 2; }, 4000));
    // No paired phone selected any more: unregistered
    const auto st = r.now();
    std::string selected;
    for (size_t i = 0; i < st.devices_count; ++i) if (std::string(st.devices[i].label) == "Test phone") selected = st.devices[i].device;
    PhoneForgetAsk f{};
    put(f.device, selected);
    CHECK(r.ask<PhoneAnswer>(f).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState&) { return r.called("UnregisterProfile") == 2; }, 4000));
}

// Leaving parked closes pairing: the adapter is made invisible again.
static void pairing_closes_when_driving() {
    Rig r;
    r.up();
    CHECK(r.until([](const PhoneState& st) { return st.adapter; }));
    PhoneCar car{};
    car.parked = true;
    CHECK(r.ask<PhoneAnswer>(car).reason == PLUGIN_OK);
    PhonePairingOpen o{};
    o.seconds = 60;
    CHECK(r.ask<PhoneAnswer>(o).reason == PLUGIN_OK);
    CHECK(r.until([](const PhoneState& st) { return st.pairing == PHONE_PAIRING_OPEN; }));
    car.parked = false;
    CHECK(r.ask<PhoneAnswer>(car).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { return st.pairing == PHONE_PAIRING_CLOSED && r.called("Set", "Discoverable\", false") == 1; }));
}

// The call's sound is the audio service's (revisor's ruling (a)): SoundTo never connects a card here.
static void sound_never_connects_a_card() {
    Rig r;
    r.up();
    const uint32_t s = r.phone_connected();
    r.doing("org.ofono", "{\"ring\": {}}");
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_INCOMING); }));
    CHECK(r.ask<PhoneAnswer>(on<PhoneAnswerAsk>(s, r.call(r.now(), PHONE_INCOMING)->call)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_ACTIVE); }));
    PhoneSoundTo t{};
    t.session = s;
    t.sound = PHONE_SOUND_CAR;
    r.ask<PhoneAnswer>(t);
    t.sound = PHONE_SOUND_HANDSET;
    r.ask<PhoneAnswer>(t);
    sleep_ms(300);
    CHECK(r.called("Connect", "HandsfreeAudioCard") == 0);
}

// Step 6: a call takes the Call role at the audio service, and gives it back when it has ended. A ring alone does not:
// the phone's sound is heard (its turn granted) only once the call is answered, and not after it.
// CON-T07: a ring alone takes no route (tests/GATE.md)
static void call_takes_the_call_role() {
    Rig r;
    Audio a(r.dir);
    r.up();
    const uint32_t s = r.phone_connected();
    a.tell("play wireplumber@bluetooth.service");
    CHECK(a.heard("0.0000"));
    r.doing("org.ofono", "{\"ring\": {}}");
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_INCOMING); }));
    sleep_ms(1500);
    CHECK(a.heard("0.0000", 200));   // ringing: not taken
    const uint32_t id = r.call(r.now(), PHONE_INCOMING)->call;
    CHECK(r.ask<PhoneAnswer>(on<PhoneAnswerAsk>(s, id)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_ACTIVE); }));
    CHECK(a.heard("1.0000"));
    CHECK(r.ask<PhoneAnswer>(on<PhoneHangUpAsk>(s, id)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { return !r.call(st, PHONE_ACTIVE); }));
    CHECK(a.heard("0.0000"));
}

// Step 6: dialling takes the Call role already (the phone's tones, the far side's ring), before anyone answers
static void dialling_takes_the_call_role() {
    Rig r;
    Audio a(r.dir);
    r.up();
    const uint32_t s = r.phone_connected();
    a.tell("play wireplumber@bluetooth.service");
    PhoneDial d{};
    d.session = s;
    put(d.number, "+1-555-0110");
    CHECK(r.ask<PhoneAnswer>(d).reason == PLUGIN_OK);
    CHECK(a.heard("1.0000"));
    r.doing("org.ofono", "{\"far_alerting\": {}}");
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_ALERTING); }));
    CHECK(a.heard("1.0000"));
    r.doing("org.ofono", "{\"far_hangup\": {}}");
    CHECK(r.until([&](const PhoneState& st) { const auto* c = r.call(st, PHONE_ENDED); return c && c->ended == PHONE_ENDED_REMOTE; }));
    CHECK(a.heard("0.0000"));
}

// Step 6: SoundTo is the audio service's Route, which sets the phone's card; the presenter connects no card itself.
// Without a phone's card the call is heard nowhere here (NONE); without a call nothing is routed.
static void sound_to_by_the_audio_service() {
    Rig r;
    Audio a(r.dir);
    r.up();
    const uint32_t s = r.phone_connected();
    PhoneSoundTo t{};
    t.session = s;
    t.sound = PHONE_SOUND_CAR;
    CHECK(r.ask<PhoneAnswer>(t).reason == PLUGIN_REFUSED);   // no call
    const uint32_t id = answered_call(r, s);
    a.tell("play wireplumber@bluetooth.service");
    CHECK(a.heard("1.0000"));
    const auto none = r.ask<PhoneAnswer>(t);   // the fixture starts without a phone's card
    CHECK(none.reason == PLUGIN_REFUSED && r.call(none.state, PHONE_ACTIVE)->sound == PHONE_SOUND_NONE);
    a.tell("card there");
    const size_t from = a.seen.size();
    const auto car = r.ask<PhoneAnswer>(t);
    CHECK(car.reason == PLUGIN_OK && r.call(car.state, PHONE_ACTIVE)->sound == PHONE_SOUND_CAR);
    CHECK(a.wait_for("route car\n", from, 3000));
    t.sound = PHONE_SOUND_HANDSET;
    const auto handset = r.ask<PhoneAnswer>(t);
    CHECK(handset.reason == PLUGIN_OK && r.call(handset.state, PHONE_ACTIVE)->sound == PHONE_SOUND_HANDSET);
    CHECK(a.wait_for("route handset\n", from, 3000));
    t.sound = PHONE_SOUND_NONE;
    CHECK(r.ask<PhoneAnswer>(t).reason == PLUGIN_INVALID);
    CHECK(r.called("Connect", "HandsfreeAudioCard") == 0);
    CHECK(r.ask<PhoneAnswer>(on<PhoneHangUpAsk>(s, id)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { return !r.call(st, PHONE_ACTIVE); }));
    const size_t after = a.seen.size();
    t.sound = PHONE_SOUND_CAR;
    CHECK(r.ask<PhoneAnswer>(t).reason == PLUGIN_REFUSED);
    CHECK(!a.wait_for("route ", after, 300));
}

// The call's microphone as the audio service last set it, in what the fixture printed from `from` on: "on" (muted), "off"
// (heard), or "" when it said nothing
static std::string last_callmute(const Audio& a, size_t from) {
    const size_t at = a.seen.rfind("callmute ");
    if (at == std::string::npos || at < from) return "";
    return a.seen.substr(at + 9, a.seen.find('\n', at) - at - 9);
}

// Step 6: Mute is the audio service's, on the car's side (oFono's hands-free driver has none: the stand-in answers
// CallVolume.Muted with NotImplemented, as it does); `muted` is the service's word. A call's microphone is born muted
// there: heard only while the Call turn is granted and not muted. No call: refused, nothing asked.
static void mute_on_the_car_side() {
    Rig r;
    Audio a(r.dir);
    r.up();
    const uint32_t s = r.phone_connected();
    CHECK(a.wait_for("callmute on\n", 0, 3000));   // born muted
    PhoneMute m{};
    m.on = true;
    CHECK(r.ask<PhoneAnswer>(m).reason == PLUGIN_REFUSED);
    const uint32_t id = answered_call(r, s);
    a.tell("play wireplumber@bluetooth.service");
    CHECK(a.heard("1.0000"));
    CHECK(a.wait_for("callmute off\n", 0, 3000));  // the turn granted: the call's microphone is heard
    CHECK(!r.now().muted);
    size_t from = a.seen.size();
    const auto muted = r.ask<PhoneAnswer>(m);
    CHECK(muted.reason == PLUGIN_OK && muted.state.muted);
    CHECK(a.wait_for("callmute on\n", from, 3000));
    CHECK(r.now().muted);
    m.on = false;
    from = a.seen.size();
    const auto off = r.ask<PhoneAnswer>(m);
    CHECK(off.reason == PLUGIN_OK && !off.state.muted);
    CHECK(a.wait_for("callmute off\n", from, 3000));
    m.on = true;
    CHECK(r.ask<PhoneAnswer>(m).reason == PLUGIN_OK && r.now().muted);
    CHECK(r.called("SetProperty", "Muted") == 0);   // never asked of oFono
    // A muted call ends: its mute is over with the turn, no longer shown, and the microphone is not heard on the way
    from = a.seen.size();
    CHECK(r.ask<PhoneAnswer>(on<PhoneHangUpAsk>(s, id)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { return !st.muted && !r.call(st, PHONE_ACTIVE); }));
    sleep_ms(500);
    CHECK(a.seen.find("callmute off", from) == std::string::npos);
    m.on = true;
    CHECK(r.ask<PhoneAnswer>(m).reason == PLUGIN_REFUSED);
    // The next call begins unmuted; ended unmuted, the service mutes its microphone again
    const uint32_t next = answered_call(r, s);
    CHECK(a.wait_for("callmute off\n", from, 3000) && !r.now().muted);
    from = a.seen.size();
    CHECK(r.ask<PhoneAnswer>(on<PhoneHangUpAsk>(s, next)).reason == PLUGIN_OK);
    CHECK(a.wait_for("callmute on\n", from, 3000));
}

// Step 6: the audio service restarted during a muted call: it keeps the mute until the holder speaks, and the presenter
// says the driver's mute again as soon as the turn is taken again; the microphone is never heard on the way
static void mute_said_again_after_a_restart() {
    Rig r;
    Audio a(r.dir);
    r.up();
    answered_call(r, r.phone_connected());
    a.tell("play wireplumber@bluetooth.service");
    CHECK(a.heard("1.0000"));
    PhoneMute m{};
    m.on = true;
    CHECK(r.ask<PhoneAnswer>(m).reason == PLUGIN_OK);
    CHECK(a.wait_for("callmute on\n", 0, 3000));
    a.end();
    a.start();                    // a new service: the mute kept from its state
    a.tell("play wireplumber@bluetooth.service");
    CHECK(a.heard("1.0000", 8000));                          // the turn taken again
    CHECK(r.until([](const PhoneState& st) { return st.muted; }, 3000));
    sleep_ms(1500);
    CHECK(a.seen.find("callmute off") == std::string::npos);   // never heard since the restart
    CHECK(last_callmute(a, 0) == "on");
    // Unmuted, then restarted: heard again once the turn is taken again
    m.on = false;
    CHECK(r.ask<PhoneAnswer>(m).reason == PLUGIN_OK);
    CHECK(a.wait_for("callmute off\n", 0, 3000));
    a.end();
    a.start();
    a.tell("play wireplumber@bluetooth.service");
    CHECK(a.heard("1.0000", 8000));
    CHECK(a.wait_for("callmute off\n", 0, 5000));
    CHECK(!r.now().muted);
}

// Step 6: the audio service restarted during a call: it knows no lease of ours, and the call takes its turn again
static void audio_service_restarted() {
    Rig r;
    Audio a(r.dir);
    r.up();
    answered_call(r, r.phone_connected());
    a.tell("play wireplumber@bluetooth.service");
    CHECK(a.heard("1.0000"));
    a.end();
    sleep_ms(500);
    a.start();
    a.tell("play wireplumber@bluetooth.service");
    CHECK(a.heard("1.0000", 8000));
}

// An older link's session is refused: CON-02, a new link is a new session.
// CON-T01: old sessions are ignored (tests/GATE.md)
static void old_session_refused() {
    Rig r;
    r.up();
    const uint32_t s = r.phone_connected();
    r.doing("org.ofono", "{\"modem_gone\": {}}");
    CHECK(r.until([](const PhoneState& st) { return st.calls == PHONE_FUNCTION_UNSET; }));
    r.doing("org.ofono", "{\"modem\": {}}");
    CHECK(r.until([&](const PhoneState& st) { return st.calls == PHONE_READY && st.session == s + 1; }));
    PhoneDial d{};
    d.session = s;
    put(d.number, "+1-555-0114");
    CHECK(r.ask<PhoneAnswer>(d).reason == PLUGIN_REFUSED);
    CHECK(r.called("Dial") == 0);
}

// ---- Nina's operations: each request as her port makes it (nina/tools.yaml) -------------------------------------------------
static PhoneCallTo to(const char* name, const char* label = "", const char* number = "", bool chosen = false) {
    PhoneCallTo m{};
    put(m.name, name);
    put(m.label, label);
    put(m.number, number);
    m.chosen = chosen;
    return m;
}
static std::string card(const std::string& name, const std::string& type, const std::string& number, const std::string& more = "") {
    return "BEGIN:VCARD\\nVERSION:3.0\\nFN:" + name + "\\nTEL;TYPE=" + type + ":" + number + "\\n" + more + "END:VCARD\\n";
}
static void book(Rig& r, const std::string& name, const std::string& cards) {
    r.doing("org.bluez.obex", "{\"book\": {\"book\": \"" + name + "\", \"vcards\": \"" + cards + "\"}}");
}
static void read_through(Rig& r) {
    CHECK(r.until([](const PhoneState& st) { return st.contacts == PHONE_READY && st.history == PHONE_READY; }));
}
static bool line_is(Rig& r, PhoneLine line, PhoneDialled dialled, int ms = 5000) {
    PhoneLineState s{};
    for (int i = 0; i <= ms / 50; ++i) {
        s = r.ask<PhoneLineState>(PhoneLineNow{});
        if (s.line == line && s.dialled == dialled) return true;
        sleep_ms(50);
    }
    std::fprintf(stderr, "line %d, dialled %d\n", int(s.line), int(s.dialled));
    return false;
}

// phone_now: a phone or none, a ring, a call, signal and battery. The message has no field for a name or a number.
static void nina_now() {
    Rig r;
    r.up();
    auto s = r.ask<PhoneLineState>(PhoneLineNow{});
    CHECK(s.has_stamp && s.line == PHONE_LINE_NO_PHONE && s.dialled == PHONE_DIALLED_NONE && s.signal == -1 && s.battery == -1);
    r.phone_connected();
    read_through(r);
    r.doing("org.ofono", "{\"network\": {\"strength\": 80, \"battery\": 3}}");
    CHECK(r.until([](const PhoneState& st) { return st.battery == 3; }));
    s = r.ask<PhoneLineState>(PhoneLineNow{});
    CHECK(s.line == PHONE_LINE_FREE && s.signal == 4 && s.battery == 3 && s.contacts == PHONE_READY);
    r.doing("org.ofono", "{\"ring\": {\"number\": \"+1-555-0101\"}}");
    CHECK(line_is(r, PHONE_LINE_RINGS, PHONE_DIALLED_NONE));
}

// phone_find: at most five matches, their labels, a number only when asked for; never the book.
static void nina_find() {
    Rig r;
    r.up();
    std::string cards = card("Owner Own", "CELL", "+1-555-0100");
    for (int i = 1; i <= 7; ++i) cards += card("Kim Sample " + std::to_string(i), "CELL", "+1-555-014" + std::to_string(i));
    book(r, "pb", cards + card("Ada Example", "CELL", "+1-555-0101", "TEL;TYPE=HOME:+1-555-0102\\n"));
    r.phone_connected();
    read_through(r);
    PhoneFind f{};
    put(f.name, "  ADA ");
    auto a = r.ask<PhoneFound>(f);
    CHECK(a.reason == PLUGIN_OK && a.total == 1 && a.matches_count == 1 && a.matches[0].numbers_count == 2);
    CHECK(std::string(a.matches[0].name) == "Ada Example" && std::string(a.matches[0].numbers[1].label) == "home");
    CHECK(!a.matches[0].numbers[0].number[0] && !a.matches[0].numbers[1].number[0]);   // not asked for: not given
    f.with_numbers = true;
    CHECK(std::string(r.ask<PhoneFound>(f).matches[0].numbers[0].number) == "+1-555-0101");
    put(f.name, "kim");
    a = r.ask<PhoneFound>(f);
    CHECK(a.total == 7 && a.matches_count == 5);
    put(f.name, "Zoe");
    a = r.ask<PhoneFound>(f);
    CHECK(a.reason == PLUGIN_NO_SUCH && a.why == PHONE_WHY_NO_SUCH_NAME && a.matches_count == 0);
    put(f.name, " ");
    a = r.ask<PhoneFound>(f);
    CHECK(a.reason == PLUGIN_INVALID && a.total == 0 && a.matches_count == 0);
    CHECK(r.called("Dial") == 0);
}

// phone_call, one whole match: dialled once, whom in the answer; what became of it in her state; none beside a call.
static void nina_calls_one_match() {
    Rig r;
    r.up();
    r.phone_connected();
    read_through(r);
    auto a = r.ask<PhoneCalled>(to("ben sample"));
    CHECK(a.reason == PLUGIN_OK && std::string(a.name) == "Ben Sample" && std::string(a.label) == "mobile" && a.matches_count == 0);
    CHECK(line_is(r, PHONE_LINE_DIALS, PHONE_DIALLED_ASKED));
    CHECK(r.called("Dial") == 1 && r.called("Dial", "+1-555-0111") == 1);
    a = r.ask<PhoneCalled>(to("ben sample"));     // the same wish twice is one call
    CHECK(a.reason == PLUGIN_REFUSED && a.why == PHONE_WHY_CALL_STANDS);
    r.doing("org.ofono", "{\"far_alerting\": {}}");
    CHECK(line_is(r, PHONE_LINE_DIALS, PHONE_DIALLED_RINGS));
    r.doing("org.ofono", "{\"far_answer\": {}}");
    CHECK(line_is(r, PHONE_LINE_CALL, PHONE_DIALLED_ANSWERED));
    CHECK(r.ask<PhoneCalled>(to("", "", "+1-555-0110")).why == PHONE_WHY_CALL_STANDS);
    CHECK(r.ask<PhoneCalled>(PhoneRedial{}).why == PHONE_WHY_CALL_STANDS);
    r.doing("org.ofono", "{\"far_hangup\": {}}");
    CHECK(line_is(r, PHONE_LINE_FREE, PHONE_DIALLED_OVER));
    r.doing("org.ofono", "{\"ring\": {\"number\": \"+1-555-0101\"}}");
    CHECK(line_is(r, PHONE_LINE_RINGS, PHONE_DIALLED_OVER));
    CHECK(r.ask<PhoneCalled>(to("ben sample")).why == PHONE_WHY_CALL_STANDS);   // nor beside a ring
    CHECK(r.called("Dial") == 1);
}

// A doubtful match is never dialled: an unknown name, several, a part of a name, several numbers.
static void nina_never_dials_a_doubt() {
    Rig r;
    r.up();
    r.phone_connected();
    read_through(r);
    auto a = r.ask<PhoneCalled>(to("Zoe"));
    CHECK(a.reason == PLUGIN_NO_SUCH && a.why == PHONE_WHY_NO_SUCH_NAME && a.matches_count == 0);
    a = r.ask<PhoneCalled>(to("Ada"));
    CHECK(a.reason == PLUGIN_REFUSED && a.why == PHONE_WHY_SEVERAL && a.total == 2 && a.matches_count == 2);
    CHECK(!a.matches[0].numbers[0].number[0]);
    CHECK(r.ask<PhoneCalled>(to("Ada", "", "", true)).why == PHONE_WHY_SEVERAL);   // `chosen` is no name
    a = r.ask<PhoneCalled>(to("Ben"));
    CHECK(a.reason == PLUGIN_REFUSED && a.why == PHONE_WHY_WEAK && a.matches_count == 1);
    a = r.ask<PhoneCalled>(to("Ada Example"));
    CHECK(a.reason == PLUGIN_REFUSED && a.why == PHONE_WHY_WHICH_NUMBER && a.matches_count == 1 && a.matches[0].numbers_count == 2);
    CHECK(r.ask<PhoneCalled>(to("Ada Example", "work")).why == PHONE_WHY_WHICH_NUMBER);
    CHECK(r.ask<PhoneCalled>(to("Ada Example", "", "+1-555-0199")).why == PHONE_WHY_WHICH_NUMBER);   // a number not hers
    CHECK(r.ask<PhoneCalled>(to("")).why == PHONE_WHY_NOT_SAID);
    CHECK(r.ask<PhoneCalled>(to("", "", "*21*+1-555-0110#")).why == PHONE_WHY_NOT_A_NUMBER);
    sleep_ms(300);
    CHECK(r.called("Dial") == 0);
    CHECK(line_is(r, PHONE_LINE_FREE, PHONE_DIALLED_NONE));
    a = r.ask<PhoneCalled>(to("Ada Example", "home"));
    CHECK(a.reason == PLUGIN_OK && std::string(a.label) == "home" && r.called("Dial", "+1-555-0102") == 1 && r.called("Dial") == 1);
}

// Two contacts of one name, and one whose whole name is a part of another's: asked, and dialled only when it is one.
static void nina_two_of_one_name() {
    Rig r;
    r.up();
    book(r, "pb", card("Owner Own", "CELL", "+1-555-0100") + card("Cy Same", "CELL", "+1-555-0141") + card("Cy Same", "CELL", "+1-555-0142") +
                  card("Dee", "CELL", "+1-555-0143") + card("Dee Sample", "CELL", "+1-555-0144"));
    r.phone_connected();
    read_through(r);
    CHECK(r.ask<PhoneCalled>(to("Cy Same")).why == PHONE_WHY_SEVERAL);
    auto a = r.ask<PhoneCalled>(to("Cy Same", "mobile", "", true));
    CHECK(a.reason == PLUGIN_REFUSED && a.why == PHONE_WHY_SEVERAL && a.matches_count == 2);   // still two
    CHECK(r.ask<PhoneCalled>(to("Dee")).why == PHONE_WHY_SEVERAL);
    sleep_ms(300);
    CHECK(r.called("Dial") == 0);
    a = r.ask<PhoneCalled>(to("Dee", "", "", true));     // asked, and the person meant this one
    CHECK(a.reason == PLUGIN_OK && std::string(a.name) == "Dee" && r.called("Dial", "+1-555-0143") == 1);
    r.doing("org.ofono", "{\"far_hangup\": {}}");
    CHECK(line_is(r, PHONE_LINE_FREE, PHONE_DIALLED_ENDED_THERE));
    CHECK(r.ask<PhoneCalled>(to("Cy Same")).why == PHONE_WHY_SEVERAL);
    CHECK(r.ask<PhoneCalled>(to("Cy Same", "", "", true)).why == PHONE_WHY_SEVERAL);   // asked for the number itself
    CHECK(r.ask<PhoneCalled>(to("Cy Same", "", "+1 555 0142", true)).reason == PLUGIN_OK);
    CHECK(r.called("Dial", "+1-555-0142") == 1 && r.called("Dial") == 2);
}

static void hung_up(Rig& r) {
    r.doing("org.ofono", "{\"far_hangup\": {}}");
    CHECK(line_is(r, PHONE_LINE_FREE, PHONE_DIALLED_ENDED_THERE));
}

// `chosen` is believed only of a name that a SEVERAL answer gave her to ask about: once, and not of phone_find's.
static void nina_chosen_only_of_the_offered() {
    Rig r;
    r.up();
    std::string cards = card("Owner Own", "CELL", "+1-555-0100") + card("Ann", "CELL", "+1-555-0141") + card("Ann Example", "CELL", "+1-555-0142");
    for (int i = 1; i <= 5; ++i) cards += card("Kim Sample " + std::to_string(i), "CELL", "+1-555-015" + std::to_string(i));
    book(r, "pb", cards + card("Kim Zed", "CELL", "+1-555-0156") + card("Kim Zed Example", "CELL", "+1-555-0157") +
                  card("Zed", "CELL", "+1-555-0158") + card("Al Zed", "CELL", "+1-555-0161") + card("Bo Zed", "CELL", "+1-555-0162") +
                  card("Cy Zed", "CELL", "+1-555-0163"));
    r.phone_connected();
    read_through(r);
    PhoneFind f{};
    put(f.name, "Ann");
    CHECK(r.ask<PhoneFound>(f).total == 2);              // looked up: nobody was asked which one
    auto a = r.ask<PhoneCalled>(to("Ann", "", "", true));   // her first call
    CHECK(a.reason == PLUGIN_REFUSED && a.why == PHONE_WHY_SEVERAL && a.total == 2 && a.matches_count == 2);
    a = r.ask<PhoneCalled>(to("Kim"));
    CHECK(a.why == PHONE_WHY_SEVERAL && a.total == 7 && a.matches_count == 5);
    CHECK(r.ask<PhoneCalled>(to("Ann", "", "", true)).why == PHONE_WHY_SEVERAL);       // of an earlier question
    CHECK(r.ask<PhoneCalled>(to("Kim")).why == PHONE_WHY_SEVERAL);
    CHECK(r.ask<PhoneCalled>(to("Kim Zed", "", "", true)).why == PHONE_WHY_SEVERAL);   // the sixth: in `total`, not shown
    a = r.ask<PhoneCalled>(to("Zed"));                   // six; the one of that whole name is shown, though the last by name
    CHECK(a.why == PHONE_WHY_SEVERAL && a.total == 6 && a.matches_count == 5 && std::string(a.matches[0].name) == "Zed");
    CHECK(r.ask<PhoneCalled>(to("Ann")).why == PHONE_WHY_SEVERAL);
    sleep_ms(300);
    CHECK(r.called("Dial") == 0);
    a = r.ask<PhoneCalled>(to("Ann", "", "", true));     // offered, and chosen
    CHECK(a.reason == PLUGIN_OK && std::string(a.name) == "Ann" && r.called("Dial", "+1-555-0141") == 1);
    hung_up(r);
    CHECK(r.ask<PhoneCalled>(to("Ann", "", "", true)).why == PHONE_WHY_SEVERAL);       // that question had its call
    CHECK(r.called("Dial") == 1);
}

// The names offered are of this link and these contacts; a reading that finds the same changes nothing.
static void nina_offer_ends_with_the_book() {
    Rig r;
    std::ofstream(r.config) << "{\"package\": \"system.phone\", \"nodes\": {\"phone_plugin\": {\"bus\": \"" << r.address
                            << "\", \"contacts_again_s\": 1}}}\n";
    r.up();
    const std::string cards = card("Owner Own", "CELL", "+1-555-0100") + card("Ann", "CELL", "+1-555-0141") + card("Ann Example", "CELL", "+1-555-0142");
    book(r, "pb", cards);
    r.phone_connected();
    read_through(r);
    const auto read_again = [&] {   // two readings begun from now on: the first of them is over
        const int before = r.called("CreateSession");
        for (int i = 0; i < 200 && r.called("CreateSession") < before + 2; ++i) sleep_ms(50);
        CHECK(r.called("CreateSession") >= before + 2);
    };
    CHECK(r.ask<PhoneCalled>(to("Ann")).why == PHONE_WHY_SEVERAL);
    read_again();
    CHECK(r.ask<PhoneCalled>(to("Ann", "", "", true)).reason == PLUGIN_OK && r.called("Dial", "+1-555-0141") == 1);
    hung_up(r);
    CHECK(r.ask<PhoneCalled>(to("Ann")).why == PHONE_WHY_SEVERAL);
    book(r, "pb", cards + card("Ann Sample", "CELL", "+1-555-0143"));
    read_again();
    auto a = r.ask<PhoneCalled>(to("Ann", "", "", true));
    CHECK(a.why == PHONE_WHY_SEVERAL && a.total == 3);
    r.doing("org.ofono", "{\"modem_gone\": {}}");
    CHECK(r.until([](const PhoneState& st) { return st.calls == PHONE_FUNCTION_UNSET; }));
    r.doing("org.ofono", "{\"modem\": {}}");
    CHECK(r.until([](const PhoneState& st) { return st.calls == PHONE_READY; }));
    read_through(r);
    CHECK(r.ask<PhoneCalled>(to("Ann", "", "", true)).why == PHONE_WHY_SEVERAL);
    CHECK(r.called("Dial") == 1);
}

// A name said without its marks, in another case, or written as letter and mark: found, and given back as the phone has
// it. Two that differ in marks alone are two: asked, though one is written just as it was said.
static void nina_names_without_marks() {
    Rig r;
    r.up();
    book(r, "pb", card("Owner Own", "CELL", "+1-555-0100") + card("Ștefan Example", "CELL", "+1-555-0141") +
                  card("O\u0308lmez Example", "CELL", "+1-555-0142") + card("Jose Sample", "CELL", "+1-555-0143") +
                  card("Łucja", "CELL", "+1-555-0144") + card("Lucja", "CELL", "+1-555-0145"));
    r.phone_connected();
    read_through(r);
    PhoneFind f{};
    for (const char* said : {"stefan", "ȘTEFAN", "S\u0326tefan"}) {
        put(f.name, said);
        const auto a = r.ask<PhoneFound>(f);
        CHECK(a.total == 1 && std::string(a.matches[0].name) == "Ștefan Example");
    }
    put(f.name, "\u0308");                               // a mark alone is no name, and never the book
    CHECK(r.ask<PhoneFound>(f).why == PHONE_WHY_NOT_SAID && r.ask<PhoneCalled>(to("\u0308")).why == PHONE_WHY_NOT_SAID);
    CHECK(r.ask<PhoneCalled>(to("Lucja")).why == PHONE_WHY_SEVERAL);
    CHECK(r.ask<PhoneCalled>(to("LUCJA\u0301", "", "", true)).why == PHONE_WHY_SEVERAL);   // neither of the two
    sleep_ms(300);
    CHECK(r.called("Dial") == 0);
    auto a = r.ask<PhoneCalled>(to("Łucja", "", "", true));
    CHECK(a.reason == PLUGIN_OK && std::string(a.name) == "Łucja" && r.called("Dial", "+1-555-0144") == 1);
    hung_up(r);
    CHECK(r.ask<PhoneCalled>(to("ölmez example")).reason == PLUGIN_OK && r.called("Dial", "+1-555-0142") == 1);
    hung_up(r);
    a = r.ask<PhoneCalled>(to("José Sample"));            // the marks are said, the phone has none
    CHECK(a.reason == PLUGIN_OK && std::string(a.name) == "Jose Sample" && r.called("Dial", "+1-555-0143") == 1 && r.called("Dial") == 3);
}

// The view's search finds a name as Nina's phone_find does (names::fold): without its marks, in another case, or written
// as letter and mark; the number still by its digits. CONTROL: what is in no name finds nobody.
static void contacts_without_marks() {
    Rig r;
    r.up();
    book(r, "pb", card("Owner Own", "CELL", "+1-555-0100") + card("Ștefan Example", "CELL", "+1-555-0141") +
                  card("E\u0301mile Sample", "CELL", "+1-555-0142") + card("Zoë Example", "CELL", "+1-555-0143"));
    const uint32_t s = r.phone_connected();
    read_through(r);
    PhoneContactsAsk q{};
    q.session = s;
    q.count = 10;
    const auto found = [&](const char* typed) {
        put(q.query, typed);
        const auto page = r.ask<PhoneContacts>(q);
        std::vector<std::string> rows;   // in the book's order, which is the phone's: sorted here
        for (uint32_t i = 0; i < page.rows_count; ++i) rows.push_back(page.rows[i].name);
        std::sort(rows.begin(), rows.end());
        std::string names;
        for (const auto& n : rows) names += (names.empty() ? "" : "|") + n;
        return page.reason == PLUGIN_OK ? names : "refused";
    };
    for (const char* typed : {"stefan", "ȘTEFAN", "S\u0326tefan", "ștef"}) CHECK(found(typed) == "Ștefan Example");
    for (const char* typed : {"emile", "Émile", "EMILE SAMPLE"}) CHECK(found(typed) == "E\u0301mile Sample");
    CHECK(found("zoe") == "Zoë Example" && found("example") == "Zoë Example|Ștefan Example");
    CHECK(found("555-0142") == "E\u0301mile Sample");      // a number by its digits, as before
    CHECK(found("") == "E\u0301mile Sample|Zoë Example|Ștefan Example");   // the first card is the phone's own
    CHECK(found("anybody").empty());                          // CONTROL
}

// No phone; a phone that keeps its contacts: a name cannot be found, a number said can be called.
static void nina_no_phone_no_contacts() {
    Rig r;
    r.up();
    PhoneFind f{};
    put(f.name, "Ada");
    CHECK(r.ask<PhoneFound>(f).why == PHONE_WHY_NO_PHONE);
    CHECK(r.ask<PhoneCalled>(to("Ada")).why == PHONE_WHY_NO_PHONE);
    CHECK(r.ask<PhoneCalled>(PhoneRedial{}).why == PHONE_WHY_NO_PHONE);
    r.doing("org.bluez.obex", "{\"refuse\": {\"at\": \"session\", \"error\": \"org.bluez.obex.Error.Forbidden\"}}");
    r.phone_connected();
    CHECK(r.until([](const PhoneState& st) { return st.contacts == PHONE_REFUSED; }));
    CHECK(r.ask<PhoneFound>(f).why == PHONE_WHY_NO_CONTACTS);
    CHECK(r.ask<PhoneCalled>(to("Ada Example")).why == PHONE_WHY_NO_CONTACTS);
    CHECK(r.ask<PhoneCalled>(PhoneRedial{}).why == PHONE_WHY_NO_CONTACTS);
    CHECK(r.called("Dial") == 0);
    CHECK(r.ask<PhoneCalled>(to("", "", "+1-555-0110")).reason == PLUGIN_OK && r.called("Dial", "+1-555-0110") == 1);
}

// A dial that fails: refused at once; lost with the network; never confirmed. Never dialled again.
static void nina_dial_fails() {
    Rig r;
    r.up();
    r.phone_connected();
    read_through(r);
    r.doing("org.ofono", "{\"refuse_dial\": {\"error\": \"org.ofono.Error.Failed\"}}");
    auto a = r.ask<PhoneCalled>(to("Ben Sample"));
    CHECK(a.reason == PLUGIN_REFUSED && a.why == PHONE_WHY_PHONE_SAID_NO && !a.name[0]);
    CHECK(line_is(r, PHONE_LINE_FREE, PHONE_DIALLED_REFUSED) && r.called("Dial") == 1);
    r.doing("org.ofono", "{\"refuse_dial\": {\"error\": \"\"}}");
    CHECK(r.ask<PhoneCalled>(to("Ben Sample")).reason == PLUGIN_OK);
    r.doing("org.ofono", "{\"far_hangup\": {\"reason\": \"network\"}}");
    CHECK(line_is(r, PHONE_LINE_FREE, PHONE_DIALLED_NO_NETWORK));
    r.doing("org.ofono", "{\"dial_unanswered\": {\"dialled\": false}}");
    CHECK(r.ask<PhoneCalled>(to("Ben Sample")).reason == PLUGIN_OK);
    CHECK(line_is(r, PHONE_LINE_DIALS, PHONE_DIALLED_ASKED));
    CHECK(line_is(r, PHONE_LINE_FREE, PHONE_DIALLED_UNCONFIRMED, 40000) && r.called("Dial") == 3);
}

// phone_redial: the phone's newest outgoing call, then the last one of this link, by a hand too. It never says whose.
static void nina_redial() {
    Rig r;
    r.up();
    const std::string at = "X-IRMC-CALL-DATETIME;";
    book(r, "cch", card("Ben Sample", "CELL", "+1-555-0111", at + "MISSED:20261226T181500\\n") +
                   card("Old Sample", "CELL", "+1-555-0151", at + "DIALED:20261224T090000\\n") +
                   card("Ada Example", "CELL", "+1-555-0101", at + "DIALED:20261225T093000\\n"));
    const uint32_t s = r.phone_connected();
    read_through(r);
    auto a = r.ask<PhoneCalled>(PhoneRedial{});
    CHECK(a.reason == PLUGIN_OK && !a.name[0] && !a.label[0] && a.matches_count == 0);
    CHECK(r.called("Dial", "+1-555-0101") == 1 && r.called("Dial") == 1);
    r.doing("org.ofono", "{\"far_hangup\": {}}");
    CHECK(line_is(r, PHONE_LINE_FREE, PHONE_DIALLED_ENDED_THERE));
    PhoneDial d{};
    d.session = s;
    put(d.number, "+1-555-0110");
    CHECK(r.ask<PhoneAnswer>(d).reason == PLUGIN_OK);
    r.doing("org.ofono", "{\"far_hangup\": {}}");
    CHECK(line_is(r, PHONE_LINE_FREE, PHONE_DIALLED_ENDED_THERE));
    CHECK(r.ask<PhoneCalled>(PhoneRedial{}).reason == PLUGIN_OK && r.called("Dial", "+1-555-0110") == 2);
}
static void nina_redial_nothing_before() {
    Rig r;
    r.up();
    book(r, "cch", card("Ben Sample", "CELL", "+1-555-0111", "X-IRMC-CALL-DATETIME;MISSED:20261226T181500\\n"));
    r.phone_connected();
    read_through(r);
    const auto a = r.ask<PhoneCalled>(PhoneRedial{});    // a missed call is not one we made
    CHECK(a.reason == PLUGIN_NO_SUCH && a.why == PHONE_WHY_NOTHING_BEFORE && r.called("Dial") == 0);
}

// What the presenter writes on its output holds no name and no number, whatever she asked and however it ended.
static void nina_writes_no_name() {
    Rig r;
    r.start_bus();
    r.start_standins();
    const std::string written = r.dir + "/presenter.log";
    const int fd = open(written.c_str(), O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0600);
    CHECK(fd >= 0);
    r.presenter = spawn({presenter_bin}, {"THEIA_CONFIG=" + r.config, "RUNTIME_DIRECTORY=" + r.vcards}, fd, fd);
    close(fd);
    r.phone_connected();
    read_through(r);
    PhoneFind f{};
    put(f.name, "Ada");
    f.with_numbers = true;
    r.ask<PhoneFound>(f);
    r.ask<PhoneCalled>(to("Ada"));
    r.ask<PhoneCalled>(to("Zoe"));
    r.ask<PhoneCalled>(to("", "", "12-555-01x"));
    r.doing("org.ofono", "{\"refuse_dial\": {\"error\": \"org.ofono.Error.Failed\"}}");
    CHECK(r.ask<PhoneCalled>(to("Ben Sample")).why == PHONE_WHY_PHONE_SAID_NO);
    std::ifstream in(written);
    const std::string all((std::istreambuf_iterator<char>(in)), {});
    CHECK(all.find("the phone refused the dial") != std::string::npos);   // the file is the presenter's
    for (const char* no : {"Ada", "Zoe", "Ben", "Sample", "555"}) CHECK(all.find(no) == std::string::npos);
}

// ---- the release gate's cases (tests/GATE.md) ---------------------------------------------------------------------------
static uint32_t another_phone(Rig& r, const char* n) {   // paired, connected, its hands-free modem up
    const std::string a = std::string("{\"address\": \"00:00:5E:00:53:") + n + "\", ";
    r.doing("org.bluez", "{\"phone\": " + a + "\"alias\": \"Phone " + n + "\", \"paired\": true, \"connected\": true, \"trusted\": true}}");
    r.doing("org.ofono", "{\"modem\": " + a + "\"name\": \"Phone " + n + "\"}}");
    CHECK(r.until([&](const PhoneState& s) {
        for (size_t i = 0; i < s.devices_count; ++i) if (std::string(s.devices[i].label) == std::string("Phone ") + n) return s.session > 0;
        return false;
    }));
    return r.now().session;
}

static std::string device_of(const PhoneState& s, const std::string& label) {
    for (size_t i = 0; i < s.devices_count; ++i) if (label == s.devices[i].label) return s.devices[i].device;
    return "";
}

// CON-T01: another phone takes nothing over. The one in use stays, with its call, whatever order BlueZ's paths have; a
// switch to the other waits for the call to end.
static void second_phone_takes_nothing_over() {
    Rig r;
    r.up();
    const uint32_t s = another_phone(r, "02");
    const uint32_t id = answered_call(r, s);
    another_phone(r, "01");   // its path sorts before the first one's
    sleep_ms(500);
    PhoneState st = r.now();
    CHECK(st.session == s && r.call(st, PHONE_ACTIVE) != nullptr);
    PhoneSelectAsk sel{};
    put(sel.device, device_of(st, "Phone 01"));
    CHECK(r.ask<PhoneAnswer>(sel).reason == PLUGIN_REFUSED);
    st = r.now();
    CHECK(st.session == s && r.call(st, PHONE_ACTIVE) != nullptr);
    CHECK(r.ask<PhoneAnswer>(on<PhoneHangUpAsk>(s, id)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& x) { return !r.call(x, PHONE_ACTIVE); }));
    CHECK(r.ask<PhoneAnswer>(sel).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& x) { return x.session == s + 1; }));
    CHECK(r.called("Hangup") == 1);
}

// CON-T07: the audio service is told of a ring at once, of a call, and of its end; also anew when it comes back, and the
// phase ends when the presenter is gone.
static void the_audio_service_is_told_of_a_ring() {
    Rig r;
    Audio a(r.dir, true);
    r.up();
    CHECK(a.wait_for("node.client phone", 0, 8000));   // said at the start
    const uint32_t s = r.phone_connected();
    size_t from = a.seen.size();
    r.doing("org.ofono", "{\"ring\": {}}");
    CHECK(a.wait_for("node.phase ringing 28:", from, 5000));
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_INCOMING); }));
    const uint32_t id = r.call(r.now(), PHONE_INCOMING)->call;
    from = a.seen.size();
    CHECK(r.ask<PhoneAnswer>(on<PhoneAnswerAsk>(s, id)).reason == PLUGIN_OK);
    CHECK(a.wait_for("node.phase active 28:", from, 5000));
    from = a.seen.size();
    CHECK(r.ask<PhoneAnswer>(on<PhoneHangUpAsk>(s, id)).reason == PLUGIN_OK);
    CHECK(a.wait_for("node.phase none", from, 5000));
    r.doing("org.ofono", "{\"ring\": {}}");
    CHECK(a.wait_for("node.phase ringing", from, 5000));
    a.end();
    sleep_ms(500);
    a.start();   // it knows nothing: told again
    CHECK(a.wait_for("node.phase ringing 28:", 0, 8000));
    from = a.seen.size();
    stop(r.presenter);
    CHECK(a.wait_for("node.phase none", from, 8000));
}

static int pages(Rig& r) { return r.called("ConnectProfile"); }

// CON-T01: a lost phone is paged again with growing pauses, not while another phone is in use, never a forgotten one.
static void a_lost_phone_is_paged_again() {
    Rig r;
    r.times(100, 120000);   // pauses of 0.1, 0.2, 0.4 ... s
    r.up();
    r.phone_connected();
    CHECK(pages(r) == 0);
    r.doing("org.bluez", "{\"refuse_connect\": {}}");
    r.doing("org.bluez", "{\"connect\": {\"on\": false}}");
    sleep_ms(1000);
    const int early = pages(r);
    CHECK(early >= 3 && early <= 5);          // 0, 0.1, 0.3, 0.7
    sleep_ms(1000);
    CHECK(pages(r) - early <= 1);             // 1.5: the pauses grow
    r.doing("org.bluez", "{\"refuse_connect\": {\"refuse\": false}}");
    CHECK(r.until([](const PhoneState& s) { return s.devices_count == 1 && s.devices[0].connected; }, 8000));
    const int back = pages(r);
    sleep_ms(1000);
    CHECK(pages(r) == back);                  // it is there
    // Lost again while another phone is in use: no page
    r.doing("org.bluez", "{\"phone\": {\"address\": \"00:00:5E:00:53:02\", \"alias\": \"Other\", \"paired\": true, \"connected\": true}}");
    CHECK(r.until([](const PhoneState& s) { return s.devices_count == 2; }));
    r.doing("org.bluez", "{\"connect\": {\"on\": false}}");
    sleep_ms(1000);
    CHECK(pages(r) == back);
    r.doing("org.bluez", "{\"refuse_connect\": {}}");
    r.doing("org.bluez", "{\"refuse_connect\": {\"address\": \"00:00:5E:00:53:02\"}}");
    r.doing("org.bluez", "{\"connect\": {\"address\": \"00:00:5E:00:53:02\", \"on\": false}}");
    CHECK(r.until([&](const PhoneState&) { return pages(r) > back + 2; }, 8000));   // the other gone: both are paged
    // Forgotten: never again
    for (const auto& name : {"Test phone", "Other"}) {
        PhoneForgetAsk f{};
        put(f.device, device_of(r.now(), name));
        CHECK(r.ask<PhoneAnswer>(f).reason == PLUGIN_OK);
    }
    CHECK(r.until([](const PhoneState& s) { return s.devices_count == 0; }));
    const int gone = pages(r);
    sleep_ms(2000);
    CHECK(pages(r) == gone);
}

// A link lost for a moment reads nothing anew; lost for longer, the book goes (CON-T04's care).
static void a_short_break_keeps_the_book() {
    Rig r;
    r.times(1000, 2000);
    r.up();
    const uint32_t s = r.phone_connected();
    CHECK(r.until([](const PhoneState& st) { return st.contacts == PHONE_READY && st.history == PHONE_READY; }));
    sleep_ms(300);
    const int pulls = r.called("PullAll");
    r.doing("org.ofono", "{\"modem_gone\": {}}");
    CHECK(r.until([](const PhoneState& st) { return st.calls != PHONE_READY; }));
    PhoneContactsAsk q{};
    q.session = s;
    q.count = 10;
    CHECK(r.ask<PhoneContacts>(q).reason == PLUGIN_REFUSED);   // none is answered meanwhile
    r.doing("org.ofono", "{\"modem\": {}}");
    CHECK(r.until([](const PhoneState& st) { return st.calls == PHONE_READY; }));
    CHECK(r.now().contacts == PHONE_READY);
    sleep_ms(2500);
    CHECK(r.called("PullAll") == pulls && r.now().contacts == PHONE_READY);   // not read anew, and the timer is gone
    r.doing("org.ofono", "{\"modem_gone\": {}}");
    CHECK(r.until([](const PhoneState& st) { return st.contacts == PHONE_FUNCTION_UNSET && st.history == PHONE_FUNCTION_UNSET; }, 6000));
    r.doing("org.ofono", "{\"modem\": {}}");
    CHECK(r.until([](const PhoneState& st) { return st.contacts == PHONE_READY; }));
    CHECK(r.called("PullAll") > pulls);
}

// CON-T01: a paired phone out of reach is paged again (when pairing closes), a forgotten one never.
static void forget_stops_reconnect() {
    Rig r;
    r.times(600000, 120000);   // the series' later pages are out of this case's time
    r.start_bus();
    r.start_standins();
    r.doing("org.bluez", "{\"phone\": {\"paired\": true, \"connected\": false, \"trusted\": true}}");
    r.doing("org.bluez", "{\"refuse_connect\": {}}");
    r.start_presenter();
    CHECK(r.until([&](const PhoneState& s) { return s.devices_count == 1 && r.called("ConnectProfile") == 1; }));
    const std::string device = r.now().devices[0].device;
    const auto pairing_once = [&] {
        PhoneCar car{};
        car.parked = true;
        CHECK(r.ask<PhoneAnswer>(car).reason == PLUGIN_OK);
        PhonePairingOpen o{};
        o.seconds = 60;
        CHECK(r.ask<PhoneAnswer>(o).reason == PLUGIN_OK);
        CHECK(r.until([](const PhoneState& s) { return s.pairing == PHONE_PAIRING_OPEN; }));
        car.parked = false;
        CHECK(r.ask<PhoneAnswer>(car).reason == PLUGIN_OK);
        CHECK(r.until([](const PhoneState& s) { return s.pairing == PHONE_PAIRING_CLOSED; }));
        sleep_ms(500);
    };
    pairing_once();
    CHECK(r.called("ConnectProfile") == 2);
    PhoneForgetAsk f{};
    put(f.device, device);
    CHECK(r.ask<PhoneAnswer>(f).reason == PLUGIN_OK);
    CHECK(r.until([](const PhoneState& s) { return s.devices_count == 0; }));
    pairing_once();
    CHECK(r.called("ConnectProfile") == 2);
}

// CON-T02: the phone refuses its contacts, and calls go on whole: a ring answered and hung up, a ring declined, a dial
// once. No name is shown.
static void calls_without_contacts() {
    Rig r;
    r.up();
    r.doing("org.bluez.obex", "{\"refuse\": {\"at\": \"session\"}}");
    const uint32_t s = r.phone_connected();
    CHECK(r.until([](const PhoneState& st) { return st.contacts == PHONE_REFUSED && st.history == PHONE_REFUSED; }));
    const uint32_t id = answered_call(r, s);
    CHECK(std::string(r.call(r.now(), PHONE_ACTIVE)->name).empty());
    CHECK(r.ask<PhoneAnswer>(on<PhoneHangUpAsk>(s, id)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { return !r.call(st, PHONE_ACTIVE); }));
    r.doing("org.ofono", "{\"ring\": {\"number\": \"+1-555-0102\"}}");
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_INCOMING); }));
    CHECK(r.ask<PhoneAnswer>(on<PhoneDeclineAsk>(s, r.call(r.now(), PHONE_INCOMING)->call)).reason == PLUGIN_OK);
    CHECK(r.until([&](const PhoneState& st) { return !r.call(st, PHONE_INCOMING); }));
    PhoneDial d{};
    d.session = s;
    put(d.number, "+1-555-0110");
    CHECK(r.ask<PhoneAnswer>(d).reason == PLUGIN_OK);
    r.doing("org.ofono", "{\"far_answer\": {}}");
    CHECK(r.until([&](const PhoneState& st) { return r.call(st, PHONE_ACTIVE); }));
    r.doing("org.ofono", "{\"far_hangup\": {}}");
    CHECK(r.until([&](const PhoneState& st) { return !r.call(st, PHONE_ACTIVE); }));
    CHECK(r.called("Dial") == 1 && r.now().contacts == PHONE_REFUSED);
}

// The contacts read again after a second, not ten minutes
static void read_again_soon(Rig& r) {
    std::ofstream(r.config) << "{\"package\": \"system.phone\", \"nodes\": {\"phone_plugin\": {\"bus\": \"" << r.address
                            << "\", \"contacts_again_s\": 1, \"aa_handoff\": \"" << r.aa << "\"}}}\n";
}

// CON-T04: contacts revoked while they are read again (the transfer ends in error), or at the next session: what was held
// goes, reads are refused, a ring has no name, and calls go on.
static void contacts_revoked() {
    for (const std::string at : {"transfer", "session"}) {
        Rig r;
        read_again_soon(r);
        r.up();
        const uint32_t s = r.phone_connected();
        CHECK(r.until([](const PhoneState& st) { return st.contacts == PHONE_READY && st.history == PHONE_READY; }));
        r.doing("org.bluez.obex", "{\"slow\": {\"ms\": 800}}");
        const int pulls = r.called("PullAll");
        if (at == "transfer") CHECK(r.until([&](const PhoneState&) { return r.called("PullAll") > pulls; }));
        r.doing("org.bluez.obex", "{\"refuse\": {\"at\": \"" + at + "\"}}");   // the transfer: the one under way
        CHECK(r.until([&](const PhoneState& st) { return st.contacts != PHONE_READY && st.history != PHONE_READY; }, 8000));
        PhoneContactsAsk q{};
        q.session = s;
        q.count = 10;
        const auto page = r.ask<PhoneContacts>(q);
        CHECK(page.reason == PLUGIN_REFUSED && page.total == 0);
        answered_call(r, s);
        CHECK(std::string(r.call(r.now(), PHONE_ACTIVE)->name).empty());
    }
}

// CON-T04: the old transfer's end, come after the phone was forgotten, brings nothing back.
static void old_transfer_brings_nothing_back() {
    Rig r;
    r.up();
    r.doing("org.bluez.obex", "{\"slow\": {\"ms\": 1500}}");
    r.phone_connected();
    CHECK(r.until([&](const PhoneState& s) { return s.devices_count == 1 && r.called("PullAll") == 1; }));
    PhoneForgetAsk f{};
    put(f.device, r.now().devices[0].device);
    CHECK(r.ask<PhoneAnswer>(f).reason == PLUGIN_OK);
    sleep_ms(2500);   // the stand-in ends the transfer anyway
    const PhoneState st = r.now();
    CHECK(st.contacts == PHONE_FUNCTION_UNSET && st.history == PHONE_FUNCTION_UNSET);
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "phone_test PRESENTER STANDIN [CASE]\n");
        return 2;
    }
    char real[4096];
    presenter_bin = realpath(argv[1], real) ? real : argv[1];
    standin_py = realpath(argv[2], real) ? real : argv[2];
    // The audio service's fixture and this plugin's plugin.yaml, for the step 6 cases
    if (const char* a = std::getenv("PHONE_AUDIOD")) audiod_bin = realpath(a, real) ? real : a;
    if (const char* m = std::getenv("PHONE_MANIFEST")) manifest_yaml = realpath(m, real) ? real : m;
    signal(SIGPIPE, SIG_IGN);
    // The replies to our calls come in through the process's TIPC mux
    rt::TipcMux mux;
    rt::set_process_mux(&mux);
    mux.start();
    const std::map<std::string, void (*)()> cases = {
        {"bus_not_up_yet", bus_not_up_yet},
        {"daemons_come_late", daemons_come_late},
        {"ring_then_answer", ring_then_answer},
        {"decline_is_not_hang_up", decline_is_not_hang_up},
        {"dial_once", dial_once},
        {"dial_refused", dial_refused},
        {"bus_does_not_answer", bus_does_not_answer},
        {"dial_unconfirmed", dial_unconfirmed},
        {"dial_answer_lost", dial_answer_lost},
        {"modem_gone_during_a_call", modem_gone_during_a_call},
        {"network_ends_the_call", network_ends_the_call},
        {"signal_carrier_battery", signal_carrier_battery},
        {"contacts_in_memory", contacts_in_memory},
        {"contacts_never_on_disk", contacts_never_on_disk},
        {"page_refused", page_refused},
        {"forget_drops_memory", forget_drops_memory},
        {"pairing_only_parked", pairing_only_parked},
        {"parked_from_state_management", parked_from_state_management},
        {"android_auto_profile", android_auto_profile},
        {"pairing_cancelled", pairing_cancelled},
        {"pairing_closes_when_driving", pairing_closes_when_driving},
        {"sound_never_connects_a_card", sound_never_connects_a_card},
        {"old_session_refused", old_session_refused},
        {"call_takes_the_call_role", call_takes_the_call_role},
        {"dialling_takes_the_call_role", dialling_takes_the_call_role},
        {"sound_to_by_the_audio_service", sound_to_by_the_audio_service},
        {"mute_on_the_car_side", mute_on_the_car_side},
        {"mute_said_again_after_a_restart", mute_said_again_after_a_restart},
        {"audio_service_restarted", audio_service_restarted},
        {"nina_now", nina_now},
        {"nina_find", nina_find},
        {"nina_calls_one_match", nina_calls_one_match},
        {"nina_never_dials_a_doubt", nina_never_dials_a_doubt},
        {"nina_two_of_one_name", nina_two_of_one_name},
        {"nina_chosen_only_of_the_offered", nina_chosen_only_of_the_offered},
        {"nina_offer_ends_with_the_book", nina_offer_ends_with_the_book},
        {"nina_names_without_marks", nina_names_without_marks},
        {"contacts_without_marks", contacts_without_marks},
        {"nina_no_phone_no_contacts", nina_no_phone_no_contacts},
        {"nina_dial_fails", nina_dial_fails},
        {"nina_redial", nina_redial},
        {"nina_redial_nothing_before", nina_redial_nothing_before},
        {"nina_writes_no_name", nina_writes_no_name},
        {"second_phone_takes_nothing_over", second_phone_takes_nothing_over},
        {"forget_stops_reconnect", forget_stops_reconnect},
        {"the_audio_service_is_told_of_a_ring", the_audio_service_is_told_of_a_ring},
        {"a_lost_phone_is_paged_again", a_lost_phone_is_paged_again},
        {"a_short_break_keeps_the_book", a_short_break_keeps_the_book},
        {"calls_without_contacts", calls_without_contacts},
        {"contacts_revoked", contacts_revoked},
        {"old_transfer_brings_nothing_back", old_transfer_brings_nothing_back},
    };
    const char* only = argc > 3 ? argv[3] : std::getenv("PHONE_CASE");
    int ran = 0;
    for (const auto& [name, fn] : cases) {
        if (only && *only && name != only) continue;
        std::fprintf(stderr, "case %s\n", name.c_str());
        fn();
        ++ran;
    }
    CHECK(ran > 0);
    std::fprintf(stderr, "%d cases passed\n", ran);
    return 0;
}
