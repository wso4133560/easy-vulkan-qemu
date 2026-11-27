#include "main_window.h"
#include "vm_console.h"
#include "vm_profile.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QProcess>
#include <QScopeGuard>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QToolButton>
#include <QtTest>

using namespace launcher;

class VmWorkbenchTests final : public QObject {
    Q_OBJECT

private slots:
    void profileSelectionChangesWorkspace()
    {
        const QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto previousStore = qgetenv("EASY_VULKAN_QEMU_PROFILE_STORE");
        const auto restore = qScopeGuard([previousStore] { qputenv("EASY_VULKAN_QEMU_PROFILE_STORE", previousStore); });
        const QString path = directory.filePath(QStringLiteral("library.json"));
        qputenv("EASY_VULKAN_QEMU_PROFILE_STORE", QFile::encodeName(path));
        auto ubuntu = makeVmProfile(QStringLiteral("Ubuntu Vulkan"));
        auto windows = makeVmProfile(QStringLiteral("Windows 11"));
        ubuntu.vulkanEnabled = true;
        QVERIFY(VmProfileStore(path).save({ubuntu, windows}));
        MainWindow window;
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto *list = window.findChild<QListWidget *>(QStringLiteral("vmLibrary"));
        auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("vmTabs"));
        auto *vulkan = window.findChild<QLabel *>(QStringLiteral("vmVulkanStatus"));
        QVERIFY(list && tabs && vulkan);
        QCOMPARE(list->count(), 2);
        list->setCurrentRow(0);
        QCOMPARE(vulkan->text(), QStringLiteral("未初始化"));
        list->setCurrentRow(1);
        QCOMPARE(vulkan->text(), QStringLiteral("未启用"));
        tabs->setCurrentIndex(1);
        QVERIFY(window.findChild<VmConsole *>(QStringLiteral("vmConsole")));
    }

    void ubuntuVulkanThroughWorkbench()
    {
        const QString source = qEnvironmentVariable("EASY_VULKAN_QEMU_TEST_UBUNTU_PROFILE");
        if (source.isEmpty()) {
            QSKIP("Set EASY_VULKAN_QEMU_TEST_UBUNTU_PROFILE to exercise the local Ubuntu guest.");
        }
        const QString evidence = qEnvironmentVariable("EASY_VULKAN_QEMU_TEST_EVIDENCE");
        QVERIFY(!evidence.isEmpty() && QDir().mkpath(evidence));
        const QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto previousStore = qgetenv("EASY_VULKAN_QEMU_PROFILE_STORE");
        const auto restore = qScopeGuard([previousStore] { qputenv("EASY_VULKAN_QEMU_PROFILE_STORE", previousStore); });
        const auto profiles = VmProfileStore(source).load();
        QVERIFY(!profiles.isEmpty());
        auto ubuntu = profiles.first();
        QVERIFY(ubuntu.vulkanEnabled && ubuntu.hostSshPort > 0);
        const QString guestDirectory = QFileInfo(ubuntu.diskImage).absolutePath();
        ubuntu.baseImage = ubuntu.diskImage;
        ubuntu.diskImage = directory.filePath(QStringLiteral("workbench-test.qcow2"));
        auto disposableProfiles = profiles;
        disposableProfiles[0] = ubuntu;
        const QString path = directory.filePath(QStringLiteral("library.json"));
        QVERIFY(VmProfileStore(path).save(disposableProfiles));
        qputenv("EASY_VULKAN_QEMU_PROFILE_STORE", QFile::encodeName(path));

        MainWindow window;
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.resize(1280, 820);
        window.show();
        auto *library = window.findChild<QListWidget *>(QStringLiteral("vmLibrary"));
        auto *start = window.findChild<QToolButton *>(QStringLiteral("startVmButton"));
        auto *pause = window.findChild<QToolButton *>(QStringLiteral("pauseVmButton"));
        auto *resume = window.findChild<QToolButton *>(QStringLiteral("resumeVmButton"));
        auto *shutdown = window.findChild<QToolButton *>(QStringLiteral("shutdownVmButton"));
        auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("vmTabs"));
        auto *console = window.findChild<VmConsole *>(QStringLiteral("vmConsole"));
        auto *vulkan = window.findChild<QLabel *>(QStringLiteral("vmVulkanStatus"));
        auto *log = window.findChild<QPlainTextEdit *>(QStringLiteral("sessionLog"));
        QVERIFY(library && start && pause && resume && shutdown && tabs && console && vulkan && log);
        library->setCurrentRow(0);
        QCOMPARE(library->currentItem()->text(), ubuntu.name);
        QVERIFY(start->isEnabled());
        start->click();
        tabs->setCurrentIndex(1);
        QTRY_VERIFY_WITH_TIMEOUT(console->isConnected(), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(vulkan->text().contains(QStringLiteral("已检测到")), 15000);

        QDir result(evidence);
        const QString login = QStringLiteral("ubuntu@127.0.0.1");
        const QStringList ssh{
            QStringLiteral("-o"), QStringLiteral("BatchMode=yes"),
            QStringLiteral("-o"), QStringLiteral("ConnectTimeout=3"),
            QStringLiteral("-o"), QStringLiteral("StrictHostKeyChecking=yes"),
            QStringLiteral("-o"), QStringLiteral("UserKnownHostsFile=%1/.ssh/known_hosts").arg(guestDirectory),
            QStringLiteral("-i"), guestDirectory + QStringLiteral("/.ssh/guest_ed25519"),
            QStringLiteral("-p"), QString::number(ubuntu.hostSshPort), login,
            QStringLiteral("cd ~ && VK_DRIVER_FILES=/usr/share/vulkan/icd.d/gfxstream_vk_icd.json "
                           "./vk-readback vk-readback.spv 0"),
        };
        QElapsedTimer timer;
        timer.start();
        QByteArray guestOutput;
        while (timer.elapsed() < 45000) {
            QProcess probe;
            probe.start(QStringLiteral("ssh.exe"), ssh);
            if (!probe.waitForFinished(7000)) {
                probe.kill();
                probe.waitForFinished(2000);
            }
            guestOutput = probe.readAllStandardOutput() + probe.readAllStandardError();
            if (probe.exitStatus() == QProcess::NormalExit && probe.exitCode() == 0
                && guestOutput.contains("PASS words=262144")) {
                break;
            }
            QTest::qWait(800);
        }
        QVERIFY2(guestOutput.contains("PASS words=262144"), guestOutput.constData());
        QVERIFY(guestOutput.contains("AMD Radeon 780M Graphics"));
        QFile proof(result.filePath(QStringLiteral("workbench-ubuntu-vulkan.log")));
        QVERIFY(proof.open(QIODevice::WriteOnly));
        proof.write(guestOutput);
        proof.close();

        QTest::qWait(800);
        QVERIFY(window.grab().save(result.filePath(QStringLiteral("workbench-ubuntu-console.png"))));
        tabs->setCurrentIndex(0);
        QTest::qWait(120);
        QVERIFY(window.grab().save(result.filePath(QStringLiteral("workbench-ubuntu-overview.png"))));
        QVERIFY(pause->isEnabled());
        pause->click();
        QTRY_VERIFY(resume->isEnabled());
        resume->click();
        QTRY_VERIFY(pause->isEnabled());
        pause->click();
        QTRY_VERIFY(resume->isEnabled());
        QVERIFY(shutdown->isEnabled());
        shutdown->click();
        QTRY_VERIFY_WITH_TIMEOUT(start->isEnabled(), 25000);
        QVERIFY(!console->isConnected());
        QVERIFY(log->toPlainText().contains(QStringLiteral("QMP SHUTDOWN guest-shutdown")));
        QFile session(result.filePath(QStringLiteral("workbench-ubuntu-session.log")));
        QVERIFY(session.open(QIODevice::WriteOnly));
        session.write(log->toPlainText().toUtf8());
    }
};

QTEST_MAIN(VmWorkbenchTests)
#include "vm_workbench_tests.moc"
