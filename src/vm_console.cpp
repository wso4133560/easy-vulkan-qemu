#include "vm_console.h"

#include <QHostAddress>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QNetworkProxy>
#include <QPainter>
#include <QTcpSocket>
#include <QWheelEvent>
#include <QtEndian>
#ifdef Q_OS_WIN
#include <QLoggingCategory>
#include <qt_windows.h>
#endif

#include <utility>

namespace launcher {
namespace {

#ifdef Q_OS_WIN
Q_LOGGING_CATEGORY(desktopLog, "evq.desktop", QtWarningMsg)
#endif

constexpr char RfbVersion[] = "RFB 003.008\n";
constexpr int RawEncoding = 0;
constexpr int DesktopSizeEncoding = -223;
constexpr int QemuPointerModeEncoding = -257;
constexpr int RelativePointerOrigin = 0x7fff;
constexpr int MaxFramebufferDimension = 8192;
constexpr int MaxFramebufferPixels = 32 * 1024 * 1024;
constexpr qint64 MaxMetadataBytes = 1024 * 1024;
constexpr qint64 SocketReadBufferBytes = 512 * 1024;
constexpr qint64 SocketWriteBufferBytes = 64 * 1024;
constexpr QPoint UnsetPointer{-1, -1};

quint16 readU16(const QByteArray &data, qsizetype offset)
{
    return qFromBigEndian<quint16>(data.constData() + offset);
}

quint32 readU32(const QByteArray &data, qsizetype offset)
{
    return qFromBigEndian<quint32>(data.constData() + offset);
}

quint8 pointerButton(Qt::MouseButton button)
{
    switch (button) {
    case Qt::LeftButton: return 1;
    case Qt::MiddleButton: return 2;
    case Qt::RightButton: return 4;
    default: return 0;
    }
}

quint32 keysymFor(const QKeyEvent &event)
{
    const auto key = event.key();
    if (key >= Qt::Key_F1 && key <= Qt::Key_F35) {
        return 0xffbe + key - Qt::Key_F1;
    }

    // RFB uses X11 keysyms, including the distinct numeric keypad keys.
    if (event.modifiers().testFlag(Qt::KeypadModifier)) {
        if (key >= Qt::Key_0 && key <= Qt::Key_9) {
            return 0xffb0 + key - Qt::Key_0;
        }
        switch (key) {
        case Qt::Key_Enter: return 0xff8d;
        case Qt::Key_Home: return 0xff95;
        case Qt::Key_Left: return 0xff96;
        case Qt::Key_Up: return 0xff97;
        case Qt::Key_Right: return 0xff98;
        case Qt::Key_Down: return 0xff99;
        case Qt::Key_PageUp: return 0xff9a;
        case Qt::Key_PageDown: return 0xff9b;
        case Qt::Key_End: return 0xff9c;
        case Qt::Key_Clear: return 0xff9d;
        case Qt::Key_Insert: return 0xff9e;
        case Qt::Key_Delete: return 0xff9f;
        case Qt::Key_Asterisk: return 0xffaa;
        case Qt::Key_Plus: return 0xffab;
        case Qt::Key_Comma: return 0xffac;
        case Qt::Key_Minus: return 0xffad;
        case Qt::Key_Period: return 0xffae;
        case Qt::Key_Slash: return 0xffaf;
        default: break;
        }
    }

    const quint32 scanCode = event.nativeScanCode();
#ifdef Q_OS_WIN
    const bool rightShift = (scanCode & 0xff) == 0x36;
    const bool extended = (scanCode & 0xff00) != 0;
    const bool rightMeta = event.nativeVirtualKey() == 0x5c;
#else
    const bool rightShift = false;
    const bool extended = false;
    const bool rightMeta = false;
    Q_UNUSED(scanCode);
#endif

    switch (key) {
    case Qt::Key_Backspace: return 0xff08;
    case Qt::Key_Tab:
    case Qt::Key_Backtab: return 0xff09;
    case Qt::Key_Clear: return 0xff0b;
    case Qt::Key_Return: return 0xff0d;
    case Qt::Key_Pause: return 0xff13;
    case Qt::Key_ScrollLock: return 0xff14;
    case Qt::Key_SysReq: return 0xff15;
    case Qt::Key_Escape: return 0xff1b;
    case Qt::Key_Home: return 0xff50;
    case Qt::Key_Left: return 0xff51;
    case Qt::Key_Up: return 0xff52;
    case Qt::Key_Right: return 0xff53;
    case Qt::Key_Down: return 0xff54;
    case Qt::Key_PageUp: return 0xff55;
    case Qt::Key_PageDown: return 0xff56;
    case Qt::Key_End: return 0xff57;
    case Qt::Key_Print: return 0xff61;
    case Qt::Key_Insert: return 0xff63;
    case Qt::Key_Menu: return 0xff67;
    case Qt::Key_NumLock: return 0xff7f;
    case Qt::Key_Enter: return 0xff8d;
    case Qt::Key_Shift: return rightShift ? 0xffe2 : 0xffe1;
    case Qt::Key_Control: return extended ? 0xffe4 : 0xffe3;
    case Qt::Key_CapsLock: return 0xffe5;
    case Qt::Key_Alt: return extended ? 0xffea : 0xffe9;
    case Qt::Key_Meta: return rightMeta ? 0xffec : 0xffeb;
    case Qt::Key_AltGr: return 0xfe03;
    case Qt::Key_Delete: return 0xffff;
    default: break;
    }

    const auto characters = event.text().toUcs4();
    if (characters.size() == 1 && characters.front() >= 0x20 && characters.front() != 0x7f) {
        const quint32 scalar = characters.front();
        return scalar <= 0xff ? scalar : (0x01000000 | scalar);
    }
    if (key >= Qt::Key_A && key <= Qt::Key_Z) {
        return key - Qt::Key_A + 'a';
    }
    return key >= 0x20 && key < 0x7f ? quint32(key) : 0;
}

quint64 keyIdentity(const QKeyEvent &event)
{
    // Use the physical scan code when available. Modifier changes can change
    // the logical key or text Qt reports between press and release.
    const quint32 scanCode = event.nativeScanCode();
    return scanCode ? scanCode : ((quint64(1) << 32) | quint32(event.key()));
}

} // namespace

VmConsole::VmConsole(QWidget *parent)
    : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setAttribute(Qt::WA_OpaquePaintEvent);
    m_handshakeTimer.setSingleShot(true);
#ifdef Q_OS_WIN
    connect(&m_desktopPoll, &QTimer::timeout, this, &VmConsole::pollDesktop);
    connect(&m_desktopWake, &QWinEventNotifier::activated, this, &VmConsole::pollDesktop);
#endif
    connect(&m_handshakeTimer, &QTimer::timeout, this, [this] {
        fail(tr("等待 QEMU 控制台握手超时。"));
    });
}

VmConsole::~VmConsole()
{
#ifdef Q_OS_WIN
    closeDesktopWake();
#endif
    if (m_socket) {
        // QAbstractSocket can emit disconnected while QObject destroys its children.
        m_socket->disconnect(this);
        m_socket->abort();
    }
}

QSize VmConsole::frameSize() const
{
#ifdef Q_OS_WIN
    if (m_usingGpu) return m_gpu.frameSize();
#endif
    return m_framebuffer.size();
}

QImage VmConsole::snapshot()
{
#ifdef Q_OS_WIN
    if (m_usingGpu) return m_gpu.snapshot();
#endif
    return m_framebuffer;
}

#ifdef Q_OS_WIN
bool VmConsole::publishRecording(const QByteArray &id)
{
    return m_connected && m_gpu.publishRecording(id, m_usingGpu ? nullptr : &m_framebuffer);
}

void VmConsole::closeDesktopWake()
{
    if (auto handle = m_desktopWake.handle()) {
        m_desktopWake.setEnabled(false);
        m_desktopWake.setHandle(nullptr);
        CloseHandle(handle);
    }
}

void VmConsole::pollDesktop()
{
    if (!m_connected || m_framebuffer.isNull()) return;
    const auto key = m_notice.next(m_desktopView);
    if (!key.isEmpty()) {
        // RFB DesktopSize is deferred while pixel requests are suspended.
        // The new NT texture is authoritative for live display and input.
        const auto previous = frameSize();
        const auto result = m_gpu.consume(key, QSize());
        if (result == WinGpuView::Result::Ready) {
            if (m_waitingForRaw || !m_usingGpu)
                qCDebug(desktopLog) << "DWM ready, cancelled pending RFB:" << m_waitingForRaw;
            m_waitingForRaw = false;
            m_missingRaw = {};
            if (previous != m_gpu.frameSize()) m_lastPointer = UnsetPointer;
            m_lastDesktop.start();
            if (!std::exchange(m_usingGpu, true)) {
                // Keep a timer for idle detection, missed notifications and
                // older renderers. New frames normally wake Qt immediately.
                m_desktopPoll.start(16);
                emit transportChanged();
            }
            ++m_revision;
            update();
            return;
        }
        // The producer may replace an unread frame or publish a notice for a
        // frame already consumed. A busy mutex is not a lost desktop.
        qCDebug(desktopLog) << "DWM read missed, busy:" << (result == WinGpuView::Result::Busy);
        if (m_usingGpu && (result == WinGpuView::Result::Failed || m_lastDesktop.hasExpired(2000)))
            fallbackGpu();
        return;
    }
    if (m_usingGpu && m_lastDesktop.hasExpired(2000)) fallbackGpu();
}

void VmConsole::fallbackGpu()
{
    if (!m_desktopView.isEmpty() && m_usingGpu) {
        // Keep presenting the last complete texture until RFB has supplied
        // every pixel. An outstanding incremental update may arrive first.
        if (m_waitingForRaw) return;
        qCDebug(desktopLog) << "Requesting RFB after" << m_lastDesktop.elapsed() << "ms";
        m_waitingForRaw = true;
        m_missingRaw = m_framebuffer.rect();
        sendEncodings();
        requestFramebuffer(false);
        return;
    }
    m_gpu.reset();
    if (!m_desktopView.isEmpty()) m_desktopPoll.start(100);
    m_usingGpu = m_preferGpu = false;
    m_framebuffer.fill(Qt::black);
    emit transportChanged();
    sendEncodings();
    requestFramebuffer(false);
}
#endif

void VmConsole::connectToLocalHost(quint16 port, bool preferShared, bool preferGpu,
                                   const QByteArray &desktopView)
{
    disconnectFromHost();
#ifdef Q_OS_WIN
    if (preferGpu && desktopView.size() == 16) m_desktopView = desktopView;
    m_preferShared = preferShared && m_desktopView.isEmpty();
    m_wantGpu = m_preferGpu = m_preferShared && preferGpu;
#else
    Q_UNUSED(desktopView);
    Q_UNUSED(preferShared);
    Q_UNUSED(preferGpu);
#endif
    if (port == 0) {
        emit connectionError(tr("控制台端口无效。"));
        return;
    }

    auto *socket = new QTcpSocket(this);
    m_socket = socket;
    socket->setProxy(QNetworkProxy::NoProxy);
    socket->setReadBufferSize(SocketReadBufferBytes);
    connect(socket, &QTcpSocket::connected, this, [socket] {
        socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    });
    connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
        while (m_socket == socket && readMessage()) {
        }
    });
    connect(socket, &QTcpSocket::errorOccurred, this, [this, socket](QAbstractSocket::SocketError error) {
        if (m_socket == socket && (error != QAbstractSocket::RemoteHostClosedError || !m_connected)) {
            fail(tr("无法连接 QEMU 控制台。%1").arg(socket->errorString()));
        }
    });
    connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
        if (m_socket == socket) {
            closeSocket(false);
        }
    });
    m_handshakeTimer.start(5000);
    socket->connectToHost(QHostAddress::LocalHost, port);
    update();
}

void VmConsole::disconnectFromHost()
{
    releaseInput();
    closeSocket(true);
}

bool VmConsole::isConnected() const
{
    return m_connected;
}

void VmConsole::closeSocket(bool graceful)
{
    auto *socket = std::exchange(m_socket, nullptr);
    if (socket) {
        socket->disconnect(this);
        if (graceful && socket->state() == QAbstractSocket::ConnectedState) {
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            socket->disconnectFromHost();
        } else {
            socket->abort();
            socket->deleteLater();
        }
    }

    m_handshakeTimer.stop();
    m_phase = Phase::Version;
    m_framebuffer = {};
    m_revision = 0;
    m_usingShared = false;
#ifdef Q_OS_WIN
    m_sharedReader.reset();
    m_desktopPoll.stop();
    closeDesktopWake();
    m_desktopView.clear();
    m_waitingForRaw = false;
    m_missingRaw = {};
    m_notice.reset();
    m_gpu.reset();
    m_usingGpu = m_wantGpu = m_preferGpu = m_refreshAfterRaw = false;
    m_preferShared = false;
#endif
    m_pressedKeys.clear();
    m_absolutePointer = true;
    m_lastPointer = UnsetPointer;
    m_buttons = 0;
    m_wheelRemainder = 0;
    update();
    if (std::exchange(m_connected, false)) {
        emit connectedChanged(false);
    }
}

void VmConsole::fail(const QString &message)
{
    if (m_socket) {
        closeSocket(false);
        emit connectionError(message);
    }
}

void VmConsole::send(const QByteArray &message)
{
    if (!m_socket || m_socket->state() != QAbstractSocket::ConnectedState) {
        return;
    }
    if (m_socket->bytesToWrite() + message.size() > SocketWriteBufferBytes ||
        m_socket->write(message) != message.size()) {
        fail(tr("QEMU 控制台无法继续接收数据。"));
    }
}

bool VmConsole::readMessage()
{
    const auto available = m_socket->bytesAvailable();
    switch (m_phase) {
    case Phase::Version:
        if (available < 12) {
            return false;
        }
        if (m_socket->read(12) != RfbVersion) {
            fail(tr("QEMU 控制台需要 RFB 3.8 协议。"));
            return false;
        }
        m_phase = Phase::SecurityTypes;
        send(RfbVersion);
        return true;

    case Phase::SecurityTypes: {
        if (available < 1) {
            return false;
        }
        const quint8 count = quint8(m_socket->peek(1).front());
        if (available < 1 + count) {
            return false;
        }
        m_socket->skip(1);
        if (!m_socket->read(count).contains(char(1))) {
            fail(tr("QEMU 控制台需要启用本机免认证 VNC。"));
            return false;
        }
        m_phase = Phase::SecurityResult;
        send(QByteArray(1, char(1)));
        return true;
    }

    case Phase::SecurityResult:
        if (available < 4) {
            return false;
        }
        if (readU32(m_socket->read(4), 0) != 0) {
            fail(tr("QEMU 控制台拒绝连接。"));
            return false;
        }
        m_phase = Phase::ServerInit;
        send(QByteArray(1, char(1))); // Share the display with other local viewers.
        return true;

    case Phase::ServerInit: {
        if (available < 24) {
            return false;
        }
        const QByteArray header = m_socket->read(24);
        m_metadataBytes = readU32(header, 20);
        if (m_metadataBytes > MaxMetadataBytes) {
            fail(tr("QEMU 控制台发送了过长的桌面名称。"));
            return false;
        }
        if (!resizeFramebuffer(readU16(header, 0), readU16(header, 2))) {
            return false;
        }
        m_phase = Phase::ServerName;
        return true;
    }

    case Phase::ServerName:
        if (!discardMetadata()) {
            return false;
        }
        finishHandshake();
        return true;

    case Phase::ServerMessage:
        return readServerMessage();

    case Phase::Rectangle:
        return readRectangle();

    case Phase::RawPixels:
        return readRawRow();

#ifdef Q_OS_WIN
    case Phase::GpuNotice:
        if (available < 16) return false;
        if (m_gpu.consume(m_socket->read(16), m_framebuffer.size()) != WinGpuView::Result::Ready) {
            m_phase = Phase::ServerMessage;
            fallbackGpu();
            return true;
        }
        if (!m_usingGpu) {
            m_usingGpu = true;
            emit transportChanged();
        }
        m_updateHasPixels = true;
        finishRectangle();
        return true;
    case Phase::SharedNotice:
        if (available < WinFrameReader::NoticeBytes) {
            return false;
        }
        if (!m_sharedReader.consume(m_socket->read(WinFrameReader::NoticeBytes), m_framebuffer)) {
            // A stale, truncated or inaccessible view cannot be used as a delta base.
            m_sharedReader.reset();
            m_preferShared = false;
            m_framebuffer.fill(Qt::black);
            setUsingShared(false);
            m_phase = Phase::ServerMessage;
            sendEncodings();
            requestFramebuffer(false);
            return true;
        }
        setUsingShared(true);
        m_updateHasPixels = true;
        finishRectangle();
        return true;
#endif

    case Phase::ServerCutText:
        if (!discardMetadata()) {
            return false;
        }
        m_phase = Phase::ServerMessage;
        return true;
    }
    return false;
}

bool VmConsole::discardMetadata()
{
    if (m_metadataBytes != 0) {
        const qint64 count = qMin(m_metadataBytes, m_socket->bytesAvailable());
        if (count == 0) {
            return false;
        }
        if (m_socket->skip(count) != count) {
            fail(tr("无法读取 QEMU 控制台消息。"));
            return false;
        }
        m_metadataBytes -= count;
    }
    return m_metadataBytes == 0;
}

void VmConsole::finishHandshake()
{
    m_phase = Phase::ServerMessage;
    const QByteArray pixelFormat = QByteArray::fromHex("000000002018000100ff00ff00ff100800000000");
    send(pixelFormat); // 32-bit little endian, 24-bit RGB, B/G/R shifts 0/8/16.

    sendEncodings();
    requestFramebuffer(false);

    if (m_socket) {
        m_handshakeTimer.stop();
        m_connected = true;
#ifdef Q_OS_WIN
        if (!m_desktopView.isEmpty()) {
            const auto name = QStringLiteral("Local\\EVQWake-") + QString::fromLatin1(m_desktopView.toHex());
            if (auto handle = CreateEventW(nullptr, FALSE, FALSE, reinterpret_cast<LPCWSTR>(name.utf16()))) {
                m_desktopWake.setHandle(handle);
                m_desktopWake.setEnabled(true);
            }
            m_desktopPoll.start(100);
        }
#endif
        update();
        emit connectedChanged(true);
    }
}

void VmConsole::sendEncodings()
{
    QList<qint32> choices{RawEncoding, DesktopSizeEncoding, QemuPointerModeEncoding};
#ifdef Q_OS_WIN
    if (m_preferShared) {
        choices.prepend(WinFrameReader::Encoding);
        if (m_preferGpu) choices.prepend(WinGpuView::Encoding);
    }
#endif
    QByteArray encodings(4 + choices.size() * 4, '\0');
    encodings[0] = 2;
    qToBigEndian<quint16>(choices.size(), encodings.data() + 2);
    for (qsizetype i = 0; i < choices.size(); ++i) {
        qToBigEndian<qint32>(choices[i], encodings.data() + 4 + i * 4);
    }
    send(encodings);
}

void VmConsole::setUsingShared(bool active)
{
    if (std::exchange(m_usingShared, active) != active) {
        emit transportChanged();
    }
}

bool VmConsole::readServerMessage()
{
    if (!m_socket->bytesAvailable()) {
        return false;
    }
    switch (quint8(m_socket->peek(1).front())) {
    case 0: { // FramebufferUpdate
        if (m_socket->bytesAvailable() < 4) {
            return false;
        }
        const QByteArray header = m_socket->read(4);
        m_remainingRectangles = readU16(header, 2);
        m_updateHasPixels = m_remainingRectangles == 0;
        m_resized = false;
        if (m_remainingRectangles == 0) {
            finishUpdate();
        } else {
            m_phase = Phase::Rectangle;
        }
        return true;
    }
    case 2: // Bell
        m_socket->skip(1);
        return true;
    case 3: { // Clipboard synchronization uses a separate opt-in channel.
        if (m_socket->bytesAvailable() < 8) {
            return false;
        }
        m_metadataBytes = readU32(m_socket->read(8), 4);
        if (m_metadataBytes > MaxMetadataBytes) {
            fail(tr("QEMU 控制台发送了过长的剪贴板消息。"));
            return false;
        }
        m_phase = Phase::ServerCutText;
        return true;
    }
    default:
        fail(tr("QEMU 控制台发送了无法识别的消息。"));
        return false;
    }
}

bool VmConsole::readRectangle()
{
    if (m_socket->bytesAvailable() < 12) {
        return false;
    }
    const QByteArray header = m_socket->read(12);
    const int x = readU16(header, 0);
    const int y = readU16(header, 2);
    const int width = readU16(header, 4);
    const int height = readU16(header, 6);
    const qint32 encoding = qFromBigEndian<qint32>(header.constData() + 8);
    switch (encoding) {
#ifdef Q_OS_WIN
    case WinGpuView::Encoding:
        if (!m_preferGpu || m_remainingRectangles != 1 || x || y
            || QSize(width, height) != m_framebuffer.size()) {
            fail(tr("共享纹理通知不匹配。"));
            return false;
        }
        m_phase = Phase::GpuNotice;
        return true;
    case WinFrameReader::Encoding:
        if (!m_preferShared || m_remainingRectangles != 1 || x || y
            || QSize(width, height) != m_framebuffer.size()) {
            fail(tr("共享画面通知与控制台状态不匹配。"));
            return false;
        }
        m_preferGpu = false;
        m_phase = Phase::SharedNotice;
        return true;
#endif
    case RawEncoding:
#ifdef Q_OS_WIN
        if (m_preferGpu) m_refreshAfterRaw = true;
#endif
        setUsingShared(false);
        m_rectangle = QRect(x, y, width, height);
        if (m_rectangle.isEmpty() || !m_framebuffer.rect().contains(m_rectangle)) {
            fail(tr("QEMU 控制台发送了超出画面范围的像素数据。"));
            return false;
        }
        m_nextRow = 0;
        m_phase = Phase::RawPixels;
        return true;

    case DesktopSizeEncoding:
        if (!resizeFramebuffer(width, height)) {
            return false;
        }
        m_resized = true;
        finishRectangle();
        return true;

    case QemuPointerModeEncoding: {
        const bool absolute = x == 1;
        if (absolute != m_absolutePointer) {
            m_absolutePointer = absolute;
            m_lastPointer = UnsetPointer;
        }
        finishRectangle();
        return true;
    }

    default:
        fail(tr("QEMU 控制台发送了无法识别的画面编码。"));
        return false;
    }
}

bool VmConsole::readRawRow()
{
    const qint64 bytes = m_rectangle.width() * sizeof(QRgb);
    if (m_socket->bytesAvailable() < bytes) {
        return false;
    }
    auto *pixels = reinterpret_cast<QRgb *>(m_framebuffer.scanLine(m_rectangle.y() + m_nextRow));
    auto *row = reinterpret_cast<char *>(pixels + m_rectangle.x());
    if (m_socket->read(row, bytes) != bytes) {
        fail(tr("无法读取 QEMU 控制台的画面数据。"));
        return false;
    }
    for (int x = m_rectangle.x(); x <= m_rectangle.right(); ++x) {
        pixels[x] = qFromLittleEndian<quint32>(pixels + x) | 0xff000000u;
    }
    if (++m_nextRow == m_rectangle.height()) {
#ifdef Q_OS_WIN
        if (m_waitingForRaw) m_missingRaw -= m_rectangle;
#endif
        m_updateHasPixels = true;
        finishRectangle();
    }
    return true;
}

bool VmConsole::resizeFramebuffer(int width, int height)
{
    if (width <= 0 || height <= 0 || width > MaxFramebufferDimension ||
        height > MaxFramebufferDimension || width * height > MaxFramebufferPixels) {
        fail(tr("QEMU 控制台发送了无效或过大的画面尺寸。"));
        return false;
    }
#ifdef Q_OS_WIN
    if (m_desktopView.isEmpty()) {
        m_gpu.reset();
        if (std::exchange(m_usingGpu, false)) emit transportChanged();
    }
#endif
    m_framebuffer = QImage(width, height, QImage::Format_RGB32);
    if (m_framebuffer.isNull()) {
        fail(tr("无法为 QEMU 控制台分配画面内存。"));
        return false;
    }
    m_framebuffer.fill(Qt::black);
#ifdef Q_OS_WIN
    if (m_waitingForRaw) m_missingRaw = m_framebuffer.rect();
#endif
    m_lastPointer = UnsetPointer;
    return true;
}

void VmConsole::finishRectangle()
{
    if (--m_remainingRectangles == 0) {
        finishUpdate();
    } else {
        m_phase = Phase::Rectangle;
    }
}

void VmConsole::finishUpdate()
{
    m_phase = Phase::ServerMessage;
#ifdef Q_OS_WIN
    if (m_waitingForRaw) {
        if (!m_missingRaw.isEmpty()) {
            if (m_resized || m_updateHasPixels) requestFramebuffer(false);
            return;
        }
        qCDebug(desktopLog) << "RFB complete after" << m_lastDesktop.elapsed() << "ms";
        m_waitingForRaw = m_usingGpu = false;
        m_gpu.reset();
        m_desktopPoll.start(100);
        emit transportChanged();
    }
    if (!m_desktopView.isEmpty() && m_usingGpu) return;
    if (std::exchange(m_refreshAfterRaw, false)) {
        fallbackGpu();
        return;
    }
#endif
#ifdef Q_OS_WIN
    // Firmware can transiently return Raw while switching the VGA mode.
    if (m_resized && m_wantGpu && !m_preferGpu) {
        m_preferShared = m_preferGpu = true;
        sendEncodings();
    }
#endif
    if (m_updateHasPixels) ++m_revision;
    if (m_updateHasPixels || m_resized) {
        update();
        requestFramebuffer(!m_resized);
    }
}

void VmConsole::requestFramebuffer(bool incremental)
{
#ifdef Q_OS_WIN
    // Finish the outstanding raw reply, but stop requesting pixels while DWM
    // is publishing. Keyboard and pointer events still use the same socket.
    if (!m_desktopView.isEmpty() && m_usingGpu && !m_waitingForRaw) return;
#endif
    QByteArray request(10, '\0');
    request[0] = 3;
    request[1] = incremental;
    qToBigEndian<quint16>(m_framebuffer.width(), request.data() + 6);
    qToBigEndian<quint16>(m_framebuffer.height(), request.data() + 8);
    send(request);
}

QRect VmConsole::pictureRect() const
{
    const QRect content = contentsRect();
    const QSize size = frameSize().scaled(content.size(), Qt::KeepAspectRatio);
    QRect picture(QPoint(), size);
    picture.moveCenter(content.center());
    return picture;
}

void VmConsole::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.fillRect(rect(), QColor(12, 17, 24));
    if (m_connected && !m_framebuffer.isNull()) {
        const QRect picture = pictureRect();
#ifdef Q_OS_WIN
        if (m_usingGpu) {
            painter.end();
            if (!m_gpu.present(this, picture)) fallbackGpu();
            return;
        }
#endif
        painter.setRenderHint(QPainter::SmoothPixmapTransform, picture.width() < m_framebuffer.width());
        painter.drawImage(picture, m_framebuffer);
    } else {
        painter.setPen(QColor(148, 163, 184));
        painter.drawText(rect(), Qt::AlignCenter, m_socket ? tr("正在连接控制台…") : tr("控制台未连接"));
    }
}

bool VmConsole::event(QEvent *event)
{
    if (m_connected && event->type() == QEvent::ShortcutOverride) {
        event->accept();
        return true;
    }
    return QWidget::event(event);
}

bool VmConsole::focusNextPrevChild(bool next)
{
    return !m_connected && QWidget::focusNextPrevChild(next);
}

void VmConsole::focusOutEvent(QFocusEvent *event)
{
    releaseInput();
    QWidget::focusOutEvent(event);
}

void VmConsole::leaveEvent(QEvent *event)
{
    if (!m_absolutePointer && !m_buttons) {
        m_lastPointer = UnsetPointer;
    }
    QWidget::leaveEvent(event);
}

void VmConsole::keyPressEvent(QKeyEvent *event)
{
    if (!m_connected) {
        QWidget::keyPressEvent(event);
        return;
    }
    const quint64 identity = keyIdentity(*event);
    if (!event->isAutoRepeat() && !m_pressedKeys.contains(identity)) {
        const quint32 keysym = keysymFor(*event);
        if (keysym) {
            m_pressedKeys.insert(identity, keysym);
            sendKey(keysym, true);
        }
    }
    event->accept();
}

void VmConsole::keyReleaseEvent(QKeyEvent *event)
{
    if (!m_connected) {
        QWidget::keyReleaseEvent(event);
        return;
    }
    if (!event->isAutoRepeat()) {
        const quint32 keysym = m_pressedKeys.take(keyIdentity(*event));
        if (keysym) {
            sendKey(keysym, false);
        }
    }
    event->accept();
}

void VmConsole::sendKey(quint32 keysym, bool pressed)
{
    QByteArray message(8, '\0');
    message[0] = 4;
    message[1] = pressed;
    qToBigEndian<quint32>(keysym, message.data() + 4);
    send(message);
}

QPoint VmConsole::pointerPosition(QPointF position) const
{
    const QRect picture = pictureRect();
    const QPointF local = position - picture.topLeft();
    const auto size = frameSize();
    return QPoint(qBound(0, int(local.x() * size.width() / picture.width()), size.width() - 1),
                  qBound(0, int(local.y() * size.height() / picture.height()), size.height() - 1));
}

void VmConsole::sendPointer(QPoint position, quint8 buttons)
{
    QPoint wirePosition = position;
    if (!m_absolutePointer) {
        const QPoint movement = m_lastPointer == UnsetPointer ? QPoint() : position - m_lastPointer;
        wirePosition = QPoint(RelativePointerOrigin, RelativePointerOrigin) + movement;
    }
    m_lastPointer = position;
    QByteArray message(6, '\0');
    message[0] = 5;
    message[1] = char(buttons);
    qToBigEndian<quint16>(wirePosition.x(), message.data() + 2);
    qToBigEndian<quint16>(wirePosition.y(), message.data() + 4);
    send(message);
}

void VmConsole::mousePressEvent(QMouseEvent *event)
{
    const quint8 button = pointerButton(event->button());
    if (!m_connected || !button || !pictureRect().contains(event->position().toPoint())) {
        QWidget::mousePressEvent(event);
        return;
    }
    setFocus(Qt::MouseFocusReason);
    m_buttons |= button;
    sendPointer(pointerPosition(event->position()), m_buttons);
    event->accept();
}

void VmConsole::mouseReleaseEvent(QMouseEvent *event)
{
    const quint8 button = pointerButton(event->button());
    if (!m_connected || !(m_buttons & button)) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    m_buttons &= ~button;
    const QPoint pointer = pictureRect().isEmpty() ? m_lastPointer : pointerPosition(event->position());
    sendPointer(pointer == UnsetPointer ? QPoint() : pointer, m_buttons);
    event->accept();
}

void VmConsole::mouseMoveEvent(QMouseEvent *event)
{
    const QRect picture = pictureRect();
    if (!m_connected || picture.isEmpty()) {
        QWidget::mouseMoveEvent(event);
        return;
    }
    if (m_buttons || picture.contains(event->position().toPoint())) {
        sendPointer(pointerPosition(event->position()), m_buttons);
        event->accept();
    } else if (!m_absolutePointer) {
        m_lastPointer = UnsetPointer;
    }
}

void VmConsole::wheelEvent(QWheelEvent *event)
{
    const int vertical = event->angleDelta().y();
    if (!m_connected || !vertical || !pictureRect().contains(event->position().toPoint())) {
        QWidget::wheelEvent(event);
        return;
    }
    m_wheelRemainder += qBound(-960, vertical, 960);
    const int steps = m_wheelRemainder / 120;
    m_wheelRemainder %= 120;
    const quint8 wheelButton = steps > 0 ? 8 : 16;
    const QPoint pointer = pointerPosition(event->position());
    for (int step = 0; step < qAbs(steps) && m_connected; ++step) {
        sendPointer(pointer, m_buttons | wheelButton);
        sendPointer(pointer, m_buttons);
    }
    event->accept();
}

void VmConsole::releaseInput()
{
    const auto pressed = std::exchange(m_pressedKeys, {});
    for (quint32 keysym : pressed) {
        sendKey(keysym, false);
    }
    if (std::exchange(m_buttons, 0)) {
        sendPointer(m_lastPointer == UnsetPointer ? QPoint() : m_lastPointer, 0);
    }
    m_lastPointer = UnsetPointer;
    m_wheelRemainder = 0;
}

} // namespace launcher
