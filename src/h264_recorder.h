#pragma once
#include <QProcess>
#include <QTimer>
#include <QElapsedTimer>
#include <QImage>

namespace launcher {
class VmConsole;
class H264Recorder final : public QObject {
    Q_OBJECT
public:
    explicit H264Recorder(VmConsole *console);
    ~H264Recorder() override;
    bool busy() const { return !m_path.isEmpty(); }
    bool stopping() const { return m_stopping; }
    bool direct() const { return !m_recordId.isEmpty(); }
    quint64 gpuFrames() const { return m_gpuFrames; }
    quint64 rawFrames() const { return m_rawFrames; }
    qint64 encoderPid() const { return m_worker.processId(); }
    void start(const QString &path);
    void stop();
signals:
    void changed();
    void completed(const QString &path, const QString &error);
private:
    void tick();
    void finish(bool ok, const QString &error);
    void drainPackets();
    VmConsole *m_console;
    QProcess m_process;
    QProcess m_worker;
    QByteArray m_recordId;
    QSize m_size;
    QElapsedTimer m_retry;
    quint64 m_gpuFrames = 0, m_rawFrames = 0;
    bool m_destroying = false;
    QTimer m_timer;
    QTimer m_deadline;
    QString m_path, m_temp, m_reason;
    QByteArray m_errors;
    QImage m_frame;
    quint64 m_revision = 0;
    bool m_stopping = false;
};
}
