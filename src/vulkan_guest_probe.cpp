#include "vulkan_guest_probe.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QRegularExpression>

namespace launcher {
namespace {

const QString gfxstreamIcd = QStringLiteral("/usr/share/vulkan/icd.d/gfxstream_vk_icd.json");
constexpr int diagnosticLimit = 8192;
constexpr int lineLimit = 2048;
constexpr quint32 initialSeed = 0x750d5f81;
constexpr quint32 wordCount = 262144;

QString timestamp()
{
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

QString sshFileOption(const QString &name, const QString &path)
{
    const QFileInfo file(path);
    if (path.isEmpty() || !file.isFile() || !file.isReadable()) {
        return {};
    }
    QString absolute = QDir::fromNativeSeparators(file.absoluteFilePath());
    static const QRegularExpression control(QStringLiteral("[\\x00-\\x1f\\x7f]"));
    // OpenSSH expands ${...} after parsing the option. A filename must remain literal.
    if (absolute.contains(control) || absolute.contains(QStringLiteral("${"))) {
        return {};
    }
    absolute.replace('%', QStringLiteral("%%"));
    absolute.replace('\\', QStringLiteral("\\\\"));
    absolute.replace('"', QStringLiteral("\\\""));
    // The space is OpenSSH's keyword/value separator. It also makes QProcess quote
    // this entire argv element on Windows, including when the pathname has no spaces.
    // Both native OpenSSH and the MSYS runtime then preserve the inner path quotes.
    return name + QStringLiteral(" \"") + absolute + QLatin1Char('"');
}

bool connectionStillBooting(const QByteArray &diagnostic)
{
    const auto lines = diagnostic.toLower().replace("\r", "").trimmed().split('\n');
    const auto &first = lines.constFirst();
    if (first == "connection timed out during banner exchange") {
        return true;
    }
    static const QRegularExpression stage(QStringLiteral(
        R"(^(?:ssh: connect to host 127\.0\.0\.1 port [0-9]+|banner exchange: connection to )"
        R"((?:127\.0\.0\.1 port [0-9]+|unknown port -1)|(?:kex|ssh)_exchange_identification): (?:read: )?(.+)$)"));
    static const QList<QByteArray> transientReasons{
        "connection refused", "connection reset", "connection reset by peer",
        "connection closed by remote host", "connection timed out", "operation timed out",
        "timed out", "broken pipe", "network is unreachable", "no route to host"
    };
    const auto match = stage.match(QString::fromLatin1(first));
    const auto reason = match.captured(1);
    // Windows and MSYS label the same early Winsock disconnect differently.
    // Both confirm the loopback banner exchange and the error again on line two.
    if (reason == QStringLiteral("unknown error") || reason == QStringLiteral("software caused connection abort")) {
        static const QRegularExpression localBanner(QStringLiteral(
            R"(^banner exchange: connection to 127\.0\.0\.1 port [0-9]+: (.+)$)"));
        return first.startsWith("kex_exchange_identification: read: ") && lines.size() > 1
            && localBanner.match(QString::fromLatin1(lines.at(1))).captured(1) == reason;
    }
    return match.hasMatch() && transientReasons.contains(reason.toLatin1());
}

QString commandFailure(const QByteArray &diagnostic, int code)
{
    const QByteArray lower = diagnostic.toLower();
    if (lower.contains("host key verification failed") || lower.contains("host identification has changed")
        || lower.contains("host key is known")) {
        return QStringLiteral("SSH 主机密钥核对失败，请核对来宾指纹与所选 known_hosts 记录。");
    }
    if (lower.contains("permission denied") || lower.contains("load key")
        || lower.contains("unprotected private key")) {
        return QStringLiteral("SSH 公钥认证失败，请检查用户名、私钥权限以及来宾的 authorized_keys。");
    }
    if (code == 127 || lower.contains("cannot open spir-v shader")) {
        return QStringLiteral("来宾缺少 vk-readback 或 vk-readback.spv，请在该用户的主目录中编译探测程序。");
    }
    if (lower.contains("failed with vkresult")) {
        return QStringLiteral("来宾 Vulkan 调用失败，请检查 gfxstream ICD、驱动和设备配置。");
    }
    if (lower.contains("readback[")) {
        return QStringLiteral("来宾 GPU 回读值与 CPU 参考值不一致。");
    }
    return QStringLiteral("SSH 或来宾探测程序退出，退出码 %1。").arg(code);
}

} // namespace

VulkanGuestProbe::VulkanGuestProbe(QObject *parent) : QObject(parent)
{
    m_deadline.setSingleShot(true);
    m_deadline.setTimerType(Qt::PreciseTimer);
    m_deadline.setInterval(120000);
    m_retry.setSingleShot(true);
    m_retry.setInterval(1000);
    connect(&m_retry, &QTimer::timeout, this, &VulkanGuestProbe::startAttempt);
    connect(&m_deadline, &QTimer::timeout, this, [this] {
        stop(tr("来宾 Vulkan 验证超时。请检查 Ubuntu 是否已启动、SSH 是否可达以及探测程序是否可运行。"));
    });
}

VulkanGuestProbe::~VulkanGuestProbe()
{
    if (m_process) {
        m_process->disconnect(this);
        m_process->kill();
        m_process->waitForFinished();
    }
}

bool VulkanGuestProbe::running() const
{
    return m_running;
}

void VulkanGuestProbe::start(const QString &program, const QString &user, int port,
                            const QString &identityFile, const QString &knownHostsFile)
{
    if (m_running) {
        return;
    }
    m_running = true;
    m_next = NextLine::Device;
    m_stopReason.clear();
    m_protocolError.clear();
    m_result = {{QStringLiteral("startedAt"), timestamp()}, {QStringLiteral("icd"), gfxstreamIcd}};
    static const QRegularExpression login(QRegularExpression::anchoredPattern(
        QStringLiteral("[A-Za-z0-9_][A-Za-z0-9_.-]*\\$?")));
    if (program.isEmpty() || port < 1 || port > 65535 || !login.match(user).hasMatch()) {
        finish(tr("SSH 客户端、用户名或本机转发端口无效。"));
        return;
    }
    const QString identity = sshFileOption(QStringLiteral("IdentityFile"), identityFile);
    const QString hosts = sshFileOption(QStringLiteral("UserKnownHostsFile"), knownHostsFile);
    if (identity.isEmpty() || hosts.isEmpty()) {
        finish(tr("SSH 私钥或 known_hosts 文件缺失、不可读，或路径包含不支持的字符。"));
        return;
    }
    m_program = program;
    m_arguments = {QStringLiteral("-F"), QStringLiteral("none"), QStringLiteral("-n"),
                   QStringLiteral("-T"), QStringLiteral("-a"), QStringLiteral("-x")};
    const QStringList options = {
        QStringLiteral("BatchMode=yes"), QStringLiteral("StrictHostKeyChecking=yes"),
        QStringLiteral("GlobalKnownHostsFile=none"), QStringLiteral("UpdateHostKeys=no"),
        QStringLiteral("VerifyHostKeyDNS=no"), QStringLiteral("IdentitiesOnly=yes"),
        QStringLiteral("IdentityAgent=none"), QStringLiteral("PreferredAuthentications=publickey"),
        QStringLiteral("ClearAllForwardings=yes"), QStringLiteral("ProxyCommand=none"),
        QStringLiteral("ConnectTimeout=4"), identity, hosts
    };
    for (const auto &option : options) {
        m_arguments << QStringLiteral("-o") << option;
    }
    m_arguments << QStringLiteral("-p") << QString::number(port) << QStringLiteral("-l") << user
                << QStringLiteral("--") << QStringLiteral("127.0.0.1")
                << QStringLiteral("exec env VK_DRIVER_FILES=%1 ~/vk-readback ~/vk-readback.spv 6")
                       .arg(gfxstreamIcd);
    m_deadline.start();
    startAttempt();
}

void VulkanGuestProbe::startAttempt()
{
    m_receivedOutput = false;
    m_line.clear();
    m_diagnostic.clear();
    auto *process = new QProcess(this);
    m_process = process;
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process] { readOutput(process); });
    connect(process, &QProcess::readyReadStandardError, this, [this, process] { readDiagnostic(process); });
    connect(process, &QProcess::finished, this, [this, process](int code, QProcess::ExitStatus status) {
        attemptFinished(process, code, status);
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart && process == m_process) {
            m_process = nullptr;
            process->deleteLater();
            finish(m_stopReason.isEmpty() ? tr("无法启动 OpenSSH 客户端。") : m_stopReason);
        }
    });
    process->setStandardInputFile(QProcess::nullDevice());
    process->start(m_program, m_arguments, QIODevice::ReadOnly);
}

void VulkanGuestProbe::readOutput(QProcess *process)
{
    const QByteArray bytes = process->readAllStandardOutput();
    if (bytes.isEmpty() || process != m_process || !m_stopReason.isEmpty() || !m_protocolError.isEmpty()) {
        return;
    }
    m_receivedOutput = true;
    const QPointer<VulkanGuestProbe> self(this);
    qsizetype begin = 0;
    while (begin < bytes.size()) {
        const qsizetype newline = bytes.indexOf('\n', begin);
        const qsizetype length = (newline < 0 ? bytes.size() : newline) - begin;
        if (m_line.size() + length > lineLimit) {
            m_protocolError = tr("来宾返回的探测输出行过长。");
            return;
        }
        m_line.append(bytes.constData() + begin, length);
        if (newline < 0) {
            return;
        }
        QByteArray line;
        line.swap(m_line);
        if (line.endsWith('\r')) {
            line.chop(1);
        }
        consumeLine(line);
        if (!self || process != m_process || !m_stopReason.isEmpty() || !m_protocolError.isEmpty()) {
            return;
        }
        begin = newline + 1;
    }
}

void VulkanGuestProbe::readDiagnostic(QProcess *process)
{
    const auto bytes = process->readAllStandardError();
    if (process == m_process) {
        m_diagnostic = (m_diagnostic + bytes.right(diagnosticLimit)).right(diagnosticLimit);
    }
}

void VulkanGuestProbe::consumeLine(const QByteArray &line)
{
    if (line.startsWith("device=")) {
        static const QRegularExpression device(QStringLiteral(
            R"(^device=([^\p{Cc}]{1,255}) vendor=0x[0-9a-f]{4,8} device_id=0x[0-9a-f]{4,8} type=([0-9]+) api=[0-9]+\.[0-9]+\.[0-9]+$)"));
        const auto match = device.match(QString::fromUtf8(line));
        if (m_next != NextLine::Device || !match.hasMatch()) {
            m_protocolError = tr("来宾 Vulkan 设备信息无效或顺序错误。");
            return;
        }
        const QString name = match.captured(1);
        static const QRegularExpression hardwareName(QStringLiteral(R"(^Virtio-GPU GFXStream \(\s*[^\s)].*\)$)"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression software(QStringLiteral(
            R"(llvmpipe|lavapipe|softpipe|swiftshader|software|basic render|basic display|\bwarp\b|\bcpu\b)"),
            QRegularExpression::CaseInsensitiveOption);
        if (!hardwareName.match(name).hasMatch() || software.match(name).hasMatch()
            || (match.captured(2) != QStringLiteral("1") && match.captured(2) != QStringLiteral("2"))) {
            m_protocolError = tr("来宾设备未识别为 GFXStream 硬件 GPU。");
            return;
        }
        m_result.insert(QStringLiteral("device"), name);
        m_next = NextLine::Dispatch;
    } else if (line.startsWith("dispatch_start")) {
        if (m_next != NextLine::Dispatch || line != "dispatch_start groups=4096 local_size=64 rounds=256 seconds=6") {
            m_protocolError = tr("来宾 Vulkan 调度参数或输出顺序错误。");
            return;
        }
        m_next = NextLine::Pass;
        m_result.insert(QStringLiteral("dispatchStartedAt"), timestamp());
        emit dispatchStarted();
    } else if (line.startsWith("PASS")) {
        static const QRegularExpression pass(QStringLiteral(
            R"(^PASS words=262144 dispatches=([1-9][0-9]{0,9}) seconds=([0-9]{1,9}\.[0-9]{3}) final_seed=([0-9a-f]{8}) checksum=([0-9a-f]{16})$)"));
        const auto match = pass.match(QString::fromLatin1(line));
        bool countValid = false;
        const quint32 dispatches = match.captured(1).toUInt(&countValid);
        const double seconds = match.captured(2).toDouble();
        const quint32 finalSeed = match.captured(3).toUInt(nullptr, 16);
        const quint64 checksum = match.captured(4).toULongLong(nullptr, 16);
        // XOR with the low 18 seed bits permutes the same 262144 inputs. In the
        // reference seed's block their sum must match the recorded GPU/CPU result.
        const bool referenceBlock = (finalSeed / wordCount) == (initialSeed / wordCount);
        if (m_next != NextLine::Pass || !match.hasMatch() || !countValid || seconds < 6.0
            || finalSeed != initialSeed + dispatches - 1 || checksum == 0
            || checksum > quint64(wordCount) * 0xffffffffu
            || (referenceBlock && checksum != 0x0001ff72978d7e24ULL)) {
            m_protocolError = tr("来宾 Vulkan 回读结果不完整，或与固定负载不一致。");
            return;
        }
        m_result.insert(QStringLiteral("words"), int(wordCount));
        m_result.insert(QStringLiteral("dispatches"), qint64(dispatches));
        m_result.insert(QStringLiteral("elapsedSeconds"), seconds);
        m_result.insert(QStringLiteral("checksum"), match.captured(4));
        m_next = NextLine::Complete;
    }
}

void VulkanGuestProbe::attemptFinished(QProcess *process, int exitCode, QProcess::ExitStatus status)
{
    if (process != m_process) {
        return;
    }
    const QPointer<VulkanGuestProbe> self(this);
    readOutput(process);
    if (!self || process != m_process) {
        return;
    }
    readDiagnostic(process);
    m_process = nullptr;
    process->deleteLater();
    if (!m_stopReason.isEmpty()) {
        finish(m_stopReason);
    } else if (status != QProcess::NormalExit) {
        finish(tr("SSH 客户端异常退出。"));
    } else if (exitCode == 255 && !m_receivedOutput && connectionStillBooting(m_diagnostic)) {
        m_retry.start();
    } else if (exitCode != 0) {
        finish(commandFailure(m_diagnostic, exitCode));
    } else if (!m_protocolError.isEmpty()) {
        finish(m_protocolError);
    } else if (m_next != NextLine::Complete || !m_line.isEmpty()) {
        finish(tr("来宾未返回完整的设备、调度和 GPU 回读 PASS 记录。"));
    } else {
        finish({});
    }
}

void VulkanGuestProbe::cancel()
{
    stop(tr("来宾 Vulkan 验证已取消。"));
}

void VulkanGuestProbe::stop(const QString &reason)
{
    if (!m_running || !m_stopReason.isEmpty()) {
        return;
    }
    m_deadline.stop();
    m_retry.stop();
    m_stopReason = reason;
    if (m_process) {
        m_process->kill();
    } else {
        finish(reason);
    }
}

void VulkanGuestProbe::finish(const QString &error)
{
    m_deadline.stop();
    m_retry.stop();
    m_result.insert(QStringLiteral("finishedAt"), timestamp());
    m_result.insert(QStringLiteral("verified"), error.isEmpty());
    if (!error.isEmpty()) {
        m_result.insert(QStringLiteral("error"), error);
    }
    m_running = false;
    const QJsonObject result = m_result;
    emit finished(result);
}

} // namespace launcher
