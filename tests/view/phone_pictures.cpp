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
    Rig::need(argc > 7 && QString(argv[argc - 1]).endsWith("standin.py"), "the stand-ins' script is the last argument");
    const QString standin = QFileInfo(argv[argc - 1]).canonicalFilePath();
    Rig rig(argc - 1, argv);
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
    };

    // No phone
    if (!Rig::wait([&] { return state()["adapter"].toBool(); }, 10000)) qCritical() << "seen:" << core->ask("see phone");
    CHECK(state()["adapter"].toBool());
    CHECK(core->ask("show phone full third") == "ok" && core->says("phone", "phone.pair", "Pair a phone"));
    pictures("no-phone");
    std::puts("PH-V1 no phone: \"No phone\", and how to pair one");

    // A phone, its signal, battery and network, and its recent calls
    CHECK(doing("org.bluez", R"({"phone": {"paired": true, "connected": true, "trusted": true, "alias": "Test phone"}})"));
    CHECK(doing("org.ofono", R"({"modem": {}})"));
    CHECK(doing("org.ofono", R"({"network": {"strength": 80, "name": "Example Net", "battery": 4}})"));
    CHECK(Rig::wait([&] { return state()["phone"] == "Test phone" && state()["history"] == "ready" && state()["contacts"] == "ready"; }, 15000));
    CHECK(core->ask("show phone full third") == "ok");
    CHECK(Rig::wait([&] { return core->ask("text phone phone.recent").contains("Ben Sample"); }, 5000));
    pictures("idle");
    std::puts("PH-V2 a phone: its name, signal and battery; the last calls, the missed one marked");

    // A ring: who, Answer and Decline, the dial's hint
    CHECK(doing("org.ofono", R"({"ring": {"number": "+1-555-0101"}})"));
    CHECK(Rig::wait([&] { return first("incoming")["name"] == "Ada Example"; }, 5000));
    CHECK(core->ask("show phone full third") == "ok" && core->says("phone", "phone.ringing", "Ada Example"));
    pictures("ring");
    std::puts("PH-V3 a ring: the caller's name from the book, Answer and Decline, the dial's press");

    // Answered by a finger on Answer: the time goes on
    CHECK(core->ask("show phone full third") == "ok" && core->press("phone", "phone.answer"));
    CHECK(Rig::wait([&] { return !first("active").isEmpty(); }, 5000));
    QTest::qWait(3200);
    CHECK(core->says("phone", "phone.who", "Ada Example") && core->ask("text phone phone.status").contains(QRegularExpression("^0:0[2-5]$")));
    pictures("call");
    // Whatever is open beside it, a call in progress shows: its Keypad is there to be pressed with the phones' page open.
    for (const char* room : {"two_thirds", "whole"}) {
        CHECK(core->ask(QString("show phone full ") + room) == "ok" && core->press("phone", "phone.tab.phones"));
        CHECK(core->press("phone", "phone.tones") && core->press("phone", "phone.tones") && core->press("phone", "phone.tab.recents"));
    }
    std::puts("PH-V4 a call: who, the time, End, Mute, Keypad, the sound to the phone; the call shows whatever page is open");

    // Ended from the view
    CHECK(core->ask("show phone full third") == "ok" && core->press("phone", "phone.end"));
    CHECK(Rig::wait([&] { return !first("ended").isEmpty(); }, 5000));
    pictures("ended");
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

    standins.terminate();
    daemon.terminate();
    standins.waitForFinished(3000);
    daemon.waitForFinished(3000);
    QDir(dir).removeRecursively();
    QDir(shm).removeRecursively();
    std::puts("PASS");
    return 0;
}
