#include "vm_session.h"

#include "launcher_config.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QTcpServer>
#include <QUuid>

namespace launcher {
namespace {

constexpr qsizetype maxLogCharacters = 256 * 1024;
const auto guestShutdownTimeoutMessage = QStringLiteral("客户机尚未完成关机，可继续等待。");

bool sameFilePath(const QString &first, const QString &second)
{
    const auto firstPath = QFileInfo(first).canonicalFilePath();
    const auto secondPath = QFileInfo(second).canonicalFilePath();
    return !firstPath.isEmpty() && !secondPath.isEmpty()
           && firstPath.compare(secondPath, Qt::CaseInsensitive) == 0;
}

} // namespace

VmSession::VmSession(QObject *parent)
    : QObject(parent)
{
    connect(&m_clipboard, &ClipboardChannel::readyChanged, this, &VmSession::changed);
    m_mediaTimeout.setSingleShot(true);
    m_mediaTimeout.setInterval(30000);
    m_connectionRetry.setSingleShot(true);
    m_connectionRetry.setInterval(550);
    m_shutdownTimeout.setSingleShot(true);
    m_shutdownTimeout.setInterval(20000);
    connect(&m_diagnostics, &VmDiagnostics::changed, this, &VmSession::changed);
    connect(&m_diagnostics, &VmDiagnostics::message, this, &VmSession::appendLog);

    connect(&m_mediaTimeout, &QTimer::timeout, this, [this] {
        reportError(QStringLiteral("qemu-img 操作超时。"));
        m_imageProcess.kill();
    });
    connect(&m_connectionRetry, &QTimer::timeout, this, &VmSession::tryConnect);
    connect(&m_shutdownTimeout, &QTimer::timeout, this, [this] {
        reportError(guestShutdownTimeoutMessage);
        sendCommand(QStringLiteral("query-status"));
    });
    connect(&m_imageProcess, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            reportError(m_imageProcess.errorString());
            finish(State::Error);
        }
    });
    connect(&m_imageProcess, &QProcess::finished, this, &VmSession::mediaPreparationFinished);
    connect(&m_qemu, &QemuProcessController::processStarted, this, [this] {
        if (m_profile.windowsClipboard) m_clipboard.setPid(pid());
        appendLog(QStringLiteral("QEMU PID %1\n").arg(pid()));
        tryConnect();
        emit changed();
    });
    connect(&m_qemu, &QemuProcessController::processFinished, this,
            [this](int exitCode, QProcess::ExitStatus exitStatus) {
        appendLog(QStringLiteral("QEMU 退出，退出码 %1。\n").arg(exitCode));
        if (m_forcedStop || (m_hadControl && exitStatus == QProcess::NormalExit && exitCode == 0)) {
            finish(State::Stopped);
        } else {
            reportError(QStringLiteral("QEMU 异常退出，退出码 %1。").arg(exitCode));
            finish(State::Error);
        }
    });
    connect(&m_qemu, &QemuProcessController::processError, this, [this](const QString &message) {
        if (!m_forcedStop) {
            reportError(message);
        }
        if (m_state == State::Starting && !m_qemu.isRunning()) {
            finish(m_forcedStop ? State::Stopped : State::Error);
        }
    });
    connect(&m_qemu, &QemuProcessController::logReceived, this, &VmSession::appendLog);
    connect(&m_qemu, &QemuProcessController::backendEvidenceChanged, this, [this](bool ready) {
        m_backendReady = ready;
        if (ready) {
            m_diagnostics.recordBackendInitialization(pid());
        }
        emit changed();
    });
    connect(&m_qmp, &QmpClient::readyChanged, this, &VmSession::onQmpReady);
    connect(&m_qmp, &QmpClient::connectionError, this, [this] {
        if (!m_finishing && m_qemu.isRunning() && !m_qmp.isReady()) {
            m_connectionRetry.start();
        }
    });
    connect(&m_qmp, &QmpClient::commandFinished, this, &VmSession::handleReply);
    connect(&m_qmp, &QmpClient::eventReceived, this, &VmSession::handleEvent);
}

VmSession::~VmSession()
{
    m_imageProcess.disconnect(this);
    m_qemu.disconnect(this);
    m_qmp.disconnect(this);
    m_qmp.disconnectFromHost();
    if (m_imageProcess.state() != QProcess::NotRunning) {
        m_imageProcess.kill();
        m_imageProcess.waitForFinished(3000);
    }
    if (!m_newDiskPath.isEmpty()) {
        QFile::remove(m_newDiskPath);
    }
}

VmSession::State VmSession::state() const
{
    return m_state;
}

bool VmSession::isActive() const
{
    return m_state != State::Stopped && m_state != State::Error;
}

bool VmSession::isControlReady() const
{
    return m_qmp.isReady();
}

bool VmSession::canExecute(const QString &command) const
{
    return m_qmp.isReady() && m_commands.contains(command) && !m_pending.values().contains(command);
}

quint16 VmSession::consolePort() const
{
    return m_consolePort;
}

bool VmSession::backendReady() const
{
    return m_backendReady;
}

QString VmSession::log() const
{
    return m_log;
}

QString VmSession::lastError() const
{
    return m_lastError;
}

qint64 VmSession::pid() const
{
    return m_qemu.processId();
}

void VmSession::setState(State state)
{
    m_state = state;
    if (state != State::Running && m_diagnostics.verifyingVulkan()) {
        m_diagnostics.cancelVulkan(QStringLiteral("虚拟机已离开运行状态，验证已中断"));
    }
    emit changed();
}

void VmSession::appendLog(const QString &message)
{
    m_log += message;
    if (m_log.size() > maxLogCharacters) {
        m_log.remove(0, m_log.size() - maxLogCharacters);
    }
    emit logAppended(message);
}

void VmSession::reportError(const QString &message)
{
    m_lastError = message;
    appendLog(message + QLatin1Char('\n'));
    emit changed();
}

void VmSession::finish(State state)
{
    m_finishing = true;
    m_clipboard.close();
    m_mediaTimeout.stop();
    m_connectionRetry.stop();
    m_shutdownTimeout.stop();
    m_pending.clear();
    m_commands.clear();
    m_qmp.disconnectFromHost();
    m_qmpPort = 0;
    m_consolePort = 0;
    m_backendReady = false;
    if (!m_newDiskPath.isEmpty()) {
        QFile::remove(m_newDiskPath);
        m_newDiskPath.clear();
    }
    m_varsLock.reset();
    m_diskLock.reset();
    m_finishing = false;
    if (state == State::Stopped && m_lastError == guestShutdownTimeoutMessage) {
        m_lastError.clear();
    }
    setState(state);
}

void VmSession::start(const VmProfile &profile)
{
    if (isActive() || m_qemu.isRunning()) {
        return;
    }
    m_profile = profile;
    m_diagnostics.newBoot();
    m_log.clear();
    m_lastError.clear();
    m_forcedStop = false;
    m_hadControl = false;
    m_connectAttempts = 0;
    const auto errors = validateVmProfile(profile);
    if (!errors.isEmpty()) {
        reportError(errors.join(QLatin1Char('\n')));
        finish(State::Error);
        return;
    }
    m_profile.diskImage = QFileInfo(profile.diskImage).absoluteFilePath();
    if (!profile.baseImage.isEmpty()) {
        m_profile.baseImage = QFileInfo(profile.baseImage).absoluteFilePath();
    }
    if (!profile.isoImage.isEmpty()) {
        m_profile.isoImage = QFileInfo(profile.isoImage).absoluteFilePath();
    }
    if (!profile.seedImage.isEmpty()) {
        m_profile.seedImage = QFileInfo(profile.seedImage).absoluteFilePath();
    }
    setState(State::Preparing);
    startMediaPreparation();
}

void VmSession::verifyVulkan()
{
    if (m_state == State::Running) {
        m_diagnostics.verifyVulkan(m_profile, pid());
    }
}

void VmSession::startMediaPreparation()
{
    const QFileInfo info(m_profile.diskImage);
    if (!QDir().mkpath(info.absolutePath())) {
        reportError(QStringLiteral("无法创建磁盘目录。"));
        finish(State::Error);
        return;
    }
    const QString existingPath = info.canonicalFilePath();
    const QString lockPath = existingPath.isEmpty() ? info.absoluteFilePath() : existingPath;
    m_diskLock = std::make_unique<QLockFile>(lockPath + QStringLiteral(".vm-lock"));
    m_diskLock->setStaleLockTime(0);
    if (!m_diskLock->tryLock()) {
        reportError(QStringLiteral("磁盘正在被其他虚拟机使用，或目录无法写入。"));
        finish(State::Error);
        return;
    }
    if (m_profile.venusEnabled) {
        const QString vars = QFileInfo(m_profile.uefiVars).canonicalFilePath();
        m_varsLock = std::make_unique<QLockFile>(vars + QStringLiteral(".vm-lock"));
        m_varsLock->setStaleLockTime(0);
        if (vars.isEmpty() || !m_varsLock->tryLock()) {
            reportError(QStringLiteral("UEFI VARS 正被使用，或其目录无法写入。"));
            finish(State::Error);
            return;
        }
    }
    QStringList arguments;
    if (info.exists()) {
        arguments = {QStringLiteral("info"), QStringLiteral("--output=json"), m_profile.diskImage};
    } else {
        m_newDiskPath = m_profile.diskImage + QStringLiteral(".creating-")
                        + QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (!m_profile.baseImage.isEmpty()) {
            LauncherConfig config;
            config.baseImage = m_profile.baseImage;
            config.overlayImage = m_newDiskPath;
            arguments = buildOverlayCreateArguments(config);
        } else {
            arguments = {QStringLiteral("create"), QStringLiteral("-f"), QStringLiteral("qcow2"),
                         m_newDiskPath, QString::number(m_profile.diskGiB) + QLatin1Char('G')};
        }
    }
    appendLog(commandSummary(vmImageTool(m_profile), arguments) + QLatin1Char('\n'));
    m_imageProcess.start(vmImageTool(m_profile), arguments);
    m_mediaTimeout.start();
}

void VmSession::mediaPreparationFinished(int code, QProcess::ExitStatus status)
{
    m_mediaTimeout.stop();
    const auto output = m_imageProcess.readAllStandardOutput();
    const auto errors = QString::fromLocal8Bit(m_imageProcess.readAllStandardError());
    if (m_forcedStop) {
        finish(State::Stopped);
        return;
    }
    if (status != QProcess::NormalExit || code != 0) {
        reportError(errors.trimmed().isEmpty() ? QStringLiteral("qemu-img 无法准备磁盘。") : errors.trimmed());
        finish(State::Error);
        return;
    }
    if (!m_newDiskPath.isEmpty()) {
        if (!QFile::rename(m_newDiskPath, m_profile.diskImage)) {
            reportError(QStringLiteral("无法安放新磁盘。已有同名文件会保留。"));
            finish(State::Error);
            return;
        }
        m_newDiskPath.clear();
    } else {
        const auto info = QJsonDocument::fromJson(output).object();
        if (info.value(QStringLiteral("format")).toString() != QStringLiteral("qcow2")
            || (!m_profile.baseImage.isEmpty()
                && !sameFilePath(m_profile.baseImage, info.value(QStringLiteral("full-backing-filename")).toString()))) {
            reportError(QStringLiteral("磁盘格式或 backing 镜像与配置不符。"));
            finish(State::Error);
            return;
        }
    }
    startQemu();
}

void VmSession::startQemu()
{
    QTcpServer reservation;
    if (!reservation.listen(QHostAddress::LocalHost)) {
        reportError(QStringLiteral("无法分配本机 QMP 端口：%1").arg(reservation.errorString()));
        finish(State::Error);
        return;
    }
    m_qmpPort = reservation.serverPort();
    reservation.close();
    const quint16 clipboardPort = m_profile.windowsClipboard ? m_clipboard.listen() : 0;
    if (m_profile.windowsClipboard && !clipboardPort) {
        reportError(QStringLiteral("无法分配剪贴板回环端口。"));
        finish(State::Error);
        return;
    }
    const auto arguments = buildVmArguments(m_profile, m_qmpPort, clipboardPort);
    appendLog(commandSummary(vmQemuBinary(m_profile), arguments) + QLatin1Char('\n'));
    setState(State::Starting);
    m_desktopViewId.clear();
    auto env = QProcessEnvironment::systemEnvironment();
    if (m_profile.windowsVenus) {
        for (const auto &key : env.keys())
            if (key.startsWith(QStringLiteral("EVQ_LAB_"), Qt::CaseInsensitive)) env.remove(key);
        env.insert(QStringLiteral("EVQ_WDDM_LAB"), QStringLiteral("1"));
        env.insert(QStringLiteral("EVQ_LAB_PRIMARY"), QStringLiteral("1"));
        env.insert(QStringLiteral("EVQ_LAB_DWM"), QStringLiteral("1"));
        if (m_profile.windowsGpuConsole) {
            m_desktopViewId = QUuid::createUuid().toRfc4122();
            env.insert(QStringLiteral("EVQ_LAB_VIEW"), QString::fromLatin1(m_desktopViewId.toHex()));
            env.insert(QStringLiteral("EVQ_LAB_MEDIA"), QDir::toNativeSeparators(
                QDir(m_profile.qemuDirectory).absoluteFilePath(QStringLiteral("evq-media.dll"))));
        }
    }
    m_qemu.start(vmQemuBinary(m_profile), arguments, env);
}

void VmSession::tryConnect()
{
    if (!m_qemu.isRunning() || m_qmp.isReady()) {
        m_connectionRetry.stop();
        return;
    }
    if (++m_connectAttempts > 24) {
        m_connectionRetry.stop();
        reportError(QStringLiteral("QMP 连接超时。可查看日志或停止进程。"));
        return;
    }
    m_qmp.connectToHost(m_qmpPort);
}

void VmSession::onQmpReady(bool ready)
{
    if (m_finishing || !m_qemu.isRunning()) {
        return;
    }
    if (ready) {
        m_connectionRetry.stop();
        m_connectAttempts = 0;
        m_hadControl = true;
        appendLog(QStringLiteral("QMP 已连接。\n"));
        sendCommand(QStringLiteral("query-commands"));
        sendCommand(QStringLiteral("query-status"));
        sendCommand(QStringLiteral("query-vnc"));
    } else {
        m_pending.clear();
        m_commands.clear();
        m_connectionRetry.start();
    }
    emit changed();
}

bool VmSession::sendCommand(const QString &command)
{
    const auto id = m_qmp.sendCommand(command);
    if (id.isEmpty()) {
        return false;
    }
    m_pending.insert(id, command);
    emit changed();
    return true;
}

void VmSession::handleReply(const QString &id, const QJsonObject &reply)
{
    const QString command = m_pending.take(id);
    if (command.isEmpty()) {
        return;
    }
    if (reply.contains(QStringLiteral("error"))) {
        const auto description = reply.value(QStringLiteral("error")).toObject().value(QStringLiteral("desc")).toString();
        reportError(QStringLiteral("%1：%2").arg(command, description));
        if (command == QStringLiteral("system_powerdown")
            || (command == QStringLiteral("cont") && m_state == State::ShuttingDown)) {
            m_shutdownTimeout.stop();
            sendCommand(QStringLiteral("query-status"));
        }
        return;
    }
    const auto result = reply.value(QStringLiteral("return"));
    if (command == QStringLiteral("query-commands")) {
        for (const auto entry : result.toArray()) {
            m_commands.insert(entry.toObject().value(QStringLiteral("name")).toString());
        }
    } else if (command == QStringLiteral("query-status")) {
        if (!m_shutdownTimeout.isActive()) {
            const auto state = result.toObject().value(QStringLiteral("status")).toString();
            if (state == QStringLiteral("running")) {
                setState(State::Running);
            } else if (state == QStringLiteral("shutdown")) {
                setState(State::ShuttingDown);
            } else {
                setState(State::Paused);
            }
            return;
        }
    } else if (command == QStringLiteral("query-vnc")) {
        const auto info = result.toObject();
        if (info.value(QStringLiteral("enabled")).toBool()
            && info.value(QStringLiteral("host")).toString() == QStringLiteral("127.0.0.1")) {
            m_consolePort = info.value(QStringLiteral("service")).toString().toUShort();
        }
    } else if (command == QStringLiteral("cont") && m_state == State::ShuttingDown
               && m_shutdownTimeout.isActive()) {
        if (!sendCommand(QStringLiteral("system_powerdown"))) {
            m_shutdownTimeout.stop();
            reportError(QStringLiteral("已恢复客户机，QMP 无法发送关机请求。"));
            sendCommand(QStringLiteral("query-status"));
        }
    } else if (command == QStringLiteral("stop") || command == QStringLiteral("cont")
               || command == QStringLiteral("system_reset")) {
        if (command == QStringLiteral("system_reset")) {
            m_diagnostics.clearVulkan();
        }
        sendCommand(QStringLiteral("query-status"));
    }
    emit changed();
}

void VmSession::handleEvent(const QString &name, const QJsonObject &data)
{
    if (name == QStringLiteral("STOP") || name == QStringLiteral("RESUME") || name == QStringLiteral("RESET")) {
        if (name == QStringLiteral("RESET")) {
            m_diagnostics.clearVulkan();
        } else if (name == QStringLiteral("STOP")) {
            m_diagnostics.cancelVulkan(QStringLiteral("虚拟机已暂停，验证已中断"));
        }
        appendLog(QStringLiteral("QMP %1\n").arg(name));
        sendCommand(QStringLiteral("query-status"));
    } else if (name == QStringLiteral("SHUTDOWN")) {
        m_shutdownTimeout.stop();
        if (m_lastError == guestShutdownTimeoutMessage) {
            m_lastError.clear();
        }
        appendLog(QStringLiteral("QMP SHUTDOWN %1\n").arg(data.value(QStringLiteral("reason")).toString()));
        setState(State::ShuttingDown);
    }
}

void VmSession::shutdown()
{
    const auto powerdown = QStringLiteral("system_powerdown");
    const auto command = m_state == State::Paused ? QStringLiteral("cont") : powerdown;
    if (canExecute(powerdown) && canExecute(command) && sendCommand(command)) {
        m_shutdownTimeout.start();
        setState(State::ShuttingDown);
    }
}

void VmSession::forceStop()
{
    m_forcedStop = true;
    m_diagnostics.cancelVulkan(QStringLiteral("虚拟机正在停止，验证已中断"));
    if (m_state == State::Preparing) {
        m_imageProcess.kill();
    } else if (m_qemu.isRunning()) {
        appendLog(QStringLiteral("强制停止 QEMU。\n"));
        m_qemu.forceStop();
    }
}

void VmSession::setPaused(bool paused)
{
    const auto command = paused ? QStringLiteral("stop") : QStringLiteral("cont");
    if (canExecute(command)) {
        sendCommand(command);
    }
}

void VmSession::reset()
{
    if (canExecute(QStringLiteral("system_reset"))) {
        sendCommand(QStringLiteral("system_reset"));
    }
}

} // namespace launcher
