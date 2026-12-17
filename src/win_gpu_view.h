#pragma once
#include <QImage>
#include <memory>

#ifdef Q_OS_WIN
class QWidget;
namespace launcher {
class WinDesktopNotice {
public:
    WinDesktopNotice() = default;
    WinDesktopNotice(const WinDesktopNotice &) = delete;
    WinDesktopNotice &operator=(const WinDesktopNotice &) = delete;
    ~WinDesktopNotice() { reset(); }
    void reset();
    QByteArray next(const QByteArray &session);
private:
    const volatile quint64 *m_counter = nullptr;
    quint64 m_last = 0;
};

class WinGpuView {
public:
    static constexpr qint32 Encoding = 0x45565132;
    WinGpuView();
    ~WinGpuView();
    enum class Result { Ready, Busy, Failed };
    Result consume(const QByteArray &id, QSize size);
    QSize frameSize() const;
    bool publishRecording(const QByteArray &id, const QImage *raw);
    void releaseRecording();
    bool present(QWidget *parent, const QRect &rect);
    QImage snapshot();
    void reset();
private:
    struct State;
    std::unique_ptr<State> d;
};
}
#endif
