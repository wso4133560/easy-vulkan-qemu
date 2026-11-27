#pragma once

#include <QHash>
#include <QJsonObject>
#include <QObject>

class QTcpSocket;
class QTimer;

namespace launcher {

class QmpClient final : public QObject {
    Q_OBJECT

public:
    explicit QmpClient(QObject *parent = nullptr);

    void connectToHost(quint16 port);
    void disconnectFromHost();
    bool isReady() const;

    // An empty ID means the command could not be queued. Each accepted command completes once.
    QString sendCommand(const QString &command, const QJsonObject &arguments = {});

signals:
    void readyChanged(bool ready);
    void eventReceived(const QString &event, const QJsonObject &data);
    void commandFinished(const QString &requestId, const QJsonObject &response);
    void connectionError(const QString &message);

private:
    enum class State { AwaitingGreeting, Negotiating, Ready };

    bool writeCommand(const QString &id, const QString &command, const QJsonObject &arguments = {});
    void readMessages(QTcpSocket *socket);
    void handleMessage(const QJsonObject &message);
    void finishCommand(const QString &id, const QJsonObject &response);
    void closeSession(const QString &transportError = {});

    QTcpSocket *m_socket = nullptr;
    State m_state = State::AwaitingGreeting;
    QHash<QString, QTimer *> m_pendingRequests;
    quint64 m_nextRequestId = 0;
    quint64 m_connectionGeneration = 0;
};

} // namespace launcher
