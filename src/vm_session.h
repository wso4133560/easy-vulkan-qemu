#pragma once

#include "qemu_process_controller.h"
#include "clipboard_channel.h"
#include "qmp_client.h"
#include "vm_diagnostics.h"
#include "vm_profile.h"

#include <QHash>
#include <QObject>
#include <QProcess>
#include <QSet>
#include <QTimer>

#include <memory>

class QLockFile;

namespace launcher {

class VmSession final : public QObject {
    Q_OBJECT

public:
    enum class State { Stopped, Preparing, Starting, Running, Paused, ShuttingDown, Error };
    Q_ENUM(State)

    explicit VmSession(QObject *parent = nullptr);
    ~VmSession() override;
    State state() const;
    bool isActive() const;
    bool isControlReady() const;
    bool canExecute(const QString &command) const;
    quint16 consolePort() const;
    QByteArray desktopViewId() const { return m_desktopViewId; }
    ClipboardChannel &clipboard() { return m_clipboard; }
    bool backendReady() const;
    QString log() const;
    QString lastError() const;
    qint64 pid() const;
    VmDiagnostics &diagnostics() { return m_diagnostics; }
    const VmDiagnostics &diagnostics() const { return m_diagnostics; }

    void start(const VmProfile &profile);
    void verifyVulkan();
    void shutdown();
    void forceStop();
    void setPaused(bool paused);
    void reset();

signals:
    void changed();
    void logAppended(const QString &message);

private:
    void setState(State state);
    void appendLog(const QString &message);
    void reportError(const QString &message);
    void finish(State state);
    void startMediaPreparation();
    void mediaPreparationFinished(int code, QProcess::ExitStatus status);
    void startQemu();
    void tryConnect();
    void onQmpReady(bool ready);
    bool sendCommand(const QString &command);
    void handleReply(const QString &id, const QJsonObject &reply);
    void handleEvent(const QString &name, const QJsonObject &data);

    VmProfile m_profile;
    QByteArray m_desktopViewId;
    State m_state = State::Stopped;
    QString m_log;
    QString m_lastError;
    QString m_newDiskPath;
    std::unique_ptr<QLockFile> m_diskLock;
    std::unique_ptr<QLockFile> m_varsLock;
    quint16 m_qmpPort = 0;
    quint16 m_consolePort = 0;
    int m_connectAttempts = 0;
    bool m_backendReady = false;
    bool m_hadControl = false;
    bool m_forcedStop = false;
    bool m_finishing = false;
    QSet<QString> m_commands;
    QHash<QString, QString> m_pending;
    QTimer m_mediaTimeout;
    QTimer m_connectionRetry;
    QTimer m_shutdownTimeout;
    QProcess m_imageProcess;
    QemuProcessController m_qemu;
    QmpClient m_qmp;
    ClipboardChannel m_clipboard;
    VmDiagnostics m_diagnostics;
};

} // namespace launcher
