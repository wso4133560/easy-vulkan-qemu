#include "vulkan_guest_probe.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <cstdio>
#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#endif

using namespace launcher;

namespace {

const QByteArray deviceLine =
    "device=Virtio-GPU GFXStream (AMD Radeon 780M Graphics) vendor=0x1002 device_id=0x15bf type=1 api=1.4.357\n";
const QByteArray dispatchLine = "dispatch_start groups=4096 local_size=64 rounds=256 seconds=6\n";
const QByteArray passLine =
    "PASS words=262144 dispatches=21139 seconds=6.002 final_seed=750db213 checksum=0001ff72978d7e24\n";
const QByteArray completeOutput = deviceLine + dispatchLine + passLine;

bool writeFile(const QString &path, const QByteArray &bytes = {})
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

QJsonObject reply(const QByteArray &out = {}, const QByteArray &err = {}, int exitCode = 0)
{
    return {{"out", QString::fromUtf8(out)}, {"err", QString::fromUtf8(err)}, {"code", exitCode}};
}

void sendBytes(FILE *stream, const QByteArray &bytes)
{
    std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stream);
    std::fflush(stream);
}

bool waitForFile(const QString &path)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (!QFile::exists(path) && elapsed.elapsed() < 5000) {
        QThread::msleep(10);
    }
    return QFile::exists(path);
}

// The external process stands in for SSH/Ubuntu. Pipes, argv, exit and cancellation
// all go through QProcess exactly as they do in the workbench.
int serveGuest(const QStringList &arguments, const QDir &dir)
{
#ifdef Q_OS_WIN
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
    const QString historyPath = dir.filePath("invocations");
    const int index = int(readFile(historyPath).count('\n'));
    QFile history(historyPath);
    if (!history.open(QIODevice::WriteOnly | QIODevice::Append)) {
        return 91;
    }
    history.write(QJsonDocument(QJsonArray::fromStringList(arguments)).toJson(QJsonDocument::Compact) + '\n');
    history.close();

    const QJsonArray plan = QJsonDocument::fromJson(readFile(dir.filePath("plan.json"))).array();
    if (index >= plan.size()) {
        return 92;
    }
    const auto step = plan.at(index).toObject();
    if (step.value("split").toBool()) {
        sendBytes(stdout, deviceLine + dispatchLine.chopped(1));
        if (!writeFile(dir.filePath("partial")) || !waitForFile(dir.filePath("newline"))) {
            return 93;
        }
        sendBytes(stdout, "\r\n");
        if (!waitForFile(dir.filePath("finish"))) {
            return 94;
        }
    }
    sendBytes(stdout, step.value("out").toString().toUtf8());
    sendBytes(stderr, step.value("err").toString().toUtf8());
    return step.value("code").toInt();
}

} // namespace

class VulkanGuestProbeTests final : public QObject {
    Q_OBJECT

private:
    QTemporaryDir m_dir{QDir::tempPath() + "/Vulkan test with spaces-XXXXXX"};
    QString identityPath() const { return m_dir.filePath("guest identity"); }
    QString hostsPath() const { return m_dir.filePath("pinned hosts"); }
    void setPlan(const QJsonArray &plan)
    {
        QVERIFY(writeFile(m_dir.filePath("plan.json"), QJsonDocument(plan).toJson()));
    }
    void start(VulkanGuestProbe &probe)
    {
        probe.start(QCoreApplication::applicationFilePath(), "ubuntu", 22342, identityPath(), hostsPath());
    }
    int attempts() const { return int(readFile(m_dir.filePath("invocations")).count('\n')); }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        QVERIFY(writeFile(identityPath(), "test identity placeholder"));
        QVERIFY(writeFile(hostsPath(), "test known-hosts placeholder"));
        qputenv("EASY_VULKAN_TEST_SSH_DIR", m_dir.path().toUtf8());
    }

    void init()
    {
        for (const QString &name : {"invocations", "partial", "newline", "finish"}) {
            QFile::remove(m_dir.filePath(name));
        }
    }

    void streamsDispatchBeforeExitAndVerifiesReadback()
    {
        auto split = reply(passLine);
        split.insert("split", true);
        setPlan({split});
        VulkanGuestProbe probe;
        QSignalSpy dispatch(&probe, &VulkanGuestProbe::dispatchStarted);
        QSignalSpy done(&probe, &VulkanGuestProbe::finished);
        start(probe);
        QVERIFY(probe.running());
        QTRY_VERIFY(QFile::exists(m_dir.filePath("partial")));
        QCOMPARE(dispatch.count(), 0);
        QVERIFY(writeFile(m_dir.filePath("newline")));
        QTRY_COMPARE(dispatch.count(), 1);
        QCOMPARE(done.count(), 0);
        QVERIFY(writeFile(m_dir.filePath("finish")));
        QTRY_COMPARE(done.count(), 1);
        const QJsonObject result = done.first().first().toJsonObject();
        QVERIFY2(result.value("verified").toBool(), qPrintable(result.value("error").toString()));
        QCOMPARE(result.value("device").toString(), "Virtio-GPU GFXStream (AMD Radeon 780M Graphics)");
        QCOMPARE(result.value("words").toInt(), 262144);
        QCOMPARE(result.value("dispatches").toInt(), 21139);
        QCOMPARE(result.value("checksum").toString(), "0001ff72978d7e24");
        QCOMPARE(result.value("elapsedSeconds").toDouble(), 6.002);
        QCOMPARE(result.value("icd").toString(), "/usr/share/vulkan/icd.d/gfxstream_vk_icd.json");
        for (const auto *field : {"startedAt", "dispatchStartedAt", "finishedAt"}) {
            QVERIFY(QDateTime::fromString(result.value(field).toString(), Qt::ISODateWithMs).isValid());
        }
        QVERIFY(!probe.running());
        QCOMPARE(dispatch.count(), 1);
    }

    void launchesSshWithPinnedFilesAndFixedLocalDestination_data()
    {
        QTest::addColumn<QString>("ssh");
        QTest::addColumn<bool>("spaces");
        QStringList clients{QStandardPaths::findExecutable("ssh")};
#ifdef Q_OS_WIN
        auto dirs = qEnvironmentVariable("PATH").split(QDir::listSeparator(), Qt::SkipEmptyParts);
        dirs.append(qEnvironmentVariable("SystemRoot") + "/System32/OpenSSH");
        for (const QString &dir : dirs) {
            const auto exe = QStandardPaths::findExecutable("ssh.exe", {dir});
            if (!exe.isEmpty() && !clients.contains(exe, Qt::CaseInsensitive)) {
                clients.append(exe);
            }
        }
#endif
        for (const QString &client : clients) {
            QTest::newRow(qPrintable(client + "-ordinary-path")) << client << false;
            QTest::newRow(qPrintable(client + "-spaces")) << client << true;
        }
    }

    void launchesSshWithPinnedFilesAndFixedLocalDestination()
    {
        QFETCH(QString, ssh);
        QFETCH(bool, spaces);
        if (ssh.isEmpty()) {
            QSKIP("OpenSSH is required to inspect the effective client configuration.");
        }
        QTemporaryDir credentials(QDir::tempPath() + "/VulkanProbe-XXXXXX");
        QVERIFY(credentials.isValid());
        const auto identity = credentials.filePath(spaces ? "user's identity" : "identity");
        const auto hosts = credentials.filePath(spaces ? "pinned hosts" : "known_hosts");
        QVERIFY(writeFile(identity, "test identity placeholder"));
        QVERIFY(writeFile(hosts, "test known-hosts placeholder"));
        setPlan({reply(completeOutput)});
        VulkanGuestProbe probe;
        QSignalSpy done(&probe, &VulkanGuestProbe::finished);
        probe.start(QCoreApplication::applicationFilePath(), "ubuntu", 22342, identity, hosts);
        QTRY_COMPARE(done.count(), 1);
        auto argv = QJsonDocument::fromJson(readFile(m_dir.filePath("invocations")).trimmed()).array().toVariantList();
        QStringList args;
        for (const auto &arg : argv) {
            args << arg.toString();
        }
        QVERIFY(!args.isEmpty());
        QVERIFY(args.last().contains("VK_DRIVER_FILES=/usr/share/vulkan/icd.d/gfxstream_vk_icd.json"));
        QVERIFY(args.last().contains("vk-readback.spv"));
        QVERIFY(args.last().endsWith(" 6"));
        QVERIFY(args.contains("none") && args.indexOf("-F") == args.indexOf("none") - 1);
        QProcess client;
        client.start(ssh, QStringList{"-G"} + args);
        QVERIFY(client.waitForFinished(5000));
        QVERIFY2(client.exitCode() == 0, client.readAllStandardError().constData());
        const auto options = client.readAllStandardOutput().replace("\r\n", "\n").split('\n');
        for (const auto &line : {"hostname 127.0.0.1", "port 22342", "user ubuntu", "batchmode yes",
                                 "identitiesonly yes", "identityagent none", "globalknownhostsfile none",
                                 "clearallforwardings yes", "forwardagent no", "forwardx11 no",
                                 "preferredauthentications publickey", "updatehostkeys false"}) {
            QVERIFY2(options.contains(line), line);
        }
        QVERIFY(options.contains("stricthostkeychecking true") || options.contains("stricthostkeychecking yes"));
        QVERIFY(options.contains("identityfile " + identity.toUtf8()));
        QVERIFY(options.contains("userknownhostsfile " + hosts.toUtf8()));
        QCOMPARE(std::count_if(options.begin(), options.end(), [](const auto &line) {
            return line.startsWith("identityfile ");
        }), 1);
    }

    void failsOnInvalidEvidence_data()
    {
        QTest::addColumn<QByteArray>("out");
        QTest::addColumn<QByteArray>("err");
        QTest::addColumn<int>("code");
        QTest::newRow("cpu-device-type") << QByteArray(completeOutput).replace("type=1", "type=4") << QByteArray{} << 0;
        QTest::newRow("software-behind-gfxstream") << QByteArray(completeOutput).replace("AMD Radeon 780M Graphics", "llvmpipe (LLVM 21.1.8)") << QByteArray{} << 0;
        QTest::newRow("another-driver") << QByteArray(completeOutput).replace("GFXStream", "OtherICD") << QByteArray{} << 0;
        QTest::newRow("empty-host-device") << QByteArray(completeOutput).replace("AMD Radeon 780M Graphics", " ") << QByteArray{} << 0;
        QTest::newRow("missing-device") << dispatchLine + passLine << QByteArray{} << 0;
        QTest::newRow("missing-dispatch") << deviceLine + passLine << QByteArray{} << 0;
        QTest::newRow("reordered") << passLine + deviceLine + dispatchLine << QByteArray{} << 0;
        QTest::newRow("duplicate") << completeOutput + passLine << QByteArray{} << 0;
        QTest::newRow("truncated") << completeOutput.chopped(1) << QByteArray{} << 0;
        QTest::newRow("short-dispatch") << QByteArray(completeOutput).replace("rounds=256 seconds=6", "rounds=256 seconds=0") << QByteArray{} << 0;
        QTest::newRow("short-buffer") << QByteArray(completeOutput).replace("words=262144", "words=1") << QByteArray{} << 0;
        QTest::newRow("wrong-seed") << QByteArray(completeOutput).replace("750db213", "aaaaaaaa") << QByteArray{} << 0;
        QTest::newRow("short-elapsed") << QByteArray(completeOutput).replace("seconds=6.002", "seconds=0.002") << QByteArray{} << 0;
        QTest::newRow("corrupted-checksum") << QByteArray(completeOutput).replace("0001ff72978d7e24", "0000000000000000") << QByteArray{} << 0;
        QTest::newRow("stderr-only") << QByteArray{} << completeOutput << 0;
        QTest::newRow("giant-line-with-marker-suffix") << deviceLine + QByteArray(80000, 'x') + dispatchLine + passLine << QByteArray{} << 0;
        QTest::newRow("nonzero-exit-after-PASS") << completeOutput << QByteArray{} << 1;
        QTest::newRow("disconnect-after-dispatch") << deviceLine + dispatchLine << QByteArray("Connection reset by peer\n") << 255;
        QTest::newRow("not-a-connect-stage-error") << QByteArray{} << QByteArray("remote program: ssh: connect to host 127.0.0.1 port 22342: Connection refused\n") << 255;
        QTest::newRow("unpaired-handshake-error") << QByteArray{} << QByteArray("kex_exchange_identification: read: Software caused connection abort\n") << 255;
    }

    void failsOnInvalidEvidence()
    {
        QFETCH(QByteArray, out);
        QFETCH(QByteArray, err);
        QFETCH(int, code);
        setPlan({reply(out, err, code), reply(completeOutput)});
        VulkanGuestProbe probe;
        QSignalSpy done(&probe, &VulkanGuestProbe::finished);
        start(probe);
        QTRY_COMPARE(done.count(), 1);
        const auto result = done.first().first().toJsonObject();
        QCOMPARE(result.value("verified"), false);
        QVERIFY(!result.value("error").toString().isEmpty());
        QCOMPARE(attempts(), 1);
    }

    void retriesBootConnectionFailure_data()
    {
        QTest::addColumn<QByteArray>("diagnostic");
        QTest::newRow("connect-refused") << QByteArray("ssh: connect to host 127.0.0.1 port 22342: Connection refused\n");
        QTest::newRow("windows-banner-refused") << QByteArray("banner exchange: Connection to UNKNOWN port -1: Connection refused\r\n");
        QTest::newRow("banner-timeout") << QByteArray("Connection timed out during banner exchange\r\nConnection to 127.0.0.1 port 22342 timed out\r\n");
        QTest::newRow("windows-early-kex") << QByteArray("kex_exchange_identification: read: Unknown error\r\nbanner exchange: Connection to 127.0.0.1 port 22342: Unknown error\r\n");
        QTest::newRow("msys-early-kex") << QByteArray("kex_exchange_identification: read: Software caused connection abort\r\nbanner exchange: Connection to 127.0.0.1 port 22342: Software caused connection abort\r\n");
    }

    void retriesBootConnectionFailure()
    {
        QFETCH(QByteArray, diagnostic);
        setPlan({reply({}, diagnostic, 255), reply(completeOutput)});
        VulkanGuestProbe probe;
        QSignalSpy done(&probe, &VulkanGuestProbe::finished);
        QSignalSpy dispatch(&probe, &VulkanGuestProbe::dispatchStarted);
        start(probe);
        QTRY_COMPARE_WITH_TIMEOUT(done.count(), 1, 10000);
        QVERIFY(done.first().first().toJsonObject().value("verified").toBool());
        QCOMPARE(attempts(), 2);
        QCOMPARE(dispatch.count(), 1);
    }

    void authenticationFailureKeepsDiagnosticsPrivate()
    {
        const auto diagnostic = "Host key verification failed. " + hostsPath().toUtf8() + " " +
                                identityPath().toUtf8() + " PRIVATE-TEST-MARKER\n";
        setPlan({reply({}, diagnostic, 255), reply(completeOutput)});
        VulkanGuestProbe probe;
        QSignalSpy done(&probe, &VulkanGuestProbe::finished);
        start(probe);
        QTRY_COMPARE(done.count(), 1);
        const auto result = done.first().first().toJsonObject();
        QCOMPARE(result.value("verified"), false);
        QVERIFY(!result.value("error").toString().isEmpty());
        const auto json = QJsonDocument(result).toJson();
        QVERIFY(!json.contains("PRIVATE-TEST-MARKER"));
        QVERIFY(!json.contains(m_dir.path().toUtf8()));
        QCOMPARE(attempts(), 1);
    }

    void refusesInvalidConnectionSettings()
    {
        VulkanGuestProbe probe;
        QSignalSpy done(&probe, &VulkanGuestProbe::finished);
        const auto exe = QCoreApplication::applicationFilePath();
        probe.start(exe, "-oProxyCommand=x", 22342, identityPath(), hostsPath());
        QTRY_COMPARE(done.count(), 1);
        probe.start(exe, "ubuntu", 65536, identityPath(), hostsPath());
        QTRY_COMPARE(done.count(), 2);
        probe.start(exe, "ubuntu", 22342, identityPath(), m_dir.filePath("missing"));
        QTRY_COMPARE(done.count(), 3);
        for (const auto &call : done) {
            QCOMPARE(call.first().toJsonObject().value("verified"), false);
        }
        QCOMPARE(attempts(), 0);
    }

    void cancellationStopsChildAndAllowsImmediateReuse()
    {
        auto split = reply(passLine);
        split.insert("split", true);
        setPlan({split, reply(completeOutput)});
        VulkanGuestProbe probe;
        QSignalSpy done(&probe, &VulkanGuestProbe::finished);
        QSignalSpy dispatch(&probe, &VulkanGuestProbe::dispatchStarted);
        start(probe);
        QTRY_VERIFY(QFile::exists(m_dir.filePath("partial")));
        probe.cancel();
        probe.cancel();
        QTRY_COMPARE(done.count(), 1);
        QCOMPARE(done.first().first().toJsonObject().value("verified"), false);
        QVERIFY(!probe.running());
        start(probe);
        QTRY_COMPARE(done.count(), 2);
        QVERIFY(done.last().first().toJsonObject().value("verified").toBool());
        QCOMPARE(dispatch.count(), 1);
        QCOMPARE(attempts(), 2);
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const auto args = app.arguments().mid(1);
    if (args.contains("-o") && qEnvironmentVariableIsSet("EASY_VULKAN_TEST_SSH_DIR")) {
        return serveGuest(args, QDir(qEnvironmentVariable("EASY_VULKAN_TEST_SSH_DIR")));
    }
    VulkanGuestProbeTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "vulkan_guest_probe_tests.moc"
