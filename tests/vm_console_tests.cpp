#include "vm_console.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QFocusEvent>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>

using launcher::VmConsole;

namespace {

QByteArray receive(QTcpSocket *peer, qsizetype size)
{
    QElapsedTimer deadline;
    deadline.start();
    while (peer->bytesAvailable() < size && deadline.elapsed() < 1000) {
        QTest::qWait(1);
    }
    return peer->read(size);
}

void beginHandshake(VmConsole &console, QTcpServer &server, QTcpSocket *&peer)
{
    QVERIFY(server.listen(QHostAddress::LocalHost));
    console.connectToLocalHost(server.serverPort());
    QTRY_VERIFY_WITH_TIMEOUT(server.hasPendingConnections(), 1000);
    peer = server.nextPendingConnection();
    peer->setSocketOption(QAbstractSocket::LowDelayOption, 1);

    peer->write("RFB 003.");
    QTest::qWait(5);
    QCOMPARE(peer->bytesAvailable(), 0);
    peer->write("008\n");
    QCOMPARE(receive(peer, 12), QByteArray("RFB 003.008\n"));
}

void finishHandshake(QTcpSocket *peer)
{
    peer->write(QByteArray::fromHex("0101"));
    QCOMPARE(receive(peer, 1), QByteArray::fromHex("01"));
    peer->write(QByteArray::fromHex("00000000"));
    QCOMPARE(receive(peer, 1), QByteArray::fromHex("01"));

    // A 2x2 RGB desktop with a four-byte name.
    peer->write(QByteArray::fromHex("000200022018000100ff00ff00ff10080000000000000004"));
    peer->write("te");
    QTest::qWait(5);
    QCOMPARE(peer->bytesAvailable(), 0);
    peer->write("st");
    QCOMPARE(receive(peer, 20), QByteArray::fromHex("000000002018000100ff00ff00ff100800000000"));
    QCOMPARE(receive(peer, 16), QByteArray::fromHex("0200000300000000ffffff21fffffeff"));
    QCOMPARE(receive(peer, 10), QByteArray::fromHex("03000000000000020002"));
}

void connectConsole(VmConsole &console, QTcpServer &server, QTcpSocket *&peer)
{
    beginHandshake(console, server, peer);
    if (!QTest::currentTestFailed()) {
        finishHandshake(peer);
    }
}

} // namespace

class VmConsoleTests : public QObject {
    Q_OBJECT

private slots:
    void rendersFragmentedFramebufferAndResizes();
    void forwardsInputAndReleasesOnFocusLoss();
    void rejectsUnsupportedSecurityAndCanReconnect();
    void rejectsOutOfBoundsFramebufferRectangle();
};

void VmConsoleTests::rendersFragmentedFramebufferAndResizes()
{
    QTcpServer server;
    VmConsole console;
    console.resize(160, 100);
    QTcpSocket *peer = nullptr;
    connectConsole(console, server, peer);
    if (QTest::currentTestFailed()) {
        return;
    }
    QVERIFY(console.isConnected());

    // A raw 2x2 rectangle. The first pixel is split across socket reads.
    peer->write(QByteArray::fromHex("0000000100000000000200020000000000"));
    QTest::qWait(5);
    QVERIFY(console.isConnected());
    QCOMPARE(peer->bytesAvailable(), 0);
    peer->write(QByteArray::fromHex("00ff0000ff0000ff000000ffffff00"));
    QCOMPARE(receive(peer, 10), QByteArray::fromHex("03010000000000020002"));
    const QImage frame = console.grab().toImage();
    QCOMPARE(frame.pixelColor(50, 20), QColor(Qt::red));
    QCOMPARE(frame.pixelColor(100, 20), QColor(Qt::green));
    QCOMPARE(frame.pixelColor(50, 70), QColor(Qt::blue));
    QCOMPARE(frame.pixelColor(100, 70), QColor(Qt::white));
    QVERIFY(frame.pixelColor(10, 50).value() < 32);

    // DesktopSize, followed by a full-frame request for the new geometry.
    peer->write(QByteArray::fromHex("000000010000000000030004ffffff21"));
    QCOMPARE(receive(peer, 10), QByteArray::fromHex("03000000000000030004"));
}

void VmConsoleTests::forwardsInputAndReleasesOnFocusLoss()
{
    QTcpServer server;
    VmConsole console;
    console.resize(160, 100);
    QTcpSocket *peer = nullptr;
    connectConsole(console, server, peer);
    if (QTest::currentTestFailed()) {
        return;
    }

    // QEMU absolute pointer mode, x=1 and y=0 in the pseudo-rectangle.
    peer->write(QByteArray::fromHex("000000010001000000020002fffffeff"));
    QTest::qWait(5);
    QTest::keyPress(&console, Qt::Key_A);
    QTest::mousePress(&console, Qt::LeftButton, Qt::NoModifier, QPoint(100, 75));
    QCOMPARE(receive(peer, 14), QByteArray::fromHex("0401000000000061050100010001"));

    QFocusEvent lostFocus(QEvent::FocusOut);
    QApplication::sendEvent(&console, &lostFocus);
    QCOMPARE(receive(peer, 14), QByteArray::fromHex("0400000000000061050000010001"));
}

void VmConsoleTests::rejectsUnsupportedSecurityAndCanReconnect()
{
    QTcpServer firstServer;
    VmConsole console;
    QSignalSpy errors(&console, &VmConsole::connectionError);
    QTcpSocket *peer = nullptr;
    beginHandshake(console, firstServer, peer);
    if (QTest::currentTestFailed()) {
        return;
    }
    peer->write(QByteArray::fromHex("0102"));
    QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 1000);
    QVERIFY(!console.isConnected());

    QTcpServer secondServer;
    QSignalSpy states(&console, &VmConsole::connectedChanged);
    connectConsole(console, secondServer, peer);
    if (QTest::currentTestFailed()) {
        return;
    }
    QCOMPARE(states.count(), 1);
    QVERIFY(states.at(0).at(0).toBool());
    console.disconnectFromHost();
    QTRY_COMPARE_WITH_TIMEOUT(states.count(), 2, 1000);
    QVERIFY(!states.at(1).at(0).toBool());
    QCOMPARE(errors.count(), 1);
}

void VmConsoleTests::rejectsOutOfBoundsFramebufferRectangle()
{
    QTcpServer server;
    VmConsole console;
    QSignalSpy errors(&console, &VmConsole::connectionError);
    QTcpSocket *peer = nullptr;
    connectConsole(console, server, peer);
    if (QTest::currentTestFailed()) {
        return;
    }
    peer->write(QByteArray::fromHex("00000001000100000002000200000000"));
    QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 1000);
    QVERIFY(!console.isConnected());
}

QTEST_MAIN(VmConsoleTests)
#include "vm_console_tests.moc"
