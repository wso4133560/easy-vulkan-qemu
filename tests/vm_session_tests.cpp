#include "vm_session.h"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace launcher;

class VmSessionTests final : public QObject {
    Q_OBJECT

private slots:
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
