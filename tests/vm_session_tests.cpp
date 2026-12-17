#include "vm_session.h"
#include "runtime_check.h"

#include <QFile>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace launcher;

class VmSessionTests final : public QObject {
    Q_OBJECT

private slots:
    void clipboardFrames()
    {
        const std::string value = u8"剪贴板 🌐\r\nsecond\\line";
        const auto frame = evqclip::packet(value);
        evqclip::Lines reader;
        std::string output;
        auto receive = [&output](const auto &line) { output += evqclip::unpack(line); };
        auto corrupt = frame;
        corrupt[20] ^= 1;
        reader.feed(corrupt, receive);
        reader.feed(std::string(2 * evqclip::limit + 100, 'x') + '\n', receive);
        QVERIFY(output.empty());
        for (char c : frame) reader.feed({&c, 1}, receive);
        QVERIFY(output == value);
        QVERIFY(evqclip::packet(std::string(evqclip::limit + 1, 'x')).empty());
        QVERIFY(evqclip::packet(std::string("x\0y", 3)).empty());
    }

#ifdef Q_OS_WIN
    void clipboardConnection()
    {
        ClipboardChannel channel;
        auto port = channel.listen();
        QVERIFY(port);
        QTcpSocket client;
        client.connectToHost(QHostAddress::LocalHost, port);
        QVERIFY(client.waitForConnected(1500));
        channel.setPid(QCoreApplication::applicationPid());
        QSignalSpy text(&channel, &ClipboardChannel::textReceived);
        const auto value = QStringLiteral("剪贴板 123");
        const auto data = QByteArray::fromStdString(evqclip::packet(value.toUtf8().toStdString()));
        client.write("EVQHELLO1\n" + data);
        QTRY_VERIFY(channel.ready());
        QTRY_VERIFY(client.canReadLine());
        QCOMPARE(client.readLine(), QByteArray("EVQOFF1\n"));
        QVERIFY(!channel.sendText(value));
        QCOMPARE(text.count(), 0);
        channel.enable(true);
        QVERIFY(channel.sendText(value));
        QTRY_VERIFY(client.bytesAvailable() >= data.size() + 7);
        QCOMPARE(client.readAll(), QByteArray("EVQON1\n") + data);
        client.write(data);
        QTRY_COMPARE(text.count(), 1);
        QCOMPARE(text.first().first().toString(), value);
        channel.enable(false);
        client.write(data);
        QTest::qWait(60);
        QCOMPARE(text.count(), 1);
        client.disconnectFromHost();
        QTRY_VERIFY(!channel.ready());
        port = channel.listen();
        QVERIFY(port);
        channel.setPid(QCoreApplication::applicationPid() + 1);
        client.connectToHost(QHostAddress::LocalHost, port);
        QVERIFY(client.waitForConnected(1500));
        client.write("EVQHELLO1\n");
        QTRY_COMPARE(client.state(), QAbstractSocket::UnconnectedState);
        QVERIFY(!channel.ready());
    }
#endif

    void invalidProfileLeavesSessionStopped()
    {
        VmSession session;
        const VmProfile invalid;
        session.start(invalid);
        QCOMPARE(session.state(), VmSession::State::Error);
        QVERIFY(!session.isActive());
        QCOMPARE(session.pid(), 0);
        QVERIFY(!session.lastError().isEmpty());
    }

    void realVenusBackendBootsFirmware()
    {
        const QString path = qEnvironmentVariable("EASY_VULKAN_QEMU_TEST_VENUS_PROFILE");
        if (path.isEmpty())
            QSKIP("Set EASY_VULKAN_QEMU_TEST_VENUS_PROFILE to probe the local Venus runtime.");
        QString error;
        const auto profiles = VmProfileStore(path).load(&error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(profiles.size(), 1);
        auto profile = profiles.first();
        QVERIFY(profile.venusEnabled);
        const QTemporaryDir directory(QFileInfo(path).dir().filePath(QStringLiteral("venus-test-XXXXXX")));
        QVERIFY(directory.isValid());
        profile.baseImage.clear();
        profile.isoImage.clear();
        profile.seedImage.clear();
        profile.networkEnabled = false;
        profile.hostSshPort = 0;
        profile.diskImage = directory.filePath(QStringLiteral("scratch.qcow2"));
        const auto vars = directory.filePath(QStringLiteral("scratch-vars.fd"));
        QVERIFY(QFile::copy(profile.uefiVars, vars));
        QVERIFY(QFile::setPermissions(vars, QFile::ReadOwner | QFile::WriteOwner));
        profile.uefiVars = vars;
        QCOMPARE(QProcess::execute(vmImageTool(profile),
                                   {"create", "-f", "qcow2", profile.diskImage, "1G"}), 0);
        RuntimeCheck runtime;
        QSignalSpy done(&runtime, &RuntimeCheck::finished);
        runtime.start(profile);
        QVERIFY(done.wait(20000));
        const auto result = done.first().first().toJsonObject();
        QVERIFY2(result.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(result).toJson())));
        VmSession vm;
        vm.start(profile);
        QTRY_VERIFY_WITH_TIMEOUT(vm.canExecute(QStringLiteral("stop")) || vm.state() == VmSession::State::Error, 20000);
        QVERIFY2(vm.canExecute(QStringLiteral("stop")), qPrintable(vm.log()));
        QTRY_VERIFY(vm.consolePort() != 0);
        auto other = profile;
        other.diskImage = directory.filePath(QStringLiteral("second.qcow2"));
        QCOMPARE(QProcess::execute(vmImageTool(other), {"create", "-f", "qcow2", other.diskImage, "1G"}), 0);
        VmSession collision;
        collision.start(other);
        QVERIFY(collision.lastError().contains(QStringLiteral("VARS")));
        vm.setPaused(true);
        QTRY_COMPARE(vm.state(), VmSession::State::Paused);
        vm.forceStop();
        QTRY_COMPARE(vm.state(), VmSession::State::Stopped);
    }

    void realQemuMaintainsIndependentSessions()
    {
        if (!qEnvironmentVariableIsSet("EASY_VULKAN_QEMU_TEST_REAL")) {
            QSKIP("Set EASY_VULKAN_QEMU_TEST_REAL to exercise local QEMU instances.");
        }
        const QTemporaryDir directory;
        QVERIFY(directory.isValid());
        VmProfile first = makeVmProfile(QStringLiteral("会话 A"));
        first.accelerator = QStringLiteral("tcg");
        first.memoryMiB = 256;
        first.diskGiB = 1;
        first.networkEnabled = false;
        first.diskImage = directory.filePath(QStringLiteral("session-a.qcow2"));
        first.baseImage = directory.filePath(QStringLiteral("base.qcow2"));
        QCOMPARE(QProcess::execute(vmImageTool(first),
                                   {QStringLiteral("create"), QStringLiteral("-f"), QStringLiteral("qcow2"),
                                    first.baseImage, QStringLiteral("1G")}), 0);
        VmProfile second = first;
        second.name = QStringLiteral("会话 B");
        second.id = makeVmProfile(second.name).id;
        second.diskImage = directory.filePath(QStringLiteral("session-b.qcow2"));

        VmSession a;
        VmSession b;
        VmSession blocked;
        a.start(first);
        b.start(second);
        QTRY_VERIFY_WITH_TIMEOUT(a.canExecute(QStringLiteral("stop")), 12000);
        QTRY_VERIFY_WITH_TIMEOUT(b.canExecute(QStringLiteral("stop")), 12000);
        QTRY_VERIFY(a.consolePort() > 0);
        QTRY_VERIFY(b.consolePort() > 0);
        QVERIFY(a.pid() > 0);
        QVERIFY(b.pid() > 0);
        QVERIFY(a.pid() != b.pid());
        QVERIFY(a.consolePort() != b.consolePort());

        blocked.start(first);
        QCOMPARE(blocked.state(), VmSession::State::Error);
        QVERIFY(blocked.lastError().contains(QStringLiteral("磁盘正在")));

        a.setPaused(true);
        QTRY_COMPARE(a.state(), VmSession::State::Paused);
        QCOMPARE(b.state(), VmSession::State::Running);
        QVERIFY(a.log().contains(QStringLiteral("QMP STOP")));
        QVERIFY(!b.log().contains(QStringLiteral("QMP STOP")));
        QVERIFY(a.log().contains(first.diskImage));
        QVERIFY(!a.log().contains(second.diskImage));
        QVERIFY(b.log().contains(second.diskImage));
        a.setPaused(false);
        QTRY_COMPARE(a.state(), VmSession::State::Running);
        a.forceStop();
        b.forceStop();
        QTRY_COMPARE(a.state(), VmSession::State::Stopped);
        QTRY_COMPARE(b.state(), VmSession::State::Stopped);
        QVERIFY(a.log().contains(QStringLiteral("QEMU 退出，退出码")));
        QVERIFY(b.log().contains(QStringLiteral("QEMU 退出，退出码")));
        QVERIFY(QFile::exists(first.diskImage));
        QVERIFY(QFile::exists(second.diskImage));
        QVERIFY(QFile::exists(first.baseImage));

        a.start(first);
        QTRY_VERIFY_WITH_TIMEOUT(a.canExecute(QStringLiteral("stop")), 12000);
        a.forceStop();
        QTRY_COMPARE(a.state(), VmSession::State::Stopped);
    }
};

QTEST_GUILESS_MAIN(VmSessionTests)
#include "vm_session_tests.moc"
