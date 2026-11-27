#include "main_window.h"
#include "vm_profile.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <QMessageBox>

int main(int argc, char *argv[])
{
    QApplication application(argc, argv);
    application.setApplicationName(QStringLiteral("Easy Vulkan QEMU"));
    application.setOrganizationName(QStringLiteral("easy-vulkan-qemu"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("QEMU Workbench"));
    parser.addHelpOption();
    const QCommandLineOption import(QStringLiteral("import-library"),
                                    QStringLiteral("导入虚拟机配置库。"),
                                    QStringLiteral("file"));
    parser.addOption(import);
    parser.process(application);

    const launcher::VmProfileStore store;
    QLockFile libraryLock(store.filePath() + QStringLiteral(".lock"));
    libraryLock.setStaleLockTime(0);
    if (!QDir().mkpath(QFileInfo(store.filePath()).absolutePath()) || !libraryLock.tryLock()) {
        const QString message = QStringLiteral("无法锁定配置库。请检查目录权限或关闭正在使用该配置库的管理器。");
        if (parser.isSet(import)) {
            qCritical("%s", qPrintable(message));
        } else {
            QMessageBox::warning(nullptr, QStringLiteral("QEMU Workbench"), message);
        }
        return 1;
    }
    if (parser.isSet(import)) {
        QString error;
        if (!store.importFile(parser.value(import), &error)) {
            qCritical("%s", qPrintable(error));
            return 1;
        }
        return 0;
    }

    launcher::MainWindow window;
    window.show();
    return application.exec();
}
