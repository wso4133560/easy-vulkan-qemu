#include "qmp_client.h"

#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>

using launcher::QmpClient;

namespace {

const QByteArray greeting = R"({"QMP":{"version":{"qemu":{"major":10,"minor":1,"micro":0},"package":""},"capabilities":[]}})"
                            "\r\n";

QByteArray frame(const QJsonObject &message)
{
    return QJsonDocument(message).toJson(QJsonDocument::Compact) + "\r\n";
}

QJsonObject takeCommand(QTcpSocket *peer)
{
    return QJsonDocument::fromJson(peer->readLine()).object();
}

QByteArray success(const QJsonValue &id, const QJsonValue &value = QJsonObject())
{
    return frame({{QStringLiteral("return"), value}, {QStringLiteral("id"), id}});
}

QByteArray failure(const QJsonValue &id, const QString &errorClass, const QString &description)
{
    return frame({{QStringLiteral("id"), id},
                  {QStringLiteral("error"), QJsonObject{{QStringLiteral("class"), errorClass},
                                                        {QStringLiteral("desc"), description}}}});
}

QJsonObject responseAt(const QSignalSpy &spy, int index)
{
    return spy.at(index).at(1).value<QJsonObject>();
}

QString errorClass(const QJsonObject &response)
{
    return response.value(QStringLiteral("error")).toObject().value(QStringLiteral("class")).toString();
}

} // namespace

class QmpTests final : public QObject {
    Q_OBJECT

private slots:
    void handshakeAndDemultiplexResponses();
    void lifecycleCommandsAndEvents();
    void detectsFailedHandshake();
    void reconnectsAfterTransportLoss();
    void commandTimeoutDoesNotCloseSession();
};

void QmpTests::handshakeAndDemultiplexResponses()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QmpClient client;
    QSignalSpy ready(&client, &QmpClient::readyChanged);
    QSignalSpy completed(&client, &QmpClient::commandFinished);
    QSignalSpy events(&client, &QmpClient::eventReceived);
    QSignalSpy errors(&client, &QmpClient::connectionError);

    client.connectToHost(server.serverPort());
    QTRY_VERIFY(server.hasPendingConnections());
    auto *peer = server.nextPendingConnection();
    QCOMPARE(peer->peerAddress(), QHostAddress(QHostAddress::LocalHost));
    peer->write(greeting.chopped(1));
    QTest::qWait(25);
    QCOMPARE(peer->bytesAvailable(), 0);
    QVERIFY(client.sendCommand(QStringLiteral("query-status")).isEmpty());
    QVERIFY(!client.isReady());

    peer->write(greeting.right(1));
    QTRY_VERIFY(peer->canReadLine());
    const QJsonObject negotiate = takeCommand(peer);
    QCOMPARE(negotiate.value(QStringLiteral("execute")).toString(), QStringLiteral("qmp_capabilities"));
    QVERIFY(negotiate.contains(QStringLiteral("id")));
    QVERIFY(!client.isReady());
    peer->write(success(negotiate.value(QStringLiteral("id"))));
    QTRY_COMPARE(ready.size(), 1);
    QVERIFY(ready.at(0).at(0).toBool());
    QVERIFY(client.isReady());

    const QString statusId = client.sendCommand(QStringLiteral("query-status"));
    const QJsonObject arguments{{QStringLiteral("filename"), QStringLiteral("D:/output/guest screen.png")},
                                {QStringLiteral("format"), QStringLiteral("png")}};
    const QString screenshotId = client.sendCommand(QStringLiteral("screendump"), arguments);
    QVERIFY(!statusId.isEmpty());
    QVERIFY(!screenshotId.isEmpty());
    QVERIFY(statusId != screenshotId);
    QTRY_VERIFY(peer->canReadLine());
    const auto status = takeCommand(peer);
    QCOMPARE(status.value(QStringLiteral("execute")).toString(), QStringLiteral("query-status"));
    QCOMPARE(status.value(QStringLiteral("id")).toString(), statusId);
    QTRY_VERIFY(peer->canReadLine());
    const auto screenshot = takeCommand(peer);
    QCOMPARE(screenshot.value(QStringLiteral("id")).toString(), screenshotId);
    QCOMPARE(screenshot.value(QStringLiteral("arguments")).toObject(), arguments);

    peer->write(success(QStringLiteral("unknown-id")) + failure(screenshotId, QStringLiteral("GenericError"),
                                                               QStringLiteral("No graphic device"))
                + frame({{QStringLiteral("event"), QStringLiteral("RESET")},
                         {QStringLiteral("data"), QJsonObject{{QStringLiteral("guest"), false}}}})
                + R"({"id":")");
    QTRY_COMPARE(completed.size(), 1);
    QCOMPARE(completed.at(0).at(0).toString(), screenshotId);
    QCOMPARE(errorClass(responseAt(completed, 0)), QStringLiteral("GenericError"));
    QTRY_COMPARE(events.size(), 1);
    QCOMPARE(events.at(0).at(0).toString(), QStringLiteral("RESET"));
    QCOMPARE(events.at(0).at(1).value<QJsonObject>().value(QStringLiteral("guest")), QJsonValue(false));

    peer->write(statusId.toUtf8() + R"(","return":{"running":true,"status":"running"}})" "\r\n");
    QTRY_COMPARE(completed.size(), 2);
    QCOMPARE(completed.at(1).at(0).toString(), statusId);
    const auto result = responseAt(completed, 1).value(QStringLiteral("return")).toObject();
    QCOMPARE(result.value(QStringLiteral("status")).toString(), QStringLiteral("running"));
    QCOMPARE(errors.size(), 0);
}

void QmpTests::lifecycleCommandsAndEvents()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QmpClient client;
    QSignalSpy completed(&client, &QmpClient::commandFinished);
    QSignalSpy events(&client, &QmpClient::eventReceived);

    client.connectToHost(server.serverPort());
    QTRY_VERIFY(server.hasPendingConnections());
    auto *peer = server.nextPendingConnection();
    peer->write(greeting);
    QTRY_VERIFY(peer->canReadLine());
    peer->write(success(takeCommand(peer).value(QStringLiteral("id"))));
    QTRY_VERIFY(client.isReady());

    const auto listId = client.sendCommand(QStringLiteral("query-commands"));
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(takeCommand(peer).value(QStringLiteral("execute")).toString(), QStringLiteral("query-commands"));
    const QJsonArray available{QJsonObject{{QStringLiteral("name"), QStringLiteral("stop")}}};
    peer->write(success(listId, available));
    QTRY_COMPARE(completed.size(), 1);
    QCOMPARE(responseAt(completed, 0).value(QStringLiteral("return")).toArray(), available);

    const QStringList commands{QStringLiteral("stop"), QStringLiteral("cont"), QStringLiteral("system_reset"),
                               QStringLiteral("system_powerdown")};
    const QStringList eventNames{QStringLiteral("STOP"), QStringLiteral("RESUME"), QStringLiteral("RESET"),
                                 QStringLiteral("POWERDOWN")};
    for (qsizetype index = 0; index < commands.size(); ++index) {
        const auto id = client.sendCommand(commands.at(index));
        QVERIFY(!id.isEmpty());
        QTRY_VERIFY(peer->canReadLine());
        const auto request = takeCommand(peer);
        QCOMPARE(request.value(QStringLiteral("execute")).toString(), commands.at(index));
        QCOMPARE(request.value(QStringLiteral("id")).toString(), id);
        peer->write(frame({{QStringLiteral("event"), eventNames.at(index)}}) + success(id));
        QTRY_COMPARE(completed.size(), index + 2);
        QCOMPARE(completed.constLast().at(0).toString(), id);
        QVERIFY(responseAt(completed, index + 1).contains(QStringLiteral("return")));
        QCOMPARE(events.size(), index + 1);
        QCOMPARE(events.constLast().at(0).toString(), eventNames.at(index));
        QVERIFY(events.constLast().at(1).value<QJsonObject>().isEmpty());
    }
}

void QmpTests::detectsFailedHandshake()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QmpClient client;
    QSignalSpy errors(&client, &QmpClient::connectionError);
    QSignalSpy ready(&client, &QmpClient::readyChanged);

    client.connectToHost(server.serverPort());
    QTRY_VERIFY(server.hasPendingConnections());
    auto *peer = server.nextPendingConnection();
    peer->write("[false]\r\n");
    QTRY_COMPARE(errors.size(), 1);
    QTRY_COMPARE(peer->state(), QAbstractSocket::UnconnectedState);
    QVERIFY(!client.isReady());

    client.connectToHost(server.serverPort());
    QTRY_VERIFY(server.hasPendingConnections());
    peer = server.nextPendingConnection();
    peer->write(greeting);
    QTRY_VERIFY(peer->canReadLine());
    const auto id = takeCommand(peer).value(QStringLiteral("id"));
    peer->write(failure(id, QStringLiteral("GenericError"), QStringLiteral("Negotiation denied")));
    QTRY_COMPARE(errors.size(), 2);
    QVERIFY(errors.constLast().at(0).toString().contains(QStringLiteral("Negotiation denied")));
    QVERIFY(ready.isEmpty());
}

void QmpTests::reconnectsAfterTransportLoss()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QmpClient client;
    QSignalSpy ready(&client, &QmpClient::readyChanged);
    QSignalSpy completed(&client, &QmpClient::commandFinished);
    QSignalSpy errors(&client, &QmpClient::connectionError);

    client.connectToHost(server.serverPort());
    QTRY_VERIFY(server.hasPendingConnections());
    auto *peer = server.nextPendingConnection();
    peer->write(greeting);
    QTRY_VERIFY(peer->canReadLine());
    peer->write(success(takeCommand(peer).value(QStringLiteral("id"))));
    QTRY_VERIFY(client.isReady());

    const auto pendingId = client.sendCommand(QStringLiteral("query-status"));
    QTRY_VERIFY(peer->canReadLine());
    peer->write(R"({"return":)");
    peer->disconnectFromHost();
    QTRY_COMPARE(ready.size(), 2);
    QVERIFY(!ready.at(1).at(0).toBool());
    QTRY_COMPARE(completed.size(), 1);
    QCOMPARE(completed.at(0).at(0).toString(), pendingId);
    QCOMPARE(errorClass(responseAt(completed, 0)), QStringLiteral("QmpDisconnected"));
    QCOMPARE(errors.size(), 1);

    client.connectToHost(server.serverPort());
    QTRY_VERIFY(server.hasPendingConnections());
    peer = server.nextPendingConnection();
    peer->write(greeting);
    QTRY_VERIFY(peer->canReadLine());
    peer->write(success(takeCommand(peer).value(QStringLiteral("id"))));
    QTRY_COMPARE(ready.size(), 3);
    QVERIFY(ready.at(2).at(0).toBool());
    QVERIFY(client.isReady());

    const auto anotherId = client.sendCommand(QStringLiteral("query-status"));
    QVERIFY(anotherId != pendingId);
    client.disconnectFromHost();
    QVERIFY(!client.isReady());
    QCOMPARE(ready.size(), 4);
    QCOMPARE(completed.size(), 2);
    QCOMPARE(completed.at(1).at(0).toString(), anotherId);
    QCOMPARE(errorClass(responseAt(completed, 1)), QStringLiteral("QmpDisconnected"));
    QCOMPARE(errors.size(), 1);
}

void QmpTests::commandTimeoutDoesNotCloseSession()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QmpClient client;
    QSignalSpy completed(&client, &QmpClient::commandFinished);
    QSignalSpy errors(&client, &QmpClient::connectionError);

    client.connectToHost(server.serverPort());
    QTRY_VERIFY(server.hasPendingConnections());
    auto *peer = server.nextPendingConnection();
    peer->write(greeting);
    QTRY_VERIFY(peer->canReadLine());
    peer->write(success(takeCommand(peer).value(QStringLiteral("id"))));
    QTRY_VERIFY(client.isReady());

    const auto expiredId = client.sendCommand(QStringLiteral("query-status"));
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(takeCommand(peer).value(QStringLiteral("id")).toString(), expiredId);
    QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, 10000);
    QCOMPARE(completed.at(0).at(0).toString(), expiredId);
    QCOMPARE(errorClass(responseAt(completed, 0)), QStringLiteral("QmpTimeout"));
    QVERIFY(client.isReady());

    const auto activeId = client.sendCommand(QStringLiteral("query-status"));
    QTRY_VERIFY(peer->canReadLine());
    QCOMPARE(takeCommand(peer).value(QStringLiteral("id")).toString(), activeId);
    peer->write(success(expiredId) + success(activeId));
    QTRY_COMPARE(completed.size(), 2);
    QCOMPARE(completed.at(1).at(0).toString(), activeId);
    QVERIFY(responseAt(completed, 1).contains(QStringLiteral("return")));
    QCOMPARE(errors.size(), 0);
}

QTEST_GUILESS_MAIN(QmpTests)
#include "qmp_tests.moc"
