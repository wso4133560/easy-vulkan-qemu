#include "vm_profile.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace launcher;

class VmProfileTests final : public QObject {
    Q_OBJECT

private slots:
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
                "qemuDirectory": "../qemu"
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
