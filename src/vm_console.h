#pragma once

#include <QHash>
#include <QImage>
#include <QTimer>
#include <QWidget>

class QTcpSocket;

namespace launcher {

class VmConsole : public QWidget {
    Q_OBJECT

public:
    explicit VmConsole(QWidget *parent = nullptr);
    ~VmConsole() override;

    void connectToLocalHost(quint16 port);
    void disconnectFromHost();
    bool isConnected() const;

signals:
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
        ServerMessage, Rectangle, RawPixels, ServerCutText
    };

    bool readMessage();
    bool readServerMessage();
    bool readRectangle();
    bool readRawRow();
    bool discardMetadata();
    bool resizeFramebuffer(int width, int height);
    void finishHandshake();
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
