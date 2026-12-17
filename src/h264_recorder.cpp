#include "h264_recorder.h"
#include "vm_console.h"
#include <QFile>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QUuid>

namespace launcher {
H264Recorder::H264Recorder(VmConsole *console) : QObject(console), m_console(console)
{
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setInterval(33);
    m_deadline.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &H264Recorder::tick);
    connect(&m_deadline, &QTimer::timeout, this, [this] {
        m_reason = tr("编码器未按时结束。");
        m_worker.kill();
        m_process.kill();
    });
    connect(console, &VmConsole::connectedChanged, this, [this](bool connected) {
        if (!connected) stop();
    });
    connect(&m_process, &QProcess::started, this, [this] {
        if (!m_stopping) {
            if (direct()) {
                m_worker.start(QDir(QCoreApplication::applicationDirPath()).filePath("evq-amf.exe"),
                    {QString::fromLatin1(m_recordId.toHex()), QString::number(m_size.width()),
                     QString::number(m_size.height())});
            }
            m_timer.start();
            tick();
        }
    });
    connect(&m_worker, &QProcess::readyReadStandardOutput, this, &H264Recorder::drainPackets);
    connect(&m_worker, &QProcess::readyReadStandardError, this, [this] {
        m_errors = (m_errors + m_worker.readAllStandardError()).right(2048);
    });
    connect(&m_worker, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            m_reason = m_worker.errorString();
            stop();
            m_process.closeWriteChannel();
        }
    });
    connect(&m_worker, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        if (!busy() || !direct()) return;
        drainPackets();
        if (code || status != QProcess::NormalExit || !m_stopping) {
            if (m_reason.isEmpty()) m_reason = tr("D3D11 编码进程异常结束。%1").arg(QString::fromUtf8(m_errors));
            stop();
        }
        m_process.closeWriteChannel();
    });
    connect(&m_process, &QProcess::readyReadStandardError, this, [this] {
        m_errors = (m_errors + m_process.readAllStandardError()).right(2048);
    });
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) finish(false, m_process.errorString());
    });
    connect(&m_process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        const bool ok = m_stopping && status == QProcess::NormalExit && !code;
        finish(ok, QString::fromUtf8(m_errors + m_process.readAllStandardError()).trimmed());
    });
}

H264Recorder::~H264Recorder()
{
    m_destroying = true;
    disconnect();
    stop();
    if (m_worker.state() != QProcess::NotRunning && !m_worker.waitForFinished(5000)) {
        m_worker.kill();
        m_worker.waitForFinished(2000);
    }
    if (m_process.state() != QProcess::NotRunning && !m_process.waitForFinished(5000)) {
        m_process.kill();
        m_process.waitForFinished(2000);
    }
}

void H264Recorder::start(const QString &path)
{
    if (busy() || path.isEmpty()) return;
    const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty() || QFileInfo::exists(path)) {
        emit completed({}, ffmpeg.isEmpty() ? tr("未找到带 h264_amf 的 FFmpeg。") : tr("请选择尚不存在的文件。"));
        return;
    }
    m_size = m_console->frameSize();
    m_revision = m_console->frameRevision();
    if (!m_console->isConnected() || m_size.isEmpty() || !m_revision) {
        emit completed({}, tr("请在控制台收到画面后开始录制。"));
        return;
    }
    m_gpuFrames = m_rawFrames = 0;
    m_retry.invalidate();
#ifdef Q_OS_WIN
    if ((m_console->usingGpuFrames() || m_console->hasDesktopView()) &&
        m_size.width() >= 256 && m_size.height() >= 256 &&
        m_size.width() <= 3840 && m_size.height() <= 2160 && !(m_size.width() & 1) && !(m_size.height() & 1)
        && QFileInfo(QDir(QCoreApplication::applicationDirPath()).filePath("evq-amf.exe")).isFile()) {
        m_recordId = QUuid::createUuid().toRfc4122();
        m_revision = 0;
    }
#endif
    if (!direct()) {
        m_frame = m_console->snapshot();
        if (m_frame.isNull()) {
            emit completed({}, tr("控制台读取失败。"));
            return;
        }
    }
    m_path = path;
    m_temp = path + QStringLiteral(".") + QUuid::createUuid().toString(QUuid::Id128) + ".part";
    m_errors.clear();
    m_reason.clear();
    m_stopping = false;
    const auto size = QStringLiteral("%1x%2").arg(m_size.width()).arg(m_size.height());
    QStringList args{"-hide_banner", "-nostdin", "-loglevel", "error", "-n",
        "-use_wallclock_as_timestamps", "1", "-f", "rawvideo", "-pixel_format", "bgra",
        "-video_size", size, "-framerate", "30", "-i", "pipe:0", "-an",
        "-vf", "pad=ceil(iw/2)*2:ceil(ih/2)*2,format=nv12",
        "-c:v", "h264_amf", "-quality", "speed", "-b:v", "6M", "-g", "60", "-fps_mode", "vfr"};
    if (direct()) {
        args = {"-hide_banner", "-nostdin", "-loglevel", "error", "-n", "-framerate", "30",
                "-f", "h264", "-i", "pipe:0", "-an", "-c:v", "copy"};
    }
    if (path.endsWith(".h264", Qt::CaseInsensitive)) args << "-f" << "h264";
    else args << "-movflags" << "+faststart" << "-f" << "mp4";
    args << m_temp;
    m_process.start(ffmpeg, args);
    emit changed();
}

void H264Recorder::drainPackets()
{
    const auto packets = m_worker.readAllStandardOutput();
    if (packets.isEmpty() || !busy()) return;
    if (m_process.bytesToWrite() > 8*1024*1024 || m_process.write(packets) != packets.size()) {
        m_reason = tr("封装进程无法及时写入 H.264 码流。");
        stop();
    }
}

void H264Recorder::tick()
{
    if (m_stopping || !busy()) return;
#ifdef Q_OS_WIN
    if (direct()) {
        if (m_size != m_console->frameSize()) {
            m_reason = tr("画面尺寸改变，已结束本段录制。");
            stop();
        } else if (m_revision != m_console->frameRevision()) {
            if (m_console->publishRecording(m_recordId)) {
                m_revision = m_console->frameRevision();
                if (m_console->usingGpuFrames()) ++m_gpuFrames;
                else ++m_rawFrames;
                m_retry.invalidate();
            } else if (!m_retry.isValid()) {
                m_retry.start();
            } else if (m_retry.hasExpired(5000)) {
                m_reason = tr("编码器未能接收共享纹理。");
                stop();
            }
        }
        return;
    }
#endif
    if (m_process.bytesToWrite() >= m_frame.sizeInBytes()) return;
    if (m_revision != m_console->frameRevision()) {
        m_revision = m_console->frameRevision();
        auto next = m_console->snapshot();
        if (next.isNull() || next.size() != m_frame.size()) {
            m_reason = tr("画面尺寸改变或读取失败，已结束本段录制。");
            stop();
            return;
        }
        m_frame = std::move(next);
    }
    if (m_process.write(reinterpret_cast<const char *>(m_frame.constBits()), m_frame.sizeInBytes())
        != m_frame.sizeInBytes()) {
        m_reason = tr("无法向硬件编码器提交画面。");
        stop();
    }
}

void H264Recorder::stop()
{
    if (!busy() || m_stopping) return;
    m_stopping = true;
    m_timer.stop();
    if (direct() && m_worker.state() != QProcess::NotRunning) m_worker.closeWriteChannel();
    else m_process.closeWriteChannel();
    m_deadline.start(10000);
    emit changed();
}

void H264Recorder::finish(bool ok, const QString &error)
{
    if (!busy()) return;
    m_deadline.stop();
    m_timer.stop();
    m_frame = {};
    if (direct()) {
#ifdef Q_OS_WIN
        if (!m_destroying) m_console->releaseRecording();
#endif
        m_recordId.clear();
        if (m_worker.state() != QProcess::NotRunning) {
            m_worker.kill();
            m_worker.waitForFinished(2000);
        }
    }
    QString output;
    if (ok && QFileInfo(m_temp).size() > 0) {
        if (QFile::rename(m_temp, m_path)) output = m_path;
        else {
            output = m_temp;
            m_reason = tr("目标文件不可用，录制结果保存在临时路径。");
        }
    } else {
        QFile::remove(m_temp);
        if (m_reason.isEmpty()) m_reason = tr("AMD AMF 编码失败。%1").arg(error);
    }
    m_path.clear();
    m_stopping = false;
    emit changed();
    emit completed(output, m_reason);
}
}
