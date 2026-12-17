#include "vm_console.h"
#include "h264_recorder.h"
#include "vm_session.h"
#include <QTemporaryDir>
#include <QScopeGuard>

#include <QApplication>
#include <QElapsedTimer>
#include <QFocusEvent>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#ifdef Q_OS_WIN
#include <QUuid>
#include <QtEndian>
#include <qt_windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#endif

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

void beginHandshake(VmConsole &console, QTcpServer &server, QTcpSocket *&peer, bool shared = false,
                    const QByteArray &view = {})
{
    QVERIFY(server.listen(QHostAddress::LocalHost));
    console.connectToLocalHost(server.serverPort(), shared, !view.isEmpty(), view);
    QTRY_VERIFY_WITH_TIMEOUT(server.hasPendingConnections(), 1000);
    peer = server.nextPendingConnection();
    peer->setSocketOption(QAbstractSocket::LowDelayOption, 1);

    peer->write("RFB 003.");
    QTest::qWait(5);
    QCOMPARE(peer->bytesAvailable(), 0);
    peer->write("008\n");
    QCOMPARE(receive(peer, 12), QByteArray("RFB 003.008\n"));
}

void finishHandshake(QTcpSocket *peer, bool shared = false)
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
    if (shared) {
        QCOMPARE(receive(peer, 20), QByteArray::fromHex("020000044556513100000000ffffff21fffffeff"));
    } else {
        QCOMPARE(receive(peer, 16), QByteArray::fromHex("0200000300000000ffffff21fffffeff"));
    }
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
#ifdef Q_OS_WIN
    void sharedFrameAndFallback();
    void desktopStopsRawRequests();
    void sharedInvalidNotice_data();
    void sharedInvalidNotice();
    void compareLiveSharedConsole();
    void compareLiveGpuConsole();
    void compareWindowsVenusDesktop();
    void measureWindowsVenusPacing();
    void bootWindowsVenusDesktop();
    void recordLiveAmf();
    void resizeWindowsVenusDesktop();
    void isolatedWinPeClipboard();
#endif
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

#ifdef Q_OS_WIN
namespace {
using launcher::WinFrameReader;
struct TestMapping {
    QByteArray id = QUuid::createUuid().toRfc4122();
    QByteArray name = "Local\\EVQ1-" + id.toHex();
    HANDLE handle = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                       0, WinFrameReader::Capacity, name.constData());
    char *data = static_cast<char *>(MapViewOfFile(handle, FILE_MAP_WRITE, 0, 0,
                                                  WinFrameReader::Capacity));
    ~TestMapping()
    {
        if (data) UnmapViewOfFile(data);
        if (handle) CloseHandle(handle);
    }
    QByteArray publish(const QByteArray &bytes, quint32 seq)
    {
        qToLittleEndian(seq, data);
        memcpy(data + 4, bytes.constData(), bytes.size());
        QByteArray notice = id + QByteArray(8, '\0');
        qToBigEndian(seq, notice.data() + 16);
        qToBigEndian<quint32>(bytes.size() + 4, notice.data() + 20);
        return notice;
    }
};
} // namespace

void VmConsoleTests::desktopStopsRawRequests()
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
            &device, nullptr, &context))) QSKIP("No hardware D3D11 adapter");
    const auto id = QUuid::createUuid().toRfc4122();
    const auto mapName = "Local\\EVQView-" + id.toHex();
    HANDLE map = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 8, mapName.constData());
    QVERIFY(map);
    const auto closeMap = qScopeGuard([&] { CloseHandle(map); });
    auto *counter = static_cast<LONG64 *>(MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, 8));
    QVERIFY(counter);
    const auto unmap = qScopeGuard([&] { UnmapViewOfFile(counter); });
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 1024;
    desc.Height = 768;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture))) QSKIP("No NT keyed textures");
    ComPtr<IDXGIResource1> resource;
    ComPtr<IDXGIKeyedMutex> mutex;
    QVERIFY(SUCCEEDED(texture.As(&resource)) && SUCCEEDED(texture.As(&mutex)));
    const auto name = QString::fromLatin1("Local\\EVQ2-" + id.toHex().left(24) + "12345678");
    HANDLE handle = nullptr;
    QVERIFY(SUCCEEDED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ,
        reinterpret_cast<LPCWSTR>(name.utf16()), &handle)));
    const auto closeTexture = qScopeGuard([&] { CloseHandle(handle); });
    ComPtr<ID3D11RenderTargetView> target;
    QVERIFY(SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &target)));
    VmConsole console;
    QTcpServer server;
    QTcpSocket *peer = nullptr;
    beginHandshake(console, server, peer, false, id);
    if (QTest::currentTestFailed()) return;
    finishHandshake(peer);
    peer->write(QByteArray::fromHex("000000010000000004000300ffffff21"));
    QCOMPARE(receive(peer, 10), QByteArray::fromHex("03000000000004000300"));
    auto publish = [&](quint32 seq) {
        QCOMPARE(mutex->AcquireSync(0, 100), S_OK);
        const float red[] = {1, 0, 0, 1};
        context->ClearRenderTargetView(target.Get(), red);
        context->Flush();
        QCOMPARE(mutex->ReleaseSync(1), S_OK);
        InterlockedExchange64(counter, 0x1234567800000000LL | seq);
    };
    publish(1);
    QTRY_VERIFY_WITH_TIMEOUT(console.usingGpuFrames(), 1000);
    QCOMPARE(console.snapshot().pixel(0, 0), qRgb(255, 0, 0));
    // The last outstanding RFB reply must not trigger a new pixel request.
    peer->write(QByteArray::fromHex("0000000100000000000100010000000000ff0000"));
    QTest::qWait(150);
    QCOMPARE(peer->bytesAvailable(), 0);
    QTest::keyClick(&console, Qt::Key_A);
    const auto input = receive(peer, 16);
    QCOMPARE(input.size(), 16);
    QCOMPARE(input.at(0), char(4));
    // A coalesced DWM notice can arrive after the latest key was consumed.
    // It must not tear down the swap chain while the next frame is pending.
    InterlockedExchange64(counter, 0x1234567800000002LL);
    QTest::qWait(120);
    QVERIFY(console.usingGpuFrames());
    QCOMPARE(peer->bytesAvailable(), 0);
    const auto previousRevision = console.frameRevision();
    publish(3);
    QTRY_VERIFY_WITH_TIMEOUT(console.frameRevision() > previousRevision, 1000);
    // Two seconds of inactivity still trigger a non-incremental RFB request.
    // Delay the full answer and fragment it across rectangles and TCP reads.
    QTRY_VERIFY_WITH_TIMEOUT(peer->bytesAvailable() >= 26, 3500);
    QCOMPARE(receive(peer, 16), QByteArray::fromHex("0200000300000000ffffff21fffffeff"));
    QCOMPARE(receive(peer, 10), QByteArray::fromHex("03000000000004000300"));
    QVERIFY(console.usingGpuFrames());
    QCOMPARE(console.snapshot().pixel(0, 0), qRgb(255, 0, 0));
    peer->write(QByteArray::fromHex("00000002000000000400000100000000"));
    peer->write(QByteArray(1024 * 4, char(0xff)));
    peer->write(QByteArray::fromHex("00000001040002ff00000000"));
    QTest::qWait(60);
    QVERIFY(console.usingGpuFrames());
    QCOMPARE(console.snapshot().pixel(0, 0), qRgb(255, 0, 0));
    peer->write(QByteArray(1024 * 767 * 4, char(0xff)));
    QTRY_VERIFY_WITH_TIMEOUT(!console.usingGpuFrames(), 2000);
    QCOMPARE(console.snapshot().pixel(0, 767), qRgb(255, 255, 255));
    QCOMPARE(receive(peer, 10), QByteArray::fromHex("03010000000004000300"));
    publish(4);
    QTRY_VERIFY_WITH_TIMEOUT(console.usingGpuFrames(), 1000);
    console.disconnectFromHost();
    QVERIFY(!console.usingGpuFrames());
    // No new publication or wake event: reconnect to the last complete frame.
    QTcpServer next;
    beginHandshake(console, next, peer, false, id);
    if (QTest::currentTestFailed()) return;
    finishHandshake(peer);
    peer->write(QByteArray::fromHex("000000010000000004000300ffffff21"));
    QTRY_VERIFY_WITH_TIMEOUT(console.usingGpuFrames(), 1000);
    QCOMPARE(console.snapshot().pixel(0, 0), qRgb(255, 0, 0));
    publish(5);
}

void VmConsoleTests::sharedFrameAndFallback()
{
    TestMapping map;
    QVERIFY(map.data);
    VmConsole console;
    console.resize(100, 100);
    QTcpServer server;
    QTcpSocket *peer = nullptr;
    beginHandshake(console, server, peer, true);
    finishHandshake(peer, true);
    const auto header = QByteArray::fromHex("00000001000000000002000245565131");
    auto first = map.publish(QByteArray::fromHex(
        "01000000 0000000002000200 0000ff00 00ff0000 ff000000 ffffff00"), 2);
    peer->write(header + first.left(7));
    QTest::qWait(10);
    QVERIFY(!console.usingSharedFrames());
    peer->write(first.mid(7));
    QCOMPARE(receive(peer, 10), QByteArray::fromHex("03010000000000020002"));
    QVERIFY(console.usingSharedFrames());
    QCOMPARE(console.grab().toImage().pixelColor(20, 20), QColor(Qt::red));
    const auto delta = map.publish(QByteArray::fromHex(
        "02000000 0100000001000100 ff000000 0000010001000100 00ff0000"), 4);
    peer->write(header + delta);
    QCOMPARE(receive(peer, 10), QByteArray::fromHex("03010000000000020002"));
    auto image = console.grab().toImage();
    QCOMPARE(image.pixelColor(20, 20), QColor(Qt::red));
    QCOMPARE(image.pixelColor(70, 20), QColor(Qt::blue));
    QCOMPARE(image.pixelColor(20, 70), QColor(Qt::green));
    QCOMPARE(image.pixelColor(70, 70), QColor(Qt::white));
    peer->write(header + first); // overwritten sequence
    QCOMPARE(receive(peer, 16), QByteArray::fromHex("0200000300000000ffffff21fffffeff"));
    QCOMPARE(receive(peer, 10), QByteArray::fromHex("03000000000000020002"));
    QVERIFY(!console.usingSharedFrames());
    peer->write(QByteArray::fromHex("00000001000000000002000200000000") + QByteArray(16, char(0xff)));
    QCOMPARE(receive(peer, 10), QByteArray::fromHex("03010000000000020002"));
    QCOMPARE(console.grab().toImage().pixelColor(20, 20), QColor(Qt::white));
    console.disconnectFromHost();
    QTcpServer other;
    connectConsole(console, other, peer);
    QVERIFY(console.isConnected());
    QVERIFY(!console.usingSharedFrames());
}

void VmConsoleTests::sharedInvalidNotice_data()
{
    QTest::addColumn<QByteArray>("payload");
    QTest::newRow("outside") << QByteArray::fromHex("01000000 0200000001000100 00000000");
    QTest::newRow("truncated") << QByteArray::fromHex("01000000 0000000002000200 00000000");
    QTest::newRow("empty") << QByteArray::fromHex("00000000");
    QTest::newRow("trailing") << QByteArray::fromHex("01000000 0000000001000100 00000000 00");
    QTest::newRow("excess-count") << QByteArray::fromHex("ffffffff");
    QTest::newRow("overflow") << QByteArray::fromHex("01000000 00000000ffffffff 00000000");
}

void VmConsoleTests::sharedInvalidNotice()
{
    QFETCH(QByteArray, payload);
    TestMapping map;
    QVERIFY(map.data);
    WinFrameReader reader;
    QImage image(2, 2, QImage::Format_RGB32);
    auto notice = map.publish(payload, 2);
    QVERIFY(!reader.consume(notice, image));
    qToBigEndian<quint32>(WinFrameReader::Capacity + 1, notice.data() + 20);
    QVERIFY(!reader.consume(notice, image));
    QVERIFY(!reader.consume(notice.left(20), image));
    QVERIFY(!reader.consume(map.publish(payload, 3), image));
    const auto valid = map.publish(QByteArray::fromHex("01000000 0000000001000100 00000000"), 4);
    QVERIFY(!reader.consume(QUuid::createUuid().toRfc4122() + valid.right(8), image));
}

void VmConsoleTests::isolatedWinPeClipboard()
{
    const auto iso = qEnvironmentVariable("EVQ_TEST_WINPE_ISO");
    if (iso.isEmpty()) QSKIP("Requires a disposable WinPE session");
    QTemporaryDir scratch;
    QVERIFY(scratch.isValid());
    auto profile = launcher::makeVmProfile("EVQ-CLIPBOARD-WINPE-TEST");
    profile.qemuDirectory = qEnvironmentVariable("EVQ_TEST_RUNTIME");
    profile.firmwareDirectory = qEnvironmentVariable("EVQ_TEST_FIRMWARE");
    profile.diskImage = scratch.filePath("scratch.qcow2");
    profile.diskBus = "ide";
    profile.diskGiB = 1;
    profile.memoryMiB = 2560;
    profile.isoImage = iso;
    profile.windowsClipboard = true;
    profile.networkEnabled = true;
    profile.extraArguments = {"-cpu", "host", "-no-reboot"};
    launcher::VmSession session;
    session.start(profile);
    const auto cleanup = qScopeGuard([&] {
        if (session.isActive()) {
            session.forceStop();
            QElapsedTimer timer;
            timer.start();
            while (session.isActive() && timer.elapsed() < 5000) QTest::qWait(25);
        }
    });
    QTRY_VERIFY_WITH_TIMEOUT(session.consolePort() || !session.isActive(), 20000);
    QVERIFY2(session.consolePort(), qPrintable(session.log()));
    VmConsole console;
    connect(&console, &VmConsole::transportChanged, this, [&] {
        qInfo() << "QEMU console" << console.snapshot().size() << "D3D11" << console.usingGpuFrames()
                << "EVQ1" << console.usingSharedFrames();
    });
    connect(&console, &VmConsole::connectionError, this, [](const QString &error) { qWarning() << error; });
    console.connectToLocalHost(session.consolePort(), true, true);
    QTRY_VERIFY_WITH_TIMEOUT(console.isConnected(), 10000);
    for (int i = 0; i < 8; i++) {
        QTest::keyClick(&console, Qt::Key_Space);
        QTest::qWait(400);
    }
    QTest::qWait(23000);
    QTest::keyClick(&console, Qt::Key_F10, Qt::ShiftModifier, 40);
    QTest::qWait(1700);
    auto run = [&](const QString &line) {
        QTest::keyClicks(&console, line, Qt::NoModifier, 22);
        QTest::keyClick(&console, Qt::Key_Return, Qt::NoModifier, 50);
    };
    run("wpeutil initializenetwork");
    QTest::qWait(4500);
    QTest::keyClicks(&console, "start e", Qt::NoModifier, 22);
    QTest::keyClick(&console, Qt::Key_Semicolon, Qt::ShiftModifier, 40);
    run("\\clipboard.exe");
    auto &channel = session.clipboard();
    QTRY_VERIFY_WITH_TIMEOUT(channel.ready(), 10000);
    QSignalSpy received(&channel, &launcher::ClipboardChannel::textReceived);
    channel.enable(true);
    const QString value = QStringLiteral("Workbench 中文 123");
    QVERIFY(channel.sendText(value));
    QTest::qWait(900);
    QCOMPARE(received.size(), 0);
    QTest::keyClick(&console, Qt::Key_Tab, Qt::AltModifier, 50);
    QTest::qWait(500);
    run("notepad");
    QTest::qWait(1400);
    for (auto key : {Qt::Key_V, Qt::Key_A, Qt::Key_C}) {
        QTest::keyClick(&console, key, Qt::ControlModifier, 45);
        QTest::qWait(250);
    }
    QTRY_COMPARE_WITH_TIMEOUT(received.count(), 1, 5000);
    QCOMPARE(received.first().first().toString(), value);
    channel.enable(false);
    QVERIFY(!channel.sendText(value));
    QVERIFY(console.usingGpuFrames());
}

void VmConsoleTests::bootWindowsVenusDesktop()
{
    const auto library = qEnvironmentVariable("EVQ_TEST_VENUS_LIBRARY");
    if (library.isEmpty()) QSKIP("Requires an isolated vgpu3d WDDM image and lab runtime");
    QString error;
    const auto profiles = launcher::VmProfileStore(library).load(&error);
    QVERIFY2(profiles.size() == 1, qPrintable(error));
    auto profile = profiles.front();
    QVERIFY(profile.windowsVenus && profile.windowsGpuConsole && !profile.baseImage.isEmpty());
    QVERIFY(!profile.networkEnabled);
    QTemporaryDir scratch;
    QVERIFY(scratch.isValid());
    profile.diskImage = scratch.filePath("desktop.qcow2");
    launcher::VmSession session;
    session.start(profile);
    const auto cleanup = qScopeGuard([&] {
        if (session.isActive()) {
            session.forceStop();
            QElapsedTimer timer;
            timer.start();
            while (session.isActive() && timer.elapsed() < 5000) QTest::qWait(25);
        }
    });
    QTRY_VERIFY_WITH_TIMEOUT(session.consolePort() || !session.isActive(), 20000);
    QVERIFY2(session.consolePort(), qPrintable(session.log().right(1200)));
    QCOMPARE(session.desktopViewId().size(), 16);
    VmConsole console;
    console.resize(640, 480);
    if (QGuiApplication::platformName() == "windows") console.show();
    console.connectToLocalHost(session.consolePort(), false, true, session.desktopViewId());
    QTRY_VERIFY_WITH_TIMEOUT(console.isConnected() && console.frameRevision(), 10000);
    QVERIFY(!console.usingGpuFrames());
    qInfo() << "Boot RFB, QEMU PID" << session.pid();
    QTRY_VERIFY_WITH_TIMEOUT(console.usingGpuFrames() || !session.isActive(), 90000);
    QVERIFY2(console.usingGpuFrames(), qPrintable(session.log().right(1200)));
    QCOMPARE(console.snapshot().size(), QSize(1024, 768));
    qInfo() << "DWM desktop received";
    // Pause during the actual boot animation. A stationary lock screen can
    // legitimately stop submitting frames for a minute between clock ticks.
    const auto first = console.frameRevision();
    QTRY_VERIFY_WITH_TIMEOUT(console.usingGpuFrames() && console.frameRevision() >= first + 2, 15000);
    session.setPaused(true);
    QTRY_COMPARE_WITH_TIMEOUT(session.state(), launcher::VmSession::State::Paused, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!console.usingGpuFrames(), 5000);
    QVERIFY(console.isConnected());
    qInfo() << "Paused, back on RFB";
    const auto before = console.frameRevision();
    session.setPaused(false);
    QTRY_COMPARE_WITH_TIMEOUT(session.state(), launcher::VmSession::State::Running, 5000);
    QTest::keyClick(&console, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(console.usingGpuFrames() && console.frameRevision() > before, 15000);
    qInfo() << "Pause fallback and DWM recovery passed";
    QTest::qWait(12000);
    session.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(!session.isActive(), 60000);
    QCOMPARE(session.state(), launcher::VmSession::State::Stopped);
}

void VmConsoleTests::measureWindowsVenusPacing()
{
    const auto id = QByteArray::fromHex(qgetenv("EVQ_TEST_VIEW_ID"));
    const auto port = qEnvironmentVariable("EVQ_TEST_VIEW_PORT").toUShort();
    if (!port || id.size()!=16) QSKIP("Requires scene.cmd pace on a dedicated 1024x768 lab desktop");
    VmConsole console;
    console.resize(640,480);
    if (QGuiApplication::platformName() == "windows") console.show();
    console.connectToLocalHost(port, false, true, id);
    QElapsedTimer clock;
    clock.start();
    quint64 revision = 0;
    auto edge = [&]() {
        if (!console.usingGpuFrames() || console.frameRevision()==revision) return -1;
        revision = console.frameRevision();
        const auto frame = console.snapshot();
        if (frame.size()!=QSize(1024,768) || frame.pixel(260,140)!=qRgb(0,255,0)
            || frame.pixel(260,260)!=qRgb(0,0,0) || frame.pixel(192,140)!=qRgb(255,255,0)
            || frame.pixel(192,260)!=qRgb(255,0,0)) return -1;
        int x=0;
        while (x<112 && frame.pixel(80+x,140)==qRgb(0,0,255)) ++x;
        return x;
    };
    int previous=-1;
    QList<qint64> ticks, response;
    while (clock.elapsed()<75000) {
        QTest::qWait(1);
        const int x=edge();
        if (x==80) break;
        if (x>=0 && x<=60 && x!=previous) {
            previous=x;
            ticks << clock.nsecsElapsed()/1000;
        }
    }
    QVERIFY(clock.elapsed()<75000 && ticks.size()>10);
    // One request at a time. Only the expected guest-rendered edge counts.
    for (int i=0;i<24;i++) {
        const qint64 start=clock.nsecsElapsed()/1000;
        QTest::keyClick(&console,Qt::Key_F8);
        int x=-1;
        do {
            QTest::qWait(1);
            x=edge();
        } while (x!=(i%2 ? 80 : 96) && clock.nsecsElapsed()/1000-start<4000000);
        QCOMPARE(x,i%2 ? 80 : 96);
        response << clock.nsecsElapsed()/1000-start;
    }
    qInfo() << "change_us" << ticks;
    qInfo() << "response_us" << response;
}

void VmConsoleTests::compareWindowsVenusDesktop()
{
    const auto id = QByteArray::fromHex(qgetenv("EVQ_TEST_VIEW_ID"));
    const quint16 port = qEnvironmentVariable("EVQ_TEST_VIEW_PORT").toUShort();
    if (id.size() != 16 || !port) QSKIP("Requires a dedicated Windows Venus desktop");
    VmConsole gpu, raw;
    gpu.resize(640, 480);
    if (QGuiApplication::platformName() == "windows") gpu.show();
    raw.connectToLocalHost(port);
    gpu.connectToLocalHost(port, false, true, id);
    QTRY_VERIFY_WITH_TIMEOUT(gpu.isConnected() && raw.isConnected(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(gpu.usingGpuFrames(), 30000);
    int changes = 0, matches = 0;
    QImage last;
    QElapsedTimer elapsed;
    elapsed.start();
    while (elapsed.elapsed() < 15000) {
        QTest::qWait(100);
        if (!gpu.usingGpuFrames()) continue;
        const auto current = gpu.snapshot();
        QCOMPARE(current.size(), QSize(1024, 768));
        if (last != current) {
            last = current;
            ++changes;
        }
        if (raw.snapshot() == current) ++matches;
    }
    qInfo() << "DWM changes" << changes << "RFB matches" << matches
            << "revisions" << gpu.frameRevision() << "elapsed ms" << elapsed.elapsed();
    QVERIFY(changes >= 3);
    QVERIFY(matches > 0);
    gpu.disconnectFromHost();
    QVERIFY(!gpu.usingGpuFrames());
    gpu.connectToLocalHost(port, false, true, id);
    QTRY_VERIFY_WITH_TIMEOUT(gpu.usingGpuFrames(), 10000);
}

void VmConsoleTests::resizeWindowsVenusDesktop()
{
    const auto id = QByteArray::fromHex(qgetenv("EVQ_TEST_VIEW_ID"));
    const auto port = qEnvironmentVariable("EVQ_TEST_VIEW_PORT").toUShort();
    if (!port || id.size()!=16) QSKIP("Run resize.exe on the dedicated WDDM test desktop");
    VmConsole console;
    connect(&console, &VmConsole::connectionError, this, [](const QString &error) { qWarning() << error; });
    connect(&console, &VmConsole::transportChanged, this, [&] {
        qInfo() << "D3D11" << console.usingGpuFrames() << console.frameSize();
    });
    console.resize(640,480);
    if (QGuiApplication::platformName() == "windows") console.show();
    console.connectToLocalHost(port, false, true, id);
    QTRY_VERIFY_WITH_TIMEOUT(console.usingGpuFrames(), 15000);
    const auto original = console.frameSize();
    qInfo() << "original" << original;
    const auto output = qEnvironmentVariable("EVQ_TEST_RESIZE_MP4");
    launcher::H264Recorder encoder(&console);
    QSignalSpy done(&encoder, &launcher::H264Recorder::completed);
    if (!output.isEmpty()) {
        encoder.start(output);
        QVERIFY(encoder.direct());
    }
    QTRY_VERIFY_WITH_TIMEOUT(console.usingGpuFrames() && console.frameSize() != original, 12000);
    qInfo() << "resized" << console.frameSize();
    QCOMPARE(console.snapshot().size(), console.frameSize());
    if (!output.isEmpty()) {
        QTRY_COMPARE_WITH_TIMEOUT(done.count(), 1, 5000);
        QCOMPARE(done.front()[0].toString(), output);
        QVERIFY(done.front()[1].toString().contains(QStringLiteral("尺寸改变")));
        QVERIFY(QFileInfo(output).size() > 0);
        qInfo() << "saved prior resolution on mode change";
    }
    QTRY_VERIFY_WITH_TIMEOUT(console.usingGpuFrames() && console.frameSize() == original, 20000);
    QCOMPARE(console.snapshot().size(), original);
}

void VmConsoleTests::recordLiveAmf()
{
    const quint16 port = qEnvironmentVariable("EVQ_TEST_GPU_PORT").toUShort();
    const auto file = qEnvironmentVariable("EVQ_TEST_AMF_FILE");
    if (!port || file.isEmpty()) QSKIP("Set EVQ_TEST_GPU_PORT and EVQ_TEST_AMF_FILE");
    VmConsole gpu;
    const auto id = QByteArray::fromHex(qgetenv("EVQ_TEST_VIEW_ID"));
    gpu.connectToLocalHost(port, true, true, id);
    QTRY_VERIFY_WITH_TIMEOUT(gpu.usingGpuFrames(), 8000);
    launcher::H264Recorder encoder(&gpu);
    QSignalSpy done(&encoder, &launcher::H264Recorder::completed);
    encoder.start(file);
    if (!id.isEmpty()) {
        QVERIFY(encoder.direct());
        QTRY_VERIFY_WITH_TIMEOUT(encoder.encoderPid() || done.count(), 5000);
        qInfo() << "AMF PID" << encoder.encoderPid();
    }
    QTest::qWait(qBound(1800, qEnvironmentVariableIntValue("EVQ_TEST_AMF_MS"), 15000));
    encoder.stop();
    QTRY_COMPARE_WITH_TIMEOUT(done.count(), 1, 15000);
    auto result = done.takeFirst();
    QVERIFY2(result[1].toString().isEmpty(), qPrintable(result[1].toString()));
    if (!id.isEmpty()) {
        qInfo() << "GPU texture updates" << encoder.gpuFrames() << "RFB uploads" << encoder.rawFrames();
        QVERIFY(encoder.gpuFrames() > 0);
    }
    QCOMPARE(result[0].toString(), file);
    QVERIFY(QFileInfo(file).size() > 0);
}

void VmConsoleTests::compareLiveGpuConsole()
{
    const quint16 port = qEnvironmentVariable("EVQ_TEST_GPU_PORT").toUShort();
    if (!port) QSKIP("Set EVQ_TEST_GPU_PORT to a stationary EVQ2 server");
    VmConsole raw, gpu;
    gpu.resize(640, 480);
    const bool visible = QGuiApplication::platformName() == "windows";
    if (visible) gpu.show();
    raw.connectToLocalHost(port);
    gpu.connectToLocalHost(port, true, true);
    QTRY_VERIFY_WITH_TIMEOUT(gpu.usingGpuFrames(), 8000);
    QTRY_COMPARE_WITH_TIMEOUT(raw.snapshot(), gpu.snapshot(), 6000);
    QVERIFY(!gpu.snapshot().isNull());
    if (qEnvironmentVariableIsSet("EVQ_TEST_WINPE_TABS")) {
        const auto previous = gpu.snapshot();
        QTest::keyClick(&gpu, Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(gpu.snapshot() != previous, 4000);
        QTRY_COMPARE_WITH_TIMEOUT(raw.snapshot(), gpu.snapshot(), 4000);
    }
    gpu.resize(800, 500);
    QTest::qWait(100);
    QVERIFY(gpu.usingGpuFrames());
    gpu.disconnectFromHost();
    QVERIFY(!gpu.usingGpuFrames());
    gpu.connectToLocalHost(port, true, true);
    QTRY_VERIFY_WITH_TIMEOUT(gpu.usingGpuFrames(), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(raw.snapshot(), gpu.snapshot(), 5000);
}

void VmConsoleTests::compareLiveSharedConsole()
{
    const quint16 port = qEnvironmentVariable("EVQ_TEST_STATIC_VNC_PORT").toUShort();
    if (!port) QSKIP("Set EVQ_TEST_STATIC_VNC_PORT to an isolated, stationary EVQ1 console");
    VmConsole raw, shared;
    raw.resize(1024, 768);
    shared.resize(raw.size());
    raw.connectToLocalHost(port);
    shared.connectToLocalHost(port, true);
    QTRY_VERIFY_WITH_TIMEOUT(shared.usingSharedFrames(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(raw.isConnected(), 5000);
    const auto expected = shared.grab().toImage();
    QTRY_COMPARE_WITH_TIMEOUT(raw.grab().toImage(), expected, 5000);
    shared.disconnectFromHost();
    QVERIFY(!shared.usingSharedFrames());
    shared.connectToLocalHost(port, true);
    QTRY_VERIFY_WITH_TIMEOUT(shared.usingSharedFrames(), 5000);
    QCOMPARE(shared.grab().toImage(), expected);
}
#endif

QTEST_MAIN(VmConsoleTests)
#include "vm_console_tests.moc"
