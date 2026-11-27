#include "qmp_client.h"

#include <QHostAddress>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QPointer>
#include <QTcpSocket>
#include <QTimer>

#include <utility>

namespace launcher {
namespace {

constexpr int responseTimeoutMs = 5000;
constexpr qint64 maximumFrameBytes = 16 * 1024 * 1024;
const QString capabilitiesId = QStringLiteral("qmp-capabilities");

QJsonObject errorResponse(const QString &id, const QString &errorClass, const QString &description)
{
    return {{QStringLiteral("id"), id},
            {QStringLiteral("error"), QJsonObject{{QStringLiteral("class"), errorClass},
                                                  {QStringLiteral("desc"), description}}}};
}

} // namespace

QmpClient::QmpClient(QObject *parent) : QObject(parent)
{
}

void QmpClient::connectToHost(quint16 port)
{
    if (port == 0) {
        emit connectionError(tr("QMP 端口必须大于 0。"));
        return;
    }

    const auto generation = ++m_connectionGeneration;
    const QPointer<QmpClient> self(this);
    closeSession();
    if (!self || generation != m_connectionGeneration) {
        return;
    }

    auto *socket = new QTcpSocket(this);
    m_socket = socket;
    socket->setProxy(QNetworkProxy::NoProxy);
    socket->setReadBufferSize(maximumFrameBytes + 1);
    connect(socket, &QTcpSocket::readyRead, this, [this, socket] { readMessages(socket); });
    connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
        const QPointer<QmpClient> self(this);
        readMessages(socket);
        if (self && socket == m_socket) {
            closeSession(tr("QMP 连接已断开。"));
        }
    });
    connect(socket, &QTcpSocket::errorOccurred, this, [this, socket](QAbstractSocket::SocketError error) {
        if (socket == m_socket && error != QAbstractSocket::RemoteHostClosedError) {
            closeSession(tr("QMP 连接错误：%1").arg(socket->errorString()));
        }
    });
    QTimer::singleShot(responseTimeoutMs, socket, [this, socket] {
        if (socket == m_socket && !isReady()) {
            closeSession(tr("等待 QMP 问候或能力协商超时。"));
        }
    });
    socket->connectToHost(QHostAddress::LocalHost, port);
}

void QmpClient::disconnectFromHost()
{
    ++m_connectionGeneration;
    closeSession();
}

bool QmpClient::isReady() const
{
    return m_state == State::Ready;
}

QString QmpClient::sendCommand(const QString &command, const QJsonObject &arguments)
{
    if (!isReady() || command.trimmed().isEmpty()) {
        return {};
    }

    const QString id = QString::number(++m_nextRequestId);
    if (!writeCommand(id, command, arguments)) {
        return {};
    }

    auto *timeout = new QTimer(m_socket);
    timeout->setSingleShot(true);
    connect(timeout, &QTimer::timeout, this, [this, id, command] {
        finishCommand(id, errorResponse(id, QStringLiteral("QmpTimeout"), tr("QMP 命令 %1 超时。").arg(command)));
    });
    m_pendingRequests.insert(id, timeout);
    timeout->start(responseTimeoutMs);
    return id;
}

bool QmpClient::writeCommand(const QString &id, const QString &command, const QJsonObject &arguments)
{
    QJsonObject message{{QStringLiteral("execute"), command}, {QStringLiteral("id"), id}};
    if (!arguments.isEmpty()) {
        message.insert(QStringLiteral("arguments"), arguments);
    }
    const QByteArray bytes = QJsonDocument(message).toJson(QJsonDocument::Compact) + "\r\n";
    auto *socket = m_socket;
    const QPointer<QmpClient> self(this);
    const auto written = socket->write(bytes);
    if (!self || socket != m_socket) {
        return false;
    }
    if (written != bytes.size()) {
        closeSession(tr("无法发送 QMP 命令 %1：%2").arg(command, socket->errorString()));
        return false;
    }
    return true;
}

void QmpClient::readMessages(QTcpSocket *socket)
{
    const QPointer<QmpClient> self(this);
    while (self && socket == m_socket && socket->canReadLine()) {
        const QByteArray bytes = socket->readLine();
        if (bytes.size() > maximumFrameBytes) {
            closeSession(tr("QMP 消息超出大小限制。"));
            return;
        }
        if (bytes.trimmed().isEmpty()) {
            continue;
        }
        const QJsonDocument message = QJsonDocument::fromJson(bytes);
        if (!message.isObject()) {
            closeSession(tr("QMP 消息不是有效的 JSON 对象。"));
            return;
        }
        handleMessage(message.object());
    }
    if (self && socket == m_socket && socket->bytesAvailable() >= maximumFrameBytes) {
        closeSession(tr("QMP 消息超出大小限制。"));
    }
}

void QmpClient::handleMessage(const QJsonObject &message)
{
    if (m_state == State::AwaitingGreeting) {
        const QJsonObject greeting = message.value(QStringLiteral("QMP")).toObject();
        if (!greeting.value(QStringLiteral("version")).isObject() ||
            !greeting.value(QStringLiteral("capabilities")).isArray()) {
            closeSession(tr("收到无效的 QMP 问候。"));
            return;
        }
        m_state = State::Negotiating;
        writeCommand(capabilitiesId, QStringLiteral("qmp_capabilities"));
        return;
    }

    const QString id = message.value(QStringLiteral("id")).toString();
    const QJsonObject error = message.value(QStringLiteral("error")).toObject();
    const bool success = message.contains(QStringLiteral("return"));
    const bool failure = error.value(QStringLiteral("class")).isString() &&
                         error.value(QStringLiteral("desc")).isString();
    if (m_state == State::Negotiating) {
        if (id == capabilitiesId && success && !message.contains(QStringLiteral("error"))) {
            m_state = State::Ready;
            emit readyChanged(true);
        } else if (id == capabilitiesId || (id.isEmpty() && failure)) {
            const QString detail = failure ? error.value(QStringLiteral("desc")).toString()
                                           : tr("响应格式无效。");
            closeSession(tr("QMP 能力协商失败：%1").arg(detail));
        }
        return;
    }

    const QString event = message.value(QStringLiteral("event")).toString();
    if (!event.isEmpty()) {
        emit eventReceived(event, message.value(QStringLiteral("data")).toObject());
    } else if (m_pendingRequests.contains(id)) {
        if ((success && !message.contains(QStringLiteral("error"))) || (!success && failure)) {
            finishCommand(id, message);
        } else {
            closeSession(tr("QMP 命令响应格式无效。"));
        }
    }
}

void QmpClient::finishCommand(const QString &id, const QJsonObject &response)
{
    if (auto *timer = m_pendingRequests.take(id)) {
        timer->stop();
        timer->deleteLater();
        emit commandFinished(id, response);
    }
}

void QmpClient::closeSession(const QString &transportError)
{
    auto *socket = std::exchange(m_socket, nullptr);
    if (!socket) {
        return;
    }

    const bool wasReady = isReady();
    m_state = State::AwaitingGreeting;
    const auto pending = std::exchange(m_pendingRequests, {});
    for (auto *timer : pending) {
        timer->stop();
    }
    socket->abort();
    socket->deleteLater();

    const auto generation = m_connectionGeneration;
    const QPointer<QmpClient> self(this);
    if (wasReady) {
        emit readyChanged(false);
    }

    const QString reason = transportError.isEmpty() ? tr("QMP 会话已关闭。") : transportError;
    for (auto it = pending.constBegin(); self && it != pending.constEnd(); ++it) {
        const QString &id = it.key();
        emit commandFinished(id, errorResponse(id, QStringLiteral("QmpDisconnected"), reason));
    }
    if (self && generation == m_connectionGeneration && !transportError.isEmpty()) {
        emit connectionError(transportError);
    }
}

} // namespace launcher
