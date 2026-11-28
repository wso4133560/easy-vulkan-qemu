#pragma once

#include <QJsonObject>
#include <QProcess>
#include <QTimer>

namespace launcher {

class VulkanGuestProbe final : public QObject {
    Q_OBJECT

public:
    explicit VulkanGuestProbe(QObject *parent = nullptr);
    ~VulkanGuestProbe() override;

    void start(const QString &program, const QString &user, int port,
               const QString &identityFile, const QString &knownHostsFile);
    void cancel();
    bool running() const;

signals:
    void dispatchStarted();
    void finished(const QJsonObject &result);

private:
    enum class NextLine { Device, Dispatch, Pass, Complete };

    void startAttempt();
    void readOutput(QProcess *process);
    void readDiagnostic(QProcess *process);
    void consumeLine(const QByteArray &line);
    void attemptFinished(QProcess *process, int exitCode, QProcess::ExitStatus status);
    void stop(const QString &reason);
    void finish(const QString &error);

    QProcess *m_process = nullptr;
    QTimer m_deadline;
    QTimer m_retry;
    QString m_program;
    QStringList m_arguments;
    QJsonObject m_result;
    QString m_stopReason;
    QString m_protocolError;
    QByteArray m_line;
    QByteArray m_diagnostic;
    NextLine m_next = NextLine::Device;
    bool m_running = false;
    bool m_receivedOutput = false;
};

} // namespace launcher
