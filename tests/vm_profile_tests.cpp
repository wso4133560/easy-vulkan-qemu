#include "vm_profile.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace launcher;

namespace {
bool createEmptyFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly);
}
} // namespace

class VmProfileTests final : public QObject {
    Q_OBJECT

private slots:
#ifdef Q_OS_WIN
    void isolatedWindowsVenus()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        auto p = makeVmProfile("WDDM");
        p.qemuDirectory = dir.path();
        p.diskImage = dir.filePath("test.qcow2");
        p.windowsVenus = p.windowsGpuConsole = true;
        p.networkEnabled = false;
        QVERIFY(createEmptyFile(p.diskImage));
        QVERIFY(createEmptyFile(dir.filePath("evq-wddm-lab.exe")));
        QVERIFY(createEmptyFile(vmImageTool(p)));
        QVERIFY(!validateVmProfile(p).isEmpty());
        QVERIFY(createEmptyFile(dir.filePath("evq-media.dll")));
        QVERIFY(validateVmProfile(p).isEmpty());
        VmProfileStore store(dir.filePath("test.json"));
        QString error;
        QVERIFY(store.save({p}, &error));
        const auto profiles = store.load(&error);
        QCOMPARE(profiles.size(), 1);
        QVERIFY(profiles[0].windowsVenus);
        const auto args = buildVmArguments(profiles[0], 12345);
        QCOMPARE(args.at(args.indexOf("-vga") + 1), "none");
        QCOMPARE(args.count("virtio-vga,hostmem=4G,xres=1024,yres=768"), 1);
        QVERIFY(!args.join(' ').contains("rendernode"));
        p.vulkanEnabled = true;
        QVERIFY(!validateVmProfile(p).isEmpty());
        p.vulkanEnabled = false;
        p.extraArguments = {"-cpu", "host"};
        QVERIFY(!validateVmProfile(p).isEmpty());
    }
#endif
    void storePersistsConfiguration()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("db/library.json"));
        const VmProfileStore store(path);
        auto profile = makeVmProfile(QStringLiteral("Ubuntu Vulkan"));
        profile.baseImage = QStringLiteral("D:/VM/Ubuntu Base.qcow2");
        profile.diskImage = QStringLiteral("D:/VM/Ubuntu Active.qcow2");
        profile.seedImage = QStringLiteral("D:/VM/Init.iso");
        profile.memoryMiB = 5120;
        profile.vulkanEnabled = true;
        profile.windowsSharedConsole = true;
        profile.windowsGpuConsole = true;
        profile.windowsClipboard = true;
        profile.extraArguments = {QStringLiteral("-uuid"), profile.id};
        QString error;
        QVERIFY2(store.save({profile}, &error), qPrintable(error));
        const auto loaded = store.load(&error);
        QCOMPARE(error, QString{});
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(loaded.first().id, profile.id);
        QCOMPARE(loaded.first().name, profile.name);
        QCOMPARE(loaded.first().baseImage, profile.baseImage);
        QCOMPARE(loaded.first().diskImage, profile.diskImage);
        QCOMPARE(loaded.first().seedImage, profile.seedImage);
        QCOMPARE(loaded.first().memoryMiB, 5120);
        QVERIFY(loaded.first().vulkanEnabled);
        QVERIFY(loaded.first().windowsSharedConsole);
        QVERIFY(loaded.first().windowsGpuConsole);
        QVERIFY(loaded.first().windowsClipboard);
        const auto args = buildVmArguments(loaded.first(), 1234, 2345);
        QVERIFY(args.join(' ').contains("guestfwd=tcp:10.0.2.100:48621-tcp:127.0.0.1:2345"));
        QVERIFY(args.join(' ').contains("EVQTOOLS.iso,media=cdrom,readonly=on"));
        QCOMPARE(loaded.first().extraArguments, profile.extraArguments);

        QVERIFY(!store.save({profile, profile}, &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(store.load(&error).size(), 1);
        QCOMPARE(error, QString{});
    }

    void invalidStoreIsReported()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QFile invalid(directory.filePath(QStringLiteral("library.json")));
        QVERIFY(invalid.open(QIODevice::WriteOnly));
        QCOMPARE(invalid.write("{invalid"), 8);
        invalid.close();
        QString error;
        QVERIFY(VmProfileStore(invalid.fileName()).load(&error).isEmpty());
        QVERIFY(!error.isEmpty());
    }

    void importingKeepsExistingEdits()
    {
        const QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const VmProfileStore existing(directory.filePath(QStringLiteral("library.json")));
        const VmProfileStore incoming(directory.filePath(QStringLiteral("setup.json")));
        auto original = makeVmProfile(QStringLiteral("本机 Ubuntu"));
        original.diskImage = directory.filePath(QStringLiteral("ubuntu.qcow2"));
        auto repeated = original;
        repeated.name = QStringLiteral("安装器默认名称");
        auto alias = makeVmProfile(QStringLiteral("重复磁盘"));
        alias.diskImage = original.diskImage;
        auto other = makeVmProfile(QStringLiteral("第二台虚拟机"));
        other.diskImage = directory.filePath(QStringLiteral("second.qcow2"));
        QVERIFY(existing.save({original}));
        QVERIFY(incoming.save({repeated, alias, other}));
        QString error;
        QVERIFY2(existing.importFile(incoming.filePath(), &error), qPrintable(error));
        const auto loaded = existing.load(&error);
        QCOMPARE(loaded.size(), 2);
        QCOMPARE(loaded.at(0).name, original.name);
        QCOMPARE(loaded.at(1).name, other.name);
    }

    void relativeImportPathsUseSourceDirectory()
    {
        const QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVERIFY(QDir().mkpath(directory.filePath(QStringLiteral("source"))));
        QFile source(directory.filePath(QStringLiteral("source/virtual-machines.json")));
        QVERIFY(source.open(QIODevice::WriteOnly));
        const QByteArray json = R"({
            "schemaVersion": 1,
            "profiles": [{
                "id": "349b2cc3-2c48-43d2-8a9c-ab1a480b0fa6",
                "name": "Ubuntu",
                "diskImage": "disks/ubuntu.qcow2",
                "qemuDirectory": "../qemu",
                "sshUser": "test-guest",
                "sshIdentityFile": "guest keys/identity",
                "sshKnownHostsFile": "../verified hosts"
            }]
        })";
        QCOMPARE(source.write(json), json.size());
        source.close();
        const VmProfileStore store(directory.filePath(QStringLiteral("library.json")));
        QVERIFY(store.importFile(source.fileName()));
        const auto profiles = store.load();
        QCOMPARE(profiles.size(), 1);
        QCOMPARE(profiles[0].diskImage, directory.filePath(QStringLiteral("source/disks/ubuntu.qcow2")));
        QCOMPARE(profiles[0].qemuDirectory, directory.filePath(QStringLiteral("qemu")));
        QFile saved(store.filePath());
        QVERIFY(saved.open(QIODevice::ReadOnly));
        const auto record = QJsonDocument::fromJson(saved.readAll()).object()
                                .value(QStringLiteral("profiles")).toArray().first().toObject();
        QCOMPARE(record.value(QStringLiteral("sshUser")).toString(), QStringLiteral("test-guest"));
        QCOMPARE(record.value(QStringLiteral("sshIdentityFile")).toString(),
                 directory.filePath(QStringLiteral("source/guest keys/identity")));
        QCOMPARE(record.value(QStringLiteral("sshKnownHostsFile")).toString(),
                 directory.filePath(QStringLiteral("verified hosts")));
    }

    void oldProfileDiscoversOneCompleteSshDirectory()
    {
        const QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QFile oldLibrary(directory.filePath(QStringLiteral("old-library.json")));
        QVERIFY(oldLibrary.open(QIODevice::WriteOnly));
        const QByteArray oldJson = R"({
            "schemaVersion": 1,
            "profiles": [{
                "id": "349b2cc3-2c48-43d2-8a9c-ab1a480b0fa6",
                "name": "Existing Ubuntu",
                "diskImage": "overlay/live.qcow2",
                "baseImage": "base/ubuntu.img"
            }]
        })";
        QCOMPARE(oldLibrary.write(oldJson), oldJson.size());
        oldLibrary.close();
        const auto profiles = VmProfileStore(oldLibrary.fileName()).load();
        QCOMPARE(profiles.size(), 1);
        const auto &profile = profiles.first();
        QCOMPARE(profile.sshUser, QStringLiteral("ubuntu"));
        QVERIFY(!profile.windowsSharedConsole);
        QVERIFY(!profile.windowsGpuConsole);
        QVERIFY(!profile.windowsClipboard);
        QVERIFY(profile.sshIdentityFile.isEmpty());
        QVERIFY(profile.sshKnownHostsFile.isEmpty());
        const QDir overlay(directory.filePath(QStringLiteral("overlay/.ssh")));
        const QDir base(directory.filePath(QStringLiteral("base/.ssh")));
        QVERIFY(overlay.mkpath(QStringLiteral(".")));
        QVERIFY(base.mkpath(QStringLiteral(".")));
        const QString overlayKey = overlay.filePath(QStringLiteral("guest_ed25519"));
        const QString overlayHosts = overlay.filePath(QStringLiteral("known_hosts"));
        const QString baseKey = base.filePath(QStringLiteral("guest_ed25519"));
        const QString baseHosts = base.filePath(QStringLiteral("known_hosts"));

        QVERIFY(createEmptyFile(overlayKey));
        QVERIFY(createEmptyFile(baseHosts));
        QVERIFY(vmGuestIdentityFile(profile).isEmpty());
        QVERIFY(vmGuestKnownHostsFile(profile).isEmpty());
        QVERIFY(createEmptyFile(baseKey));
        QCOMPARE(vmGuestIdentityFile(profile), baseKey);
        QCOMPARE(vmGuestKnownHostsFile(profile), baseHosts);
        QVERIFY(createEmptyFile(overlayHosts));
        QCOMPARE(vmGuestIdentityFile(profile), overlayKey);
        QCOMPARE(vmGuestKnownHostsFile(profile), overlayHosts);

        auto withOnePath = profile;
        withOnePath.sshIdentityFile = baseKey;
        QCOMPARE(vmGuestKnownHostsFile(withOnePath), baseHosts);
        withOnePath.sshIdentityFile = directory.filePath(QStringLiteral("other key"));
        QVERIFY(vmGuestKnownHostsFile(withOnePath).isEmpty());
        withOnePath.sshIdentityFile.clear();
        withOnePath.sshKnownHostsFile = baseHosts;
        QCOMPARE(vmGuestIdentityFile(withOnePath), baseKey);

        const QString oldCurrent = QDir::currentPath();
        const auto restore = qScopeGuard([oldCurrent] { QDir::setCurrent(oldCurrent); });
        QVERIFY(QDir::setCurrent(directory.filePath(QStringLiteral("overlay"))));
        VmProfile withoutImages;
        QVERIFY(vmGuestIdentityFile(withoutImages).isEmpty());
        QVERIFY(vmGuestKnownHostsFile(withoutImages).isEmpty());
    }

    void explicitSshFilesTakePrecedenceAndDoNotBlockLaunch()
    {
        const QTemporaryDir directory;
        QVERIFY(directory.isValid());
        VmProfile profile;
        profile.name = QStringLiteral("Ubuntu");
        profile.qemuDirectory = directory.path();
        profile.diskImage = directory.filePath(QStringLiteral("disk.qcow2"));
        profile.vulkanEnabled = true;
        profile.hostSshPort = 22342;
        QVERIFY(createEmptyFile(vmQemuBinary(profile)));
        QVERIFY(createEmptyFile(vmImageTool(profile)));
        QVERIFY(createEmptyFile(profile.diskImage));
        QVERIFY(QDir().mkpath(directory.filePath(QStringLiteral(".ssh"))));
        QVERIFY(createEmptyFile(directory.filePath(QStringLiteral(".ssh/guest_ed25519"))));
        QVERIFY(createEmptyFile(directory.filePath(QStringLiteral(".ssh/known_hosts"))));
        profile.sshIdentityFile = directory.filePath(QStringLiteral("missing key"));
        profile.sshKnownHostsFile = directory.path();
        profile.sshUser = QStringLiteral("-guest");
        QCOMPARE(vmGuestIdentityFile(profile), profile.sshIdentityFile);
        QCOMPARE(vmGuestKnownHostsFile(profile), profile.sshKnownHostsFile);
        const auto issues = vulkanGuestConfigurationIssues(profile).join(QLatin1Char('\n'));
        QVERIFY2(issues.contains(QStringLiteral("私钥")), qPrintable(issues));
        QVERIFY2(issues.contains(QStringLiteral("known_hosts")), qPrintable(issues));
        QVERIFY2(issues.contains(QStringLiteral("用户名")), qPrintable(issues));
        QVERIFY(!QDir::fromNativeSeparators(issues).contains(directory.path(), Qt::CaseInsensitive));
        const auto launchIssues = validateVmProfile(profile);
        QVERIFY2(launchIssues.isEmpty(), qPrintable(launchIssues.join(QLatin1Char('\n'))));
    }

    void vulkanDiagnosticsCheckHostAndGuestPrerequisites()
    {
        const QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto oldPath = qgetenv("PATH");
        const auto restore = qScopeGuard([oldPath] { qputenv("PATH", oldPath); });
        qputenv("PATH", QFile::encodeName(directory.path()));
        VmProfile profile;
        profile.networkEnabled = false;
        const auto missing = vulkanGuestConfigurationIssues(profile).join(QLatin1Char('\n'));
        for (const auto &field : {QStringLiteral("gfxstream"), QStringLiteral("网络"),
                                  QStringLiteral("端口"), QStringLiteral("OpenSSH"),
                                  QStringLiteral("私钥"), QStringLiteral("known_hosts")}) {
            QVERIFY2(missing.contains(field, Qt::CaseInsensitive), qPrintable(missing));
        }
        QVERIFY(vmSshExecutable().isEmpty());
#ifdef Q_OS_WIN
        const auto ssh = directory.filePath(QStringLiteral("ssh.exe"));
#else
        const auto ssh = directory.filePath(QStringLiteral("ssh"));
#endif
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), ssh));
        QCOMPARE(QFileInfo(vmSshExecutable()).canonicalFilePath(), QFileInfo(ssh).canonicalFilePath());
        profile.sshIdentityFile = directory.filePath(QStringLiteral("VM identity"));
        profile.sshKnownHostsFile = directory.filePath(QStringLiteral("verified hosts"));
        QVERIFY(createEmptyFile(profile.sshIdentityFile));
        QVERIFY(createEmptyFile(profile.sshKnownHostsFile));
        profile.vulkanEnabled = true;
        profile.networkEnabled = true;
        profile.hostSshPort = 22342;
        profile.sshUser = QStringLiteral("build.bot-2");
        QCOMPARE(vulkanGuestConfigurationIssues(profile), QStringList{});
#ifdef Q_OS_WIN
        {
            const auto key = profile.sshIdentityFile.toStdWString();
            const auto lock = CreateFileW(key.c_str(), GENERIC_READ, 0, nullptr,
                                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            QVERIFY(lock != INVALID_HANDLE_VALUE);
            const auto release = qScopeGuard([lock] { CloseHandle(lock); });
            QVERIFY(!vulkanGuestConfigurationIssues(profile).filter(QStringLiteral("私钥")).isEmpty());
        }
#endif
        profile.hostSshPort = 65536;
        QVERIFY(!vulkanGuestConfigurationIssues(profile).isEmpty());
        profile.hostSshPort = 22;
        for (const auto &user : {QString{}, QStringLiteral("-F"), QStringLiteral("a@b"),
                                 QStringLiteral("guest name"), QStringLiteral("guest\n")}) {
            profile.sshUser = user;
            QVERIFY(!vulkanGuestConfigurationIssues(profile).isEmpty());
        }
    }

    void managedEndpointsAndStorageOptions()
    {
        auto ubuntu = makeVmProfile(QStringLiteral("Ubuntu"));
        ubuntu.diskImage = QStringLiteral("D:/VM/Ubuntu, data/disk.qcow2");
        ubuntu.seedImage = QStringLiteral("D:/VM/Ubuntu, data/seed.iso");
        ubuntu.vulkanEnabled = true;
        ubuntu.hostSshPort = 22342;
        const QStringList args = buildVmArguments(ubuntu, 46685);
        QVERIFY(args.contains(QStringLiteral("tcp:127.0.0.1:46685,server=on,wait=off")));
        QVERIFY(args.contains(QStringLiteral("127.0.0.1:30,to=99")));
        QVERIFY(args.contains(QStringLiteral("file=D:/VM/Ubuntu,, data/disk.qcow2,if=virtio,format=qcow2")));
        QVERIFY(args.contains(QStringLiteral("file=D:/VM/Ubuntu,, data/seed.iso,media=cdrom,readonly=on")));
        QVERIFY(args.contains(QStringLiteral("virtio-gpu-rutabaga-pci,gfxstream-vulkan=on,wsi=surfaceless,hostmem=512M")));
        QVERIFY(args.contains(QStringLiteral("user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:22342-:22")));

        auto windows = makeVmProfile(QStringLiteral("Windows"));
        windows.diskImage = QStringLiteral("D:/VM/Windows/disk.qcow2");
        windows.diskBus = QStringLiteral("ide");
        windows.networkEnabled = false;
        const auto windowsArgs = buildVmArguments(windows, 46686);
        QVERIFY(windowsArgs.contains(QStringLiteral("file=D:/VM/Windows/disk.qcow2,if=ide,format=qcow2")));
        QVERIFY(!windowsArgs.join(QLatin1Char(' ')).contains(QStringLiteral("gfxstream-vulkan")));
        QCOMPARE(windowsArgs.value(windowsArgs.indexOf(QStringLiteral("-nic")) + 1), QStringLiteral("none"));
        windows.extraArguments = {QStringLiteral("-qmp"), QStringLiteral("stdio")};
        QVERIFY(validateVmProfile(windows).join(QLatin1Char(' ')).contains(QStringLiteral("-qmp")));
    }

    void venusDeviceAndFirmware()
    {
        const QTemporaryDir dir;
        auto p = makeVmProfile(QStringLiteral("Windows Venus"));
        p.venusEnabled = true;
        p.accelerator = QStringLiteral("kvm");
        p.memoryMiB = 8192;
        p.uefiCode = dir.filePath(QStringLiteral("fw,code.fd"));
        p.uefiVars = dir.filePath(QStringLiteral("wddm-vars.fd"));
        p.diskImage = dir.filePath(QStringLiteral("windows.qcow2"));
        const VmProfileStore store(dir.filePath(QStringLiteral("library.json")));
        QString error;
        QVERIFY2(store.save({p}, &error), qPrintable(error));
        const auto saved = store.load(&error);
        QCOMPARE(saved.size(), 1);
        QVERIFY(saved.first().venusEnabled);
        QVERIFY(!saved.first().vulkanEnabled);
        QCOMPARE(saved.first().renderNode, p.renderNode);
        QCOMPARE(saved.first().uefiVars, p.uefiVars);
        const QStringList args = buildVmArguments(saved.first(), 4444);
        QVERIFY(args.contains(QStringLiteral("virtio-vga-gl,blob=true,hostmem=4G,venus=true")));
        QVERIFY(args.contains(QStringLiteral("memory-backend-memfd,id=vmram,size=8192M,share=on")));
        QCOMPARE(args.value(args.indexOf(QStringLiteral("-vga")) + 1), QStringLiteral("none"));
        QVERIFY(args.contains(QStringLiteral("egl-headless,rendernode=/dev/dri/renderD128")));
        QVERIFY(args.join(QLatin1Char(' ')).contains(QStringLiteral("readonly=on,file=") + dir.filePath(QStringLiteral("fw,,code.fd"))));
        QVERIFY(args.contains(QStringLiteral("if=pflash,unit=1,format=raw,file=") + p.uefiVars));
        QVERIFY(!saved.first().venusInstallDisplay);
        p.venusInstallDisplay = true;
        QVERIFY2(store.save({p}, &error), qPrintable(error));
        const auto install = store.load().first();
        QVERIFY(install.venusInstallDisplay);
        auto expectedInstallArgs = args;
        expectedInstallArgs[args.indexOf(QStringLiteral("-vga")) + 1] = QStringLiteral("std");
        expectedInstallArgs[args.indexOf(QStringLiteral("-display")) + 1] = QStringLiteral("none");
        const auto gpu = expectedInstallArgs.indexOf(QStringLiteral("virtio-vga-gl,blob=true,hostmem=4G,venus=true"));
        QCOMPARE(expectedInstallArgs.value(gpu - 1), QStringLiteral("-device"));
        expectedInstallArgs.remove(gpu - 1, 2);
        QCOMPARE(buildVmArguments(install, 4444), expectedInstallArgs);
        p.venusInstallDisplay = false;
        QCOMPARE(buildVmArguments(p, 4444), args);
        auto other = makeVmProfile(QStringLiteral("Other VM"));
        other.venusEnabled = true;
        other.uefiVars = p.uefiVars;
        QVERIFY(!store.save({p, other}, &error));
        other.uefiVars.clear();
        other.diskImage = p.uefiVars;
        QVERIFY(!store.save({p, other}, &error));
        QCOMPARE(store.load().size(), 1);
        p.vulkanEnabled = true;
        QVERIFY(validateVmProfile(p).join(QLatin1Char(' ')).contains(QStringLiteral("单一 Venus")));
    }

    void doubleDashDoesNotOverrideManagedOptions()
    {
        auto profile = makeVmProfile(QStringLiteral("Ubuntu"));
        const QStringList reserved{QStringLiteral("qmp"), QStringLiteral("drive"),
                                   QStringLiteral("vnc"), QStringLiteral("readconfig")};
        for (const auto &option : reserved) {
            profile.extraArguments = {QStringLiteral("--") + option, QStringLiteral("value")};
            const auto errors = validateVmProfile(profile).join(QLatin1Char(' '));
            QVERIFY2(errors.contains(QStringLiteral("-") + option), qPrintable(option));
        }
    }
};

QTEST_GUILESS_MAIN(VmProfileTests)
#include "vm_profile_tests.moc"
