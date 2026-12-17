#pragma once

#include <QImage>

#ifdef Q_OS_WIN
namespace launcher {

// One read-only view per console, reopened on a new connection identifier.
class WinFrameReader final {
public:
    static constexpr qint32 Encoding = 0x45565131; // EVQ1
    static constexpr int NoticeBytes = 24;
    static constexpr int Capacity = 33 * 1024 * 1024;

    WinFrameReader() = default;
    ~WinFrameReader();
    WinFrameReader(const WinFrameReader &) = delete;
    WinFrameReader &operator=(const WinFrameReader &) = delete;
    void reset();
    bool consume(const QByteArray &notice, QImage &frame);

private:
    QByteArray m_id;
    const uchar *m_view = nullptr;
};

} // namespace launcher
#endif
