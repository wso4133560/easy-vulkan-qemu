#pragma once

#include "../guest/clipboard/protocol.h"
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

namespace launcher {
class ClipboardChannel final : public QObject {
    Q_OBJECT
public:
    ClipboardChannel();
    quint16 listen();
    void setPid(qint64 pid);
    void close();
    bool ready() const { return m_ready; }
    void enable(bool enabled);
    bool sendText(const QString &text);
signals:
    void readyChanged();
    void textReceived(const QString &text);
private:
    void acceptPeer();
    void receive();
    QTcpServer m_server;
    QTcpSocket *m_peer = nullptr;
    QTimer m_timeout;
    qint64 m_pid = 0;
    bool m_enabled = false;
    bool m_ready = false;
    evqclip::Lines m_lines;
};
}
