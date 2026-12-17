#include "clipboard_channel.h"
#include <QNetworkProxy>
#ifdef Q_OS_WIN
#include <winsock2.h>
#include <qt_windows.h>
#include <iphlpapi.h>
#endif

namespace launcher {
namespace {
// Verify the client end of the exact loopback connection before exchanging text.
bool fromQemu(QTcpSocket *peer, qint64 pid)
{
#ifdef Q_OS_WIN
    DWORD size = 0;
    if (pid <= 0 || !peer->peerAddress().isLoopback()) return false;
    if (GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0)
        != ERROR_INSUFFICIENT_BUFFER) return false;
    QByteArray data(size + 8192, Qt::Uninitialized);
    size = DWORD(data.size());
    auto *table = reinterpret_cast<MIB_TCPTABLE_OWNER_PID *>(data.data());
    if (GetExtendedTcpTable(table, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0)
        != NO_ERROR) return false;
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const auto &r = table->table[i];
        if (r.dwOwningPid == pid && r.dwState == MIB_TCP_STATE_ESTAB &&
            ntohl(r.dwLocalAddr) == INADDR_LOOPBACK && ntohl(r.dwRemoteAddr) == INADDR_LOOPBACK &&
            ntohs(u_short(r.dwLocalPort)) == peer->peerPort() &&
            ntohs(u_short(r.dwRemotePort)) == peer->localPort()) return true;
    }
#else
    Q_UNUSED(peer);
    Q_UNUSED(pid);
#endif
    return false;
}
}

ClipboardChannel::ClipboardChannel()
{
    m_server.setProxy(QNetworkProxy::NoProxy);
    connect(&m_server, &QTcpServer::newConnection, this, &ClipboardChannel::acceptPeer);
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, [this] {
        m_ready = m_enabled = false;
        emit readyChanged();
    });
}

quint16 ClipboardChannel::listen()
{
    close();
    return m_server.listen(QHostAddress::LocalHost, 0) ? m_server.serverPort() : 0;
}

void ClipboardChannel::setPid(qint64 pid)
{
    m_pid = pid;
    acceptPeer();
}

void ClipboardChannel::acceptPeer()
{
    if (!m_pid) return;
    while (m_server.hasPendingConnections()) {
        auto *s = m_server.nextPendingConnection();
        if (m_peer || !fromQemu(s, m_pid)) {
            s->abort();
            s->deleteLater();
            continue;
        }
        m_peer = s;
        m_server.close();
        s->setReadBufferSize(65536);
        connect(s, &QTcpSocket::readyRead, this, &ClipboardChannel::receive);
        connect(s, &QTcpSocket::disconnected, this, &ClipboardChannel::close);
        receive();
    }
}

void ClipboardChannel::close()
{
    m_timeout.stop();
    m_server.close();
    if (m_peer) {
        m_peer->disconnect(this);
        m_peer->abort();
        m_peer->deleteLater();
        m_peer = nullptr;
    }
    m_lines = {};
    m_pid = 0;
    m_enabled = false;
    if (m_ready) {
        m_ready = false;
        emit readyChanged();
    }
}

void ClipboardChannel::enable(bool enabled)
{
    m_enabled = enabled && m_ready && m_peer;
    if (m_ready && m_peer) m_peer->write(m_enabled ? "EVQON1\n" : "EVQOFF1\n");
}

void ClipboardChannel::receive()
{
    const auto bytes = m_peer->readAll();
    m_lines.feed({bytes.constData(), size_t(bytes.size())}, [this](const std::string &line) {
        if (line == "EVQHELLO1") {
            m_timeout.start(5000);
            if (!m_ready) {
                m_ready = true;
                emit readyChanged();
            }
            if (m_peer && m_peer->bytesToWrite() < 65536) enable(m_enabled);
        } else if (m_enabled) {
            const auto text = evqclip::unpack(line);
            const auto utf8 = QByteArray::fromStdString(text);
            if (!utf8.isEmpty() && utf8.isValidUtf8()) emit textReceived(QString::fromUtf8(utf8));
        }
    });
}

bool ClipboardChannel::sendText(const QString &text)
{
    if (!m_enabled || !m_peer || m_peer->bytesToWrite() > 65536 ||
        text.size() > qsizetype(evqclip::limit)) return false;
    const auto bytes = evqclip::packet(text.toUtf8().toStdString());
    return !bytes.empty() && m_peer->write(bytes.data(), qint64(bytes.size())) == qint64(bytes.size());
}
}
