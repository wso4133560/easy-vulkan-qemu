#pragma once

#include "win_frame_reader.h"
#include "win_gpu_view.h"

#include <QHash>
#include <QElapsedTimer>
#include <QImage>
#include <QTimer>
#include <QWidget>
#ifdef Q_OS_WIN
#include <QRegion>
#include <QWinEventNotifier>
#endif

class QTcpSocket;

namespace launcher {

class VmConsole : public QWidget {
    Q_OBJECT

public:
    explicit VmConsole(QWidget *parent = nullptr);
    ~VmConsole() override;

    void connectToLocalHost(quint16 port, bool preferShared = false, bool preferGpu = false,
                            const QByteArray &desktopView = {});
    bool usingGpuFrames() const { return m_usingGpu; }
    QSize frameSize() const;
#ifdef Q_OS_WIN
    bool hasDesktopView() const { return !m_desktopView.isEmpty(); }
    bool publishRecording(const QByteArray &id);
    void releaseRecording() { m_gpu.releaseRecording(); }
#endif
    QImage snapshot();
    quint64 frameRevision() const { return m_revision; }
    bool usingSharedFrames() const { return m_usingShared; }
    void disconnectFromHost();
    bool isConnected() const;

signals:
    void transportChanged();
    void connectedChanged(bool connected);
    void connectionError(const QString &message);

protected:
    bool event(QEvent *event) override;
    bool focusNextPrevChild(bool next) override;
    void paintEvent(QPaintEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private:
    enum class Phase {
        Version, SecurityTypes, SecurityResult, ServerInit, ServerName,
        ServerMessage, Rectangle, RawPixels, ServerCutText,
#ifdef Q_OS_WIN
        SharedNotice, GpuNotice,
#endif
    };

    bool readMessage();
    bool readServerMessage();
    bool readRectangle();
    bool readRawRow();
    bool discardMetadata();
    bool resizeFramebuffer(int width, int height);
    void finishHandshake();
    void sendEncodings();
    void setUsingShared(bool active);
    void finishRectangle();
    void finishUpdate();
    void requestFramebuffer(bool incremental);
    void send(const QByteArray &message);
    void closeSocket(bool graceful);
    void fail(const QString &message);

    QRect pictureRect() const;
    void sendKey(quint32 keysym, bool pressed);
    void sendPointer(QPoint position, quint8 buttons);
    QPoint pointerPosition(QPointF position) const;
    void releaseInput();

    QTcpSocket *m_socket = nullptr;
    QTimer m_handshakeTimer;
    Phase m_phase = Phase::Version;
    QImage m_framebuffer;
    bool m_usingShared = false;
    bool m_usingGpu = false;
    quint64 m_revision = 0;
#ifdef Q_OS_WIN
    bool m_preferShared = false;
    WinFrameReader m_sharedReader;
    WinGpuView m_gpu;
    WinDesktopNotice m_notice;
    QTimer m_desktopPoll;
    QWinEventNotifier m_desktopWake;
    void closeDesktopWake();
    QElapsedTimer m_lastDesktop;
    bool m_waitingForRaw = false;
    QRegion m_missingRaw;
    QByteArray m_desktopView;
    void pollDesktop();
    bool m_preferGpu = false;
    bool m_wantGpu = false;
    bool m_refreshAfterRaw = false;
    void fallbackGpu();
#endif
    QRect m_rectangle;
    int m_nextRow = 0;
    int m_remainingRectangles = 0;
    qint64 m_metadataBytes = 0;
    bool m_connected = false;
    bool m_updateHasPixels = false;
    bool m_resized = false;
    bool m_absolutePointer = true;
    QPoint m_lastPointer{-1, -1};
    quint8 m_buttons = 0;
    int m_wheelRemainder = 0;
    QHash<quint64, quint32> m_pressedKeys;
};

} // namespace launcher
