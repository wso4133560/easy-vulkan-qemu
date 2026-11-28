#include "runtime_check.h"
#include "vm_profile.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <cstdio>

using namespace launcher;

namespace {

bool writeFile(const QString &path, const QByteArray &data)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

// The test executable doubles as the two QEMU tools. Any call that could open
// a guest disk, or anything other than the four read-only queries, fails.
int runTool(const QString &program, const QStringList &args)
{
    QString query;
    QByteArray reply;
    if (args == QStringList{QStringLiteral("--version")}) {
        if (program == QStringLiteral("qemu-img.exe")) {
            query = QStringLiteral("image-version");
            reply = "qemu-img version 11.1.50 (build-a)\n";
        } else {
            query = QStringLiteral("system-version");
            reply = "QEMU emulator version 11.1.50 (build-a)\n";
        }
    } else if (program == QStringLiteral("qemu-system-x86_64.exe")
               && args == QStringList{QStringLiteral("-accel"), QStringLiteral("help")}) {
        query = QStringLiteral("accelerators");
        reply = "Accelerators supported in QEMU binary:\ntcg\nwhpx\n";
    } else if (program == QStringLiteral("qemu-system-x86_64.exe")
               && args == QStringList{QStringLiteral("-device"), QStringLiteral("virtio-gpu-rutabaga-pci,help")}) {
        query = QStringLiteral("device");
        reply = "virtio-gpu-rutabaga-pci options:\n  gfxstream-vulkan=<bool> - on/off (default: off)\n";
    } else {
        return 64;
    }

    const QDir directory(QCoreApplication::applicationDirPath());
    const QString control = directory.filePath(query);
    writeFile(control + QStringLiteral(".started"), {});
    while (QFileInfo::exists(control + QStringLiteral(".pause"))) {
        QThread::msleep(10);
    }
    if (QFileInfo::exists(control + QStringLiteral(".reply"))) {
        reply = readFile(control + QStringLiteral(".reply"));
    }
    std::fwrite(reply.constData(), 1, size_t(reply.size()), stdout);
    writeFile(control + QStringLiteral(".completed"), {});
    return QFileInfo::exists(control + QStringLiteral(".fail")) ? 7 : 0;
}

VmProfile profileFor(const QTemporaryDir &directory)
{
    VmProfile profile;
    profile.name = QStringLiteral("运行环境测试");
    profile.qemuDirectory = directory.path();
    profile.accelerator = QStringLiteral("tcg");
    profile.vulkanEnabled = true;
    profile.isoImage = directory.filePath(QStringLiteral("installer.iso"));
    profile.diskImage = directory.filePath(QStringLiteral("new.qcow2"));
    return profile;
}

bool prepareTools(const QTemporaryDir &directory, const VmProfile &profile)
{
    const QString executable = QCoreApplication::applicationFilePath();
    return directory.isValid() && writeFile(profile.isoImage, "installation media")
           && QFile::copy(executable, vmQemuBinary(profile))
           && QFile::copy(executable, vmImageTool(profile));
}

QJsonObject runCheck(const VmProfile &profile)
{
    RuntimeCheck check;
    QSignalSpy done(&check, &RuntimeCheck::finished);
    check.start(profile);
    if (!done.wait(20000)) {
        return {};
    }
    return done.first().first().toJsonObject();
}

QString details(const QJsonObject &result, bool passed)
{
    QStringList lines;
    for (const auto check : result.value(QStringLiteral("checks")).toArray()) {
        const auto entry = check.toObject();
        if (entry.value(QStringLiteral("ok")).toBool() == passed) {
            lines << entry.value(QStringLiteral("detail")).toString();
        }
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace

class RuntimeCheckTests final : public QObject {
    Q_OBJECT

private slots:
    void reportsMissingToolsAndMedia()
    {
        const QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto profile = profileFor(directory);
        const auto result = runCheck(profile);
        QCOMPARE(result.value(QStringLiteral("ok")), QJsonValue(false));
        const QString failed = details(result, false);
        QVERIFY(failed.contains(QStringLiteral("qemu-system-x86_64.exe")));
        QVERIFY(failed.contains(QStringLiteral("qemu-img.exe")));
        QVERIFY(failed.contains(QStringLiteral("ISO")));
        QVERIFY(!QFileInfo::exists(profile.diskImage));
    }

    void checksMatchingToolsAndSelectedCapabilities()
    {
        const QTemporaryDir directory;
        const auto profile = profileFor(directory);
        QVERIFY(prepareTools(directory, profile));
        RuntimeCheck check;
        QSignalSpy done(&check, &RuntimeCheck::finished);
        check.start(profile);
        QVERIFY(check.running());
        QVERIFY(done.isEmpty());
        QVERIFY(done.wait(10000));
        QVERIFY(!check.running());
        QCOMPARE(done.size(), 1);
        const auto result = done.first().first().toJsonObject();
        QVERIFY2(result.value(QStringLiteral("ok")).toBool(), qPrintable(details(result, false)));
        QVERIFY(!result.value(QStringLiteral("summary")).toString().isEmpty());
        const auto checkedAt = result.value(QStringLiteral("checkedAt")).toString();
        QVERIFY(QDateTime::fromString(checkedAt, Qt::ISODate).isValid());
        QVERIFY(checkedAt.endsWith(QLatin1Char('Z')));
        const QString passed = details(result, true);
        QVERIFY(passed.contains(QStringLiteral("11.1.50")));
        QVERIFY(passed.contains(QStringLiteral("tcg"), Qt::CaseInsensitive));
        QVERIFY(passed.contains(QStringLiteral("gfxstream-vulkan")));
        for (const auto item : result.value(QStringLiteral("checks")).toArray()) {
            const auto entry = item.toObject();
            QVERIFY(!entry.value(QStringLiteral("name")).toString().isEmpty());
            QCOMPARE(entry.value(QStringLiteral("ok")), QJsonValue(true));
            QVERIFY(!entry.value(QStringLiteral("detail")).toString().isEmpty());
        }
        QVERIFY(!QFileInfo::exists(profile.diskImage));
        QCOMPARE(readFile(profile.isoImage), QByteArray("installation media"));
    }

    void rejectsMisleadingOutputs_data()
    {
        QTest::addColumn<QString>("query");
        QTest::addColumn<QByteArray>("reply");
        QTest::addColumn<QString>("expectedDetail");
        QTest::newRow("different-release") << QStringLiteral("image-version")
            << QByteArray("qemu-img version 11.0.0 (build-a)\n") << QStringLiteral("11.0.0");
        QTest::newRow("same-release-different-build") << QStringLiteral("image-version")
            << QByteArray("qemu-img version 11.1.50 (build-b)\n") << QStringLiteral("build-b");
        QTest::newRow("wrong-version-banner") << QStringLiteral("image-version")
            << QByteArray("QEMU emulator version 11.1.50 (build-a)\n") << QStringLiteral("qemu-img");
        QTest::newRow("backend-only-mentioned") << QStringLiteral("accelerators")
            << QByteArray("Accelerators supported in QEMU binary:\ntcg-other\nwarning: tcg unavailable\n")
            << QStringLiteral("TCG");
        QTest::newRow("option-only-mentioned") << QStringLiteral("device")
            << QByteArray("virtio-gpu-rutabaga-pci options:\n  x-gfxstream-vulkan=<bool>\n"
                          "  blob=<bool> - replaces gfxstream-vulkan\n")
            << QStringLiteral("gfxstream-vulkan");
        QTest::newRow("property-on-another-device") << QStringLiteral("device")
            << QByteArray("virtio-gpu-rutabaga-pci options:\n  blob=<bool>\n"
                          "virtio-vga-rutabaga options:\n  gfxstream-vulkan=<bool>\n")
            << QStringLiteral("gfxstream-vulkan");
    }

    void rejectsMisleadingOutputs()
    {
        QFETCH(QString, query);
        QFETCH(QByteArray, reply);
        QFETCH(QString, expectedDetail);
        const QTemporaryDir directory;
        const auto profile = profileFor(directory);
        QVERIFY(prepareTools(directory, profile));
        QVERIFY(writeFile(directory.filePath(query + QStringLiteral(".reply")), reply));
        const auto result = runCheck(profile);
        QCOMPARE(result.value(QStringLiteral("ok")), QJsonValue(false));
        QVERIFY2(details(result, false).contains(expectedDetail, Qt::CaseInsensitive),
                 qPrintable(details(result, false)));
    }

    void reportsChildExitEvenWithValidOutput()
    {
        const QTemporaryDir directory;
        const auto profile = profileFor(directory);
        QVERIFY(prepareTools(directory, profile));
        QVERIFY(writeFile(directory.filePath(QStringLiteral("device.fail")), {}));
        const auto result = runCheck(profile);
        QCOMPARE(result.value(QStringLiteral("ok")), QJsonValue(false));
        QVERIFY(details(result, false).contains(QLatin1Char('7')));
    }

    void reportsAnUnlaunchableTool()
    {
        const QTemporaryDir directory;
        const auto profile = profileFor(directory);
        QVERIFY(prepareTools(directory, profile));
        QVERIFY(QFile::remove(vmImageTool(profile)));
        QVERIFY(writeFile(vmImageTool(profile), "invalid executable"));
        const auto result = runCheck(profile);
        QCOMPARE(result.value(QStringLiteral("ok")), QJsonValue(false));
        QVERIFY(details(result, false).contains(QStringLiteral("qemu-img.exe")));
        QVERIFY(details(result, true).contains(QStringLiteral("gfxstream-vulkan")));
    }

    void executesOnlySelectedProbes()
    {
        const QTemporaryDir directory;
        auto profile = profileFor(directory);
        QVERIFY(prepareTools(directory, profile));
        profile.vulkanEnabled = false;
        profile.accelerator = QStringLiteral("whpx");
        const auto result = runCheck(profile);
        const auto checks = result.value(QStringLiteral("checks")).toArray();
        bool foundWindowsHypervisor = false;
        for (const auto value : checks) {
            const auto entry = value.toObject();
            if (entry.value(QStringLiteral("name")).toString().contains(QStringLiteral("Windows"))) {
                foundWindowsHypervisor = true;
                QVERIFY(!entry.value(QStringLiteral("detail")).toString().isEmpty());
                QCOMPARE(result.value(QStringLiteral("ok")), entry.value(QStringLiteral("ok")));
            }
        }
        QVERIFY(foundWindowsHypervisor);
        QVERIFY(!QFileInfo::exists(directory.filePath(QStringLiteral("device.started"))));
    }

    void cancelsActiveQueryAndDropsOldResults_data()
    {
        QTest::addColumn<bool>("explicitCancel");
        QTest::newRow("cancel-then-start") << true;
        QTest::newRow("replace-active-check") << false;
    }

    void cancelsActiveQueryAndDropsOldResults()
    {
        QFETCH(bool, explicitCancel);
        const QTemporaryDir first;
        const QTemporaryDir second;
        const auto one = profileFor(first);
        const auto two = profileFor(second);
        QVERIFY(prepareTools(first, one));
        QVERIFY(prepareTools(second, two));
        const QString pause = first.filePath(QStringLiteral("system-version.pause"));
        QVERIFY(writeFile(pause, {}));
        RuntimeCheck check;
        QSignalSpy done(&check, &RuntimeCheck::finished);
        check.start(one);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(first.filePath(QStringLiteral("system-version.started"))), 5000);
        if (explicitCancel) {
            check.cancel();
            QVERIFY(!check.running());
        }
        check.start(two);
        QVERIFY(done.wait(10000));
        QVERIFY(done.first().first().toJsonObject().value(QStringLiteral("ok")).toBool());
        QTest::qWait(100);
        QVERIFY(QFile::remove(pause));
        QTest::qWait(100);
        QVERIFY(!QFileInfo::exists(first.filePath(QStringLiteral("system-version.completed"))));
        QVERIFY(!QFileInfo::exists(first.filePath(QStringLiteral("image-version.started"))));
        QCOMPARE(done.size(), 1);
    }

    void timesOutAnUnresponsiveChild()
    {
        const QTemporaryDir directory;
        const auto profile = profileFor(directory);
        QVERIFY(prepareTools(directory, profile));
        QVERIFY(writeFile(directory.filePath(QStringLiteral("device.pause")), {}));
        const auto result = runCheck(profile);
        QCOMPARE(result.value(QStringLiteral("ok")), QJsonValue(false));
        QVERIFY(details(result, false).contains(QStringLiteral("超时")));
        QVERIFY(!QFileInfo::exists(directory.filePath(QStringLiteral("device.completed"))));
    }
};

int main(int argc, char **argv)
{
    QCoreApplication application(argc, argv);
    const QString program = QFileInfo(application.applicationFilePath()).fileName();
    if (program == QStringLiteral("qemu-img.exe") || program == QStringLiteral("qemu-system-x86_64.exe")) {
        return runTool(program, application.arguments().mid(1));
    }
    RuntimeCheckTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "runtime_check_tests.moc"
