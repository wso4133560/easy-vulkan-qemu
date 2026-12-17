#include "main_window.h"
#include "vm_console.h"
#include "vm_profile.h"
#include "vm_settings_dialog.h"

#include <QComboBox>
#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QtTest>

using namespace launcher;

namespace {

QJsonObject exportDiagnostics(QPushButton *button, const QString &path)
{
    const bool wasNonNative = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    const auto restore = qScopeGuard([wasNonNative] {
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, wasNonNative);
    });
    QTimer::singleShot(0, button, [path] {
        if (auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget())) {
            dialog->setOption(QFileDialog::DontConfirmOverwrite);
            dialog->selectFile(path);
            QMetaObject::invokeMethod(dialog, "accept", Qt::QueuedConnection);
        }
    });
    button->click();
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject{};
}

} // namespace

class VmWorkbenchTests final : public QObject {
    Q_OBJECT

private slots:
    void freshProfilesOfferGfxstream()
    {
        const auto fresh = makeVmProfile(QStringLiteral("New VM"));
        VmSettingsDialog dialog(fresh, {}, {}, {});
        auto *graphics = dialog.findChild<QComboBox *>("graphicsPreset");
        QVERIFY(graphics);
        const int gfxstream = graphics->findText(QStringLiteral("gfxstream"), Qt::MatchContains);
        QCOMPARE(gfxstream, 1);
        QVERIFY(graphics->model()->flags(graphics->model()->index(gfxstream, 0)) & Qt::ItemIsEnabled);
        graphics->setCurrentIndex(gfxstream);
        QVERIFY(dialog.profile().vulkanEnabled);
        QVERIFY(!dialog.profile().venusEnabled);
        QCOMPARE(dialog.profile().accelerator, fresh.accelerator);
#ifdef Q_OS_WIN
        auto *shared = dialog.findChild<QCheckBox *>("windowsSharedConsole");
        QVERIFY(shared && !shared->isChecked());
        shared->setChecked(true);
        QVERIFY(dialog.profile().windowsSharedConsole);
        auto *gpu = dialog.findChild<QCheckBox *>("windowsGpuConsole");
        auto *clip = dialog.findChild<QCheckBox *>("windowsClipboard");
        QVERIFY(gpu && gpu->isEnabled() && clip && !clip->isChecked());
        gpu->setChecked(true);
        clip->setChecked(true);
        QVERIFY(dialog.profile().windowsGpuConsole && dialog.profile().windowsClipboard);
        shared->setChecked(false);
        QVERIFY(!gpu->isEnabled());
#endif
        const int venus = graphics->findText(QStringLiteral("Venus"), Qt::MatchContains);
#ifdef Q_OS_LINUX
        QVERIFY(venus > gfxstream);
#elif defined(Q_OS_WIN)
        QVERIFY(venus > gfxstream);
        gpu->setChecked(false);
        graphics->setCurrentIndex(venus);
        QVERIFY(dialog.profile().windowsVenus && !dialog.profile().venusEnabled);
        QVERIFY(!dialog.profile().vulkanEnabled && !shared->isEnabled());
        QVERIFY(gpu->isEnabled() && gpu->isChecked());
        gpu->setChecked(false);
        VmSettingsDialog reopened(dialog.profile(), {}, {}, {});
        QVERIFY(reopened.profile().windowsVenus && !reopened.profile().windowsGpuConsole);
        graphics->setCurrentIndex(0);
        QVERIFY(!dialog.profile().windowsVenus && shared->isEnabled());
#else
        QCOMPARE(venus, -1);
#endif
    }

#ifdef Q_OS_LINUX
    void selectingVenusPreservesImportedSettingsUntilEdited()
    {
        auto imported = makeVmProfile(QStringLiteral("Imported Windows host"));
        imported.accelerator = QStringLiteral("whpx");
        imported.vulkanEnabled = true;
        VmSettingsDialog dialog(imported, {}, {}, {});
        auto *graphics = dialog.findChild<QComboBox *>("graphicsPreset");
        auto *accelerator = dialog.findChild<QComboBox *>("acceleratorPreset");
        auto *renderNode = dialog.findChild<QLineEdit *>("renderNodePath");
        auto *code = dialog.findChild<QLineEdit *>("uefiCodePath");
        auto *vars = dialog.findChild<QLineEdit *>("uefiVarsPath");
        auto *installDisplay = dialog.findChild<QCheckBox *>("venusInstallDisplay");
        QVERIFY(graphics && accelerator && renderNode && code && vars && installDisplay);
        QCOMPARE(dialog.profile().accelerator, imported.accelerator);
        QVERIFY(dialog.profile().vulkanEnabled);
        QVERIFY(!dialog.profile().venusEnabled);

        const int venus = graphics->findText(QStringLiteral("Venus"), Qt::MatchContains);
        QVERIFY(venus >= 0);
        graphics->setCurrentIndex(venus);
        QCOMPARE(accelerator->currentData().toString(), QStringLiteral("kvm"));
        renderNode->setText(QStringLiteral("/dev/dri/renderD129"));
        code->setText(QStringLiteral("/opt/firmware/OVMF_CODE.fd"));
        vars->setText(QStringLiteral("/srv/vms/windows/OVMF_VARS.fd"));
        const auto edited = dialog.profile();
        QVERIFY(edited.venusEnabled);
        QVERIFY(!edited.vulkanEnabled);
        QCOMPARE(edited.renderNode, renderNode->text());
        QCOMPARE(edited.uefiCode, code->text());
        QCOMPARE(edited.uefiVars, vars->text());
        QVERIFY(!edited.venusInstallDisplay);
        installDisplay->setChecked(true);
        auto withInstallDisplay = dialog.profile();
        QVERIFY(withInstallDisplay.venusInstallDisplay);
        VmSettingsDialog reopened(withInstallDisplay, {}, {}, {});
        auto *persistedDisplay = reopened.findChild<QCheckBox *>("venusInstallDisplay");
        QVERIFY(persistedDisplay && persistedDisplay->isChecked());
        persistedDisplay->setChecked(false);
        QVERIFY(reopened.profile().venusEnabled);
        QVERIFY(!reopened.profile().venusInstallDisplay);
    }
#endif

    void profileSelectionChangesWorkspace()
    {
        const QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto previousStore = qgetenv("EASY_VULKAN_QEMU_PROFILE_STORE");
        const auto restore = qScopeGuard([previousStore] { qputenv("EASY_VULKAN_QEMU_PROFILE_STORE", previousStore); });
        const QString path = directory.filePath(QStringLiteral("library.json"));
        qputenv("EASY_VULKAN_QEMU_PROFILE_STORE", QFile::encodeName(path));
        auto ubuntu = makeVmProfile(QStringLiteral("Ubuntu Vulkan"));
        auto windows = makeVmProfile(QStringLiteral("Windows 11"));
        auto wddm = makeVmProfile(QStringLiteral("Windows WDDM"));
        ubuntu.vulkanEnabled = true;
        wddm.accelerator = QStringLiteral("kvm");
        wddm.venusEnabled = true;
        auto install = makeVmProfile(QStringLiteral("Windows VGA setup"));
        install.accelerator = wddm.accelerator;
        install.venusEnabled = true;
        install.venusInstallDisplay = true;
        QVERIFY(VmProfileStore(path).save({ubuntu, windows, wddm, install}));
        MainWindow window;
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto *list = window.findChild<QListWidget *>(QStringLiteral("vmLibrary"));
        auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("vmTabs"));
        auto *vulkan = window.findChild<QLabel *>(QStringLiteral("vmVulkanStatus"));
        QVERIFY(list && tabs && vulkan);
        auto *display = window.findChild<QLabel *>("vmDisplaySummary");
        auto *details = window.findChild<QLabel *>("vulkanCheckDetails");
        auto *verify = window.findChild<QPushButton *>("verifyVulkanButton");
        QVERIFY(display && details && verify);
        QCOMPARE(list->count(), 4);
        list->setCurrentRow(0);
        QCOMPARE(vulkan->text(), QStringLiteral("未初始化"));
        list->setCurrentRow(1);
        QCOMPARE(vulkan->text(), QStringLiteral("未启用"));
        list->setCurrentRow(2);
        QVERIFY(display->text().contains(QStringLiteral("Venus")));
        QVERIFY(details->text().contains(QStringLiteral("WDDM")));
        QVERIFY(!details->text().contains(QStringLiteral("SSH")));
        QVERIFY(verify->isHidden() && !verify->isEnabled());
        list->setCurrentRow(3);
        QVERIFY(display->text().contains(QStringLiteral("VGA")));
        QCOMPARE(vulkan->text(), QStringLiteral("标准 VGA"));
        QVERIFY(details->text().contains(QStringLiteral("Stage.cmd")));
        QVERIFY(verify->isHidden() && !verify->isEnabled());
        list->setCurrentRow(0);
        QVERIFY(!verify->isHidden());
        tabs->setCurrentIndex(1);
        QVERIFY(window.findChild<VmConsole *>(QStringLiteral("vmConsole")));
    }

    void diagnosticsBelongToTheSelectedVm()
    {
        const QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto previousStore = qgetenv("EASY_VULKAN_QEMU_PROFILE_STORE");
        const auto restore = qScopeGuard([previousStore] { qputenv("EASY_VULKAN_QEMU_PROFILE_STORE", previousStore); });
        const auto path = directory.filePath("library.json");
        qputenv("EASY_VULKAN_QEMU_PROFILE_STORE", QFile::encodeName(path));
        auto first = makeVmProfile("Incomplete runtime");
        first.qemuDirectory = directory.filePath("missing-runtime");
        auto second = makeVmProfile("Other VM");
        QVERIFY(VmProfileStore(path).save({first, second}));
        MainWindow window;
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto *list = window.findChild<QListWidget *>("vmLibrary");
        auto *tabs = window.findChild<QTabWidget *>("vmTabs");
        auto *page = window.findChild<QWidget *>("vmDiagnosticsPage");
        auto *check = window.findChild<QPushButton *>("runtimeCheckButton");
        auto *verify = window.findChild<QPushButton *>("verifyVulkanButton");
        auto *save = window.findChild<QPushButton *>("exportDiagnosticsButton");
        QVERIFY2(list && tabs && page && check && verify && save, "VM diagnostics controls are missing");
        tabs->setCurrentWidget(page);
        list->setCurrentRow(0);
        QVERIFY(check->isEnabled());
        QVERIFY(!verify->isEnabled());
        QVERIFY(!save->isEnabled());
        check->click();
        QTRY_VERIFY_WITH_TIMEOUT(save->isEnabled(), 15000);
        const auto report = exportDiagnostics(save, directory.filePath("report.json"));
        QCOMPARE(report.value("vmId").toString(), first.id);
        const auto environment = report.value("environment").toObject();
        QVERIFY(environment.contains("ok") && !environment.value("ok").toBool());
        QVERIFY(!environment.value("checks").toArray().isEmpty());
        QVERIFY(report.value("vulkan").toObject().isEmpty());
        list->setCurrentRow(1);
        QVERIFY(!save->isEnabled());
        list->setCurrentRow(0);
        QVERIFY(save->isEnabled());
    }

    void ubuntuVulkanThroughWorkbench()
    {
        const QString source = qEnvironmentVariable("EASY_VULKAN_QEMU_TEST_UBUNTU_PROFILE");
        if (source.isEmpty()) {
            QSKIP("Set EASY_VULKAN_QEMU_TEST_UBUNTU_PROFILE to exercise the local Ubuntu guest.");
        }
        const QString evidence = qEnvironmentVariable("EASY_VULKAN_QEMU_TEST_EVIDENCE");
        QVERIFY(!evidence.isEmpty() && QDir().mkpath(evidence));
        const QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto previousStore = qgetenv("EASY_VULKAN_QEMU_PROFILE_STORE");
        const auto restore = qScopeGuard([previousStore] { qputenv("EASY_VULKAN_QEMU_PROFILE_STORE", previousStore); });
        const auto profiles = VmProfileStore(source).load();
        QVERIFY(!profiles.isEmpty());
        auto ubuntu = profiles.first();
        QVERIFY(ubuntu.vulkanEnabled && ubuntu.hostSshPort > 0);
        ubuntu.baseImage = ubuntu.diskImage;
        ubuntu.diskImage = directory.filePath(QStringLiteral("workbench-test.qcow2"));
        auto disposableProfiles = profiles;
        disposableProfiles[0] = ubuntu;
        const QString path = directory.filePath(QStringLiteral("library.json"));
        QVERIFY(VmProfileStore(path).save(disposableProfiles));
        qputenv("EASY_VULKAN_QEMU_PROFILE_STORE", QFile::encodeName(path));

        MainWindow window;
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.resize(1280, 820);
        window.show();
        auto *library = window.findChild<QListWidget *>(QStringLiteral("vmLibrary"));
        auto *start = window.findChild<QToolButton *>(QStringLiteral("startVmButton"));
        auto *pause = window.findChild<QToolButton *>(QStringLiteral("pauseVmButton"));
        auto *resume = window.findChild<QToolButton *>(QStringLiteral("resumeVmButton"));
        auto *shutdown = window.findChild<QToolButton *>(QStringLiteral("shutdownVmButton"));
        auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("vmTabs"));
        auto *console = window.findChild<VmConsole *>(QStringLiteral("vmConsole"));
        auto *vulkan = window.findChild<QLabel *>(QStringLiteral("vmVulkanStatus"));
        auto *log = window.findChild<QPlainTextEdit *>(QStringLiteral("sessionLog"));
        QVERIFY(library && start && pause && resume && shutdown && tabs && console && vulkan && log);
        auto *diagnostics = window.findChild<QWidget *>("vmDiagnosticsPage");
        auto *check = window.findChild<QPushButton *>("runtimeCheckButton");
        auto *verify = window.findChild<QPushButton *>("verifyVulkanButton");
        auto *save = window.findChild<QPushButton *>("exportDiagnosticsButton");
        auto *outcome = window.findChild<QLabel *>("vulkanCheckStatus");
        QVERIFY(diagnostics && check && verify && save && outcome);
        library->setCurrentRow(0);
        QCOMPARE(library->currentItem()->text(), ubuntu.name);
        tabs->setCurrentWidget(diagnostics);
        check->click();
        QTRY_VERIFY_WITH_TIMEOUT(save->isEnabled(), 30000);
        QVERIFY(start->isEnabled());
        start->click();
        tabs->setCurrentIndex(1);
        QTRY_VERIFY_WITH_TIMEOUT(console->isConnected(), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(vulkan->text().contains(QStringLiteral("已检测到")), 15000);

        QDir result(evidence);
        tabs->setCurrentWidget(diagnostics);
        // Initialization can be exported before the first guest workload.
        const auto initialization = exportDiagnostics(save, result.filePath("workbench-initialization.json"));
        const auto backend = initialization.value("backend").toObject();
        QVERIFY(backend.value("initialized").toBool());
        QVERIFY(backend.value("qemuPid").toInteger() > 0);
        QVERIFY(QDateTime::fromString(backend.value("observedAt").toString(), Qt::ISODateWithMs).isValid());
        QVERIFY(initialization.value("vulkan").toObject().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(verify->isEnabled(), 10000);
        verify->click();
        QTRY_VERIFY_WITH_TIMEOUT(save->isEnabled(), 90000);
        const auto report = exportDiagnostics(save, result.filePath("workbench-diagnostics.json"));
        QCOMPARE(report.value("vmId").toString(), ubuntu.id);
        const auto environment = report.value("environment").toObject();
        QVERIFY2(environment.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(environment).toJson())));
        const auto run = report.value("vulkan").toObject();
        QVERIFY2(run.value("status") == "verified", qPrintable(QString::fromUtf8(QJsonDocument(run).toJson())));
        const auto guest = run.value("guest").toObject();
        QVERIFY(guest.value("verified").toBool());
        QVERIFY(guest.value("device").toString().contains("GFXStream", Qt::CaseInsensitive));
        QCOMPARE(guest.value("words").toInt(), 262144);
        const auto host = run.value("host").toObject();
        QVERIFY(host.value("computeActivity").toBool());
        QVERIFY(host.value("samples").toArray().size() >= 2);
        const auto pid = run.value("qemuPid").toInteger();
        QVERIFY(pid > 0);
        for (const auto &row : host.value("samples").toArray()) {
            QCOMPARE(row.toObject().value("pid").toInteger(), pid);
        }
        QVERIFY(window.grab().save(result.filePath("workbench-ubuntu-diagnostics.png")));

        tabs->setCurrentIndex(1);
        QTest::qWait(800);
        QVERIFY(window.grab().save(result.filePath(QStringLiteral("workbench-ubuntu-console.png"))));
        tabs->setCurrentIndex(0);
        QTest::qWait(120);
        QVERIFY(window.grab().save(result.filePath(QStringLiteral("workbench-ubuntu-overview.png"))));
        tabs->setCurrentWidget(diagnostics);
        verify->click();
        QVERIFY(!save->isEnabled());
        QVERIFY(pause->isEnabled());
        pause->click();
        QTRY_VERIFY(resume->isEnabled());
        QTRY_VERIFY(save->isEnabled());
        const auto interrupted = exportDiagnostics(save, result.filePath("workbench-interrupted.json"));
        QCOMPARE(interrupted.value("vulkan").toObject().value("status").toString(), QStringLiteral("cancelled"));
        resume->click();
        QTRY_VERIFY(pause->isEnabled());
        pause->click();
        QTRY_VERIFY(resume->isEnabled());
        QVERIFY(shutdown->isEnabled());
        shutdown->click();
        QTRY_VERIFY_WITH_TIMEOUT(start->isEnabled(), 25000);
        QVERIFY(!console->isConnected());
        QVERIFY(log->toPlainText().contains(QStringLiteral("QMP SHUTDOWN guest-shutdown")));
        QFile session(result.filePath(QStringLiteral("workbench-ubuntu-session.log")));
        QVERIFY(session.open(QIODevice::WriteOnly));
        session.write(log->toPlainText().toUtf8());
    }
};

QTEST_MAIN(VmWorkbenchTests)
#include "vm_workbench_tests.moc"
