#include "win_frame_reader.h"

#ifdef Q_OS_WIN
#include <QtEndian>
#include <qt_windows.h>

namespace launcher {

WinFrameReader::~WinFrameReader()
{
    reset();
}

void WinFrameReader::reset()
{
    if (m_view) {
        UnmapViewOfFile(m_view);
        m_view = nullptr;
    }
    m_id.clear();
}

bool WinFrameReader::consume(const QByteArray &notice, QImage &frame)
{
    if (notice.size() != NoticeBytes || frame.format() != QImage::Format_RGB32) {
        return false;
    }
    const auto id = notice.left(16);
    const auto sequence = qFromBigEndian<quint32>(notice.constData() + 16);
    const auto used = qFromBigEndian<quint32>(notice.constData() + 20);
    if ((sequence & 1) || used < 8 || used > Capacity) {
        return false;
    }
    if (id != m_id) {
        reset();
        const QByteArray name = "Local\\EVQ1-" + id.toHex();
        HANDLE mapping = OpenFileMappingA(FILE_MAP_READ, FALSE, name.constData());
        if (!mapping) {
            return false;
        }
        m_view = static_cast<const uchar *>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, Capacity));
        CloseHandle(mapping);
        if (!m_view) {
            return false;
        }
        m_id = id;
    }

    // Only aligned 32-bit sequence loads access the shared header directly.
    // All offsets and lengths below are client-local snapshots.
    const auto *published = reinterpret_cast<const volatile LONG *>(m_view);
    if (quint32(*published) != sequence) {
        return false;
    }
    MemoryBarrier();
    const auto count = qFromLittleEndian<quint32>(m_view + 4);
    if (!count || count > 65535) {
        return false;
    }
    const uchar *p = m_view + 8;
    const uchar *end = m_view + used;
    for (quint32 i = 0; i < count; ++i) {
        if (end - p < 8) {
            return false;
        }
        const int x = qFromLittleEndian<quint16>(p);
        const int y = qFromLittleEndian<quint16>(p + 2);
        const int w = qFromLittleEndian<quint16>(p + 4);
        const int h = qFromLittleEndian<quint16>(p + 6);
        p += 8;
        if (!w || !h || x + w > frame.width() || y + h > frame.height()
            || qint64(w) * h * 4 > end - p) {
            return false;
        }
        for (int row = 0; row < h; ++row) {
            auto *dest = reinterpret_cast<QRgb *>(frame.scanLine(y + row)) + x;
            for (int col = 0; col < w; ++col) {
                dest[col] = qFromLittleEndian<quint32>(p + 4 * col) | 0xff000000u;
            }
            p += w * 4;
        }
    }
    MemoryBarrier();
    return p == end && quint32(*published) == sequence;
}

} // namespace launcher
#endif
