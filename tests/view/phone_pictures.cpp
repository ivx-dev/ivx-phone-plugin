// For ivx-hmi tests/node-plugin/own/phone_pictures.cpp, with tests/view/ivx-hmi.patch (M4 step 5): the phone's view, its pictures at 455, 910 and 1280 and on Home, with the
// presenter on a private bus with the stand-ins of BlueZ, oFono and obexd (ivx-phone-plugin tests/standins). The presenter is
// given that bus by DBUS_SYSTEM_BUS_ADDRESS, always: it never reaches the machine's own system bus.
#include "Rig.h"

#include <QProcess>
#include <QRegularExpression>
#include <cstdlib>

namespace {

QProcessEnvironment plain() {   // the host's programs, without Qt's libraries
    QProcessEnvironment env;
    env.insert("PATH", "/usr/bin:/bin");
    env.insert("LC_ALL", "C.UTF-8");
    return env;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    // The stand-ins' script comes last; the rig does not know it
    Rig::need(argc > 8 && QString(argv[argc - 2]).endsWith("standin.py"), "the stand-ins' script and `parked` are the last arguments");
    const QString standin = QFileInfo(argv[argc - 2]).canonicalFilePath(), parked = QFileInfo(argv[argc - 1]).canonicalFilePath();
    Rig rig(argc - 2, argv);
    auto& phone = rig.plugin("phone");

    // The private bus, short: a socket's path has a limit
    char name[] = "/tmp/ivx-phone-XXXXXX";
    Rig::need(::mkdtemp(name) != nullptr);
    const QString dir = name, address = "unix:path=" + dir + "/bus";
    {
        QFile conf(dir + "/bus.conf");
        Rig::need(conf.open(QIODevice::WriteOnly));
        conf.write(("<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\" "
                    "\"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n<busconfig><type>session</type><listen>" + address +
                    "</listen><auth>EXTERNAL</auth><policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>\n").toUtf8());
    }
    QProcess daemon, standins;
    daemon.setProcessEnvironment(plain());
    daemon.start("/usr/bin/dbus-daemon", {"--nofork", "--nopidfile", "--config-file=" + dir + "/bus.conf"});
    CHECK(Rig::wait([&] { return QFile::exists(dir + "/bus"); }, 5000));
    auto env = plain();
    env.insert("STANDIN_OBEX_CACHE", dir);
    standins.setProcessEnvironment(env);
    standins.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    standins.start("/usr/bin/python3", {"-I", standin, "--address", address, "--serve", "bluez,ofono,obex"});
    QByteArray heard;
    const bool ready = Rig::wait([&] { standins.waitForReadyRead(100); heard += standins.readAllStandardOutput(); return heard.contains("ready"); }, 10000);
    if (!ready) qCritical() << "stand-ins:" << standins.state() << standins.exitCode() << heard << standins.errorString() << standin;
    CHECK(ready);
    const auto doing = [&](const char* daemonName, const QString& json) {
        QProcess p;
        p.setProcessEnvironment(plain());
        p.start("/usr/bin/gdbus", {"call", "--address", address, "--dest", daemonName, "--object-path", "/org/ivx/test/Standin",
                                   "--method", "org.ivx.test.Standin.Do", "'" + json + "'"});
        p.waitForFinished(5000);
        const auto said = p.readAllStandardOutput();
        if (p.exitCode() != 0 || said.contains("error")) qCritical() << "stand-in:" << json << said << p.readAllStandardError();
        return p.exitCode() == 0;
    };

    // The vCards go to memory, as RuntimeDirectory=ivx-phone does on the image
    char shm[] = "/dev/shm/ivx-phone-XXXXXX";
    Rig::need(::mkdtemp(shm) != nullptr);
    phone.env["DBUS_SYSTEM_BUS_ADDRESS"] = address;
    phone.env["RUNTIME_DIRECTORY"] = QString(shm);
    CHECK(rig.start() && rig.show(phone, "full"));
    auto& core = rig.core;
    const auto state = [&] { return core->see("phone")["state"].toObject(); };
    const auto first = [&](const char* callState) {
        for (const auto& c : state()["list"].toArray())
            if (c.toObject()["state"] == callState) return c.toObject();
        return QJsonObject{};
    };
    // Every face of one moment: the card on Home, and the open view in a third, two thirds and the whole width
    const auto pictures = [&](const QString& moment) {
        CHECK(core->ask("show phone card") == "ok" && core->ask("size phone 600 72") == "ok");   // as wide as a card on Home
        QTest::qWait(400);
        CHECK(core->ask("grab phone " + moment + "-card") == "ok");
        for (const auto& [room, width] : {std::pair{"third", "455"}, {"two_thirds", "910"}, {"whole", "1280"}}) {
            CHECK(core->ask(QString("show phone full ") + room) == "ok" && core->ask(QString("size phone ") + width + " 400") == "ok");   // the left pane
            QTest::qWait(600);
            CHECK(core->ask("grab phone " + moment + "-" + width) == "ok");
        }
        return 0;
    };

    // No phone
    if (!Rig::wait([&] { return state()["adapter"].toBool(); }, 10000)) qCritical() << "seen:" << core->ask("see phone");
    CHECK(state()["adapter"].toBool());
    // The phones, pairing one, which is used and forgetting one are the page that Settings opens (view.configure: phones), and nowhere else
    const auto phones = [&](bool there) { return core->ask(QString("view phone") + (there ? " phones" : "")) == "ok"; };
    const auto shows = [&](const char* words) {   // seen, not only there
        for (const auto& text : QJsonDocument::fromJson(core->ask("inks phone").toUtf8()).array())
            if (text.toObject()["words"].toString().startsWith(words)) return true;
        return false;
    };
    const auto comes = [&](const char* words) { return Rig::wait([&] { return shows(words); }, 5000); };
    for (const char* room : {"third", "whole"}) {
        CHECK(core->ask(QString("show phone full ") + room) == "ok" && phones(false) && core->ask("size phone " + QString(room == QString("third") ? "455" : "1280") + " 780") == "ok");
        CHECK(comes("Pair one in Settings, Plugins, Phone.") && !shows("Pair a phone"));
        CHECK(phones(true) && comes("Pair a phone") && comes("No paired phone") && !shows("Pair one in"));
        CHECK(phones(false));
    }
    CHECK(pictures("no-phone") == 0);
    CHECK(core->ask("show phone full whole") == "ok" && phones(true));
    CHECK(pictures("phones-none") == 0);
    CHECK(phones(false));
    std::puts("PH-V1 no phone: where one is paired; pairing is on the page that Settings opens");

    // A phone, its signal, battery and network, and its recent calls
    CHECK(doing("org.bluez", R"({"phone": {"paired": true, "connected": true, "trusted": true, "alias": "Test phone"}})"));
    CHECK(doing("org.ofono", R"({"modem": {}})"));
    CHECK(doing("org.ofono", R"({"network": {"strength": 80, "name": "Example Net", "battery": 4}})"));
    CHECK(Rig::wait([&] { return state()["phone"] == "Test phone" && state()["history"] == "ready" && state()["contacts"] == "ready"; }, 15000));
    CHECK(core->ask("show phone full third") == "ok");
    CHECK(Rig::wait([&] { return core->ask("text phone phone.recent").contains("Ben Sample"); }, 5000));
    CHECK(pictures("idle") == 0);
    std::puts("PH-V2 a phone: its name, signal and battery; the last calls, the missed one marked");

    // The phones: the chosen one is used for calls or forgotten; none of the page's calls and contacts is beside them
    for (const char* room : {"third", "whole"}) {
        CHECK(core->ask(QString("show phone full ") + room) == "ok" && phones(false) && core->ask("size phone " + QString(room == QString("third") ? "455" : "1280") + " 780") == "ok" && comes("Ben Sample") && !shows("Pair a phone"));
        CHECK(phones(true) && comes("Pair a phone") && shows("Connected") && !shows("Ben Sample") && !shows("Contacts") && !shows("Number pad"));
        CHECK(comes("Forget") && !shows("Use for calls"));   // of the one in use, which no list lets anybody press
        CHECK(phones(false));
    }
    CHECK(core->ask("show phone full whole") == "ok" && phones(true) && core->ask("size phone 1280 338") == "ok");
    QTest::qWait(600);
    CHECK(core->ask("grab phone phones-1280") == "ok" && phones(false));
    std::puts("PH-V7 the phones: listed, the one in use ready to be forgotten, and another paired, on their own page alone");

    // A ring: who, Answer and Decline, the dial's hint
    CHECK(doing("org.ofono", R"({"ring": {"number": "+1-555-0101"}})"));
    CHECK(Rig::wait([&] { return first("incoming")["name"] == "Ada Example"; }, 5000));
    CHECK(core->ask("show phone full third") == "ok" && core->says("phone", "phone.ringing", "Ada Example"));
    CHECK(pictures("ring") == 0);
    std::puts("PH-V3 a ring: the caller's name from the book, Answer and Decline, the dial's press");

    // Answered by a finger on Answer: the time goes on
    CHECK(core->ask("show phone full third") == "ok" && core->press("phone", "phone.answer"));
    CHECK(Rig::wait([&] { return !first("active").isEmpty(); }, 5000));
    QTest::qWait(3200);
    CHECK(core->says("phone", "phone.who", "Ada Example") && core->ask("text phone phone.status").contains(QRegularExpression("^0:0[2-5]$")));
    CHECK(pictures("call") == 0);
    // Whatever is open beside it, a call in progress shows: its Keypad is there to be pressed with the phones' page open.
    for (const char* room : {"two_thirds", "whole"}) {
        CHECK(core->ask(QString("show phone full ") + room) == "ok" && phones(true));
        CHECK(core->press("phone", "phone.tones") && core->press("phone", "phone.tones") && phones(false));
    }
    std::puts("PH-V4 a call: who, the time, End, Mute, Keypad, the sound to the phone; the call shows whatever page is open");

    // Ended from the view
    CHECK(core->ask("show phone full third") == "ok" && core->press("phone", "phone.end"));
    CHECK(Rig::wait([&] { return !first("ended").isEmpty(); }, 5000));
    CHECK(pictures("ended") == 0);
    std::puts("PH-V5 ended here: \"Call ended\" for a while");

    // The whole width: a contact chosen, its numbers on the right
    CHECK(Rig::wait([&] { return first("ended").isEmpty(); }, 15000));
    CHECK(core->ask("show phone full whole") == "ok" && core->ask("size phone 1280 400") == "ok" && core->press("phone", "phone.tab.contacts"));
    CHECK(Rig::wait([&] { return core->ask("text phone phone.rows").contains("Ada Exempla"); }, 5000));
    CHECK(core->press("phone", "phone.rows.0"));
    CHECK(core->says("phone", "phone.contact", "Ada Example"));
    QTest::qWait(400);
    CHECK(core->ask("grab phone contacts-1280") == "ok");
    CHECK(core->ask("room phone two_thirds") == "ok" && core->ask("size phone 910 400") == "ok");
    QTest::qWait(600);
    CHECK(core->ask("grab phone contacts-910") == "ok");
    std::puts("PH-V6 contacts, a page: a contact chosen, its numbers beside the list");

    // A phone asks to pair: the question, its six digits, Pair and No are all seen without scrolling, in the car's room for a page
    // (338), whichever page is open and whatever was chosen on it
    CHECK(core->ask("show phone full whole") == "ok" && core->ask("size phone 1280 400") == "ok" && phones(false) && core->press("phone", "phone.tab.contacts"));
    CHECK(Rig::wait([&] { return core->press("phone", "phone.rows.0"); }, 5000) && core->says("phone", "phone.contact", "Ada Example"));
    CHECK(QProcess::execute(parked, {"yes"}) == 0);
    CHECK(Rig::wait([&] { return state()["parked"].toBool(); }, 5000));
    CHECK(phones(true) && core->press("phone", "phone.pair") && Rig::wait([&] { return state()["pairing"] == "open"; }, 5000));
    CHECK(doing("org.bluez", R"({"phone": {"address": "00:00:5E:00:53:03", "alias": "Third phone"}})"));
    CHECK(doing("org.bluez", R"({"pair_from_phone": {"address": "00:00:5E:00:53:03", "passkey": 123456}})"));
    CHECK(Rig::wait([&] { return state()["pairing"] == "confirm"; }, 5000));
    const auto inside = [&](const char* item) {   // of the frame, whose own edge is 15 high at the foot
        const auto r = core->ask(QString("place phone ") + item).split(',');
        const bool so = r.size() == 4 && r[1].toDouble() >= 0 && r[1].toDouble() + r[3].toDouble() <= 338 - 15 && r[3].toDouble() > 20;
        if (!so) qCritical() << item << r;
        return so;
    };
    for (const auto& [room, width] : {std::pair{"whole", "1280"}, {"two_thirds", "910"}, {"third", "455"}})
        for (const bool there : {true, false}) {
            CHECK(core->ask(QString("room phone ") + room) == "ok" && core->ask(QString("size phone ") + width + " 338") == "ok" && phones(there));
            QTest::qWait(500);
            CHECK(core->ask("grab phone " + QString(there ? "pairing-" : "pairing-beside-") + width) == "ok");
            CHECK(comes("Pair with Third phone?") && shows("123456") && !shows("Forget") && inside("phone.code") && inside("phone.pair.yes") && inside("phone.pair.no"));
        }
    CHECK(core->press("phone", "phone.pair.no") && Rig::wait([&] { return state()["pairing"] != "confirm"; }, 5000));
    CHECK(QProcess::execute(parked, {"no"}) == 0);
    std::puts("PH-V9 a phone asks to pair: the digits, Pair and No are seen without scrolling in every width");

    // Two phones: another is pressed in the list and used or forgotten; the one in use is forgotten without a press on it
    CHECK(doing("org.bluez", R"({"phone": {"address": "00:00:5E:00:53:02", "paired": true, "trusted": true, "alias": "Second phone"}})"));
    const auto named = [&](const char* label) {
        for (const auto& d : state()["devices"].toArray())
            if (d.toObject()["label"] == label) return d.toObject()["device"].toString();
        return QString();
    };
    CHECK(core->ask("show phone full whole") == "ok" && phones(true) && core->ask("size phone 1280 338") == "ok" && comes("Second phone") && !shows("Use for calls"));
    CHECK(core->press("phone", "phone.phones." + named("Second phone")) && comes("Use for calls") && shows("Forget"));
    QTest::qWait(600);
    CHECK(core->ask("grab phone phones-two-1280") == "ok");
    CHECK(core->press("phone", "phone.forget") && Rig::wait([&] { return named("Second phone").isEmpty(); }, 5000) && !named("Test phone").isEmpty());
    CHECK(core->ask("show phone full third") == "ok" && phones(true) && comes("Test phone") && core->press("phone", "phone.forget"));
    CHECK(Rig::wait([&] { return state()["devices"].toArray().isEmpty(); }, 5000) && comes("No paired phone"));
    std::puts("PH-V8 another phone used or forgotten, and the one in use forgotten");

    standins.terminate();
    daemon.terminate();
    standins.waitForFinished(3000);
    daemon.waitForFinished(3000);
    QDir(dir).removeRecursively();
    QDir(shm).removeRecursively();
    std::puts("PASS");
    return 0;
}
