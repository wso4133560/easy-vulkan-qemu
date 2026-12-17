#include "vm_profile.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QUuid>

#include <utility>
#ifdef Q_OS_LINUX
#include <sys/stat.h>
#endif

namespace launcher {
namespace {

constexpr int schemaVersion = 1;
constexpr qint64 maxLibrarySize = 8 * 1024 * 1024;

QString qemuOptionPath(QString path)
{
    path = QDir::fromNativeSeparators(path);
    return path.replace(QLatin1Char(','), QStringLiteral(",,"));
}

QString comparablePath(const QString &path)
{
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    const QString absolute = canonical.isEmpty() ? info.absoluteFilePath() : canonical;
    return QDir::cleanPath(absolute).toCaseFolded();
}

struct GuestSshFiles {
    QString identity;
    QString knownHosts;
};

GuestSshFiles guestSshFiles(const VmProfile &profile)
{
    const auto absolutePath = [](const QString &path) {
        return path.isEmpty() ? QString{} : QFileInfo(path).absoluteFilePath();
    };
    GuestSshFiles files{absolutePath(profile.sshIdentityFile), absolutePath(profile.sshKnownHostsFile)};
    if (!files.identity.isEmpty() && !files.knownHosts.isEmpty()) {
        return files;
    }
    const QString configured = files.identity.isEmpty() ? files.knownHosts : files.identity;
    const QString configuredDir = configured.isEmpty()
        ? QString{} : comparablePath(QFileInfo(configured).absolutePath());
    for (const auto &image : {profile.diskImage, profile.baseImage}) {
        if (image.trimmed().isEmpty()) {
            continue;
        }
        const QDir sshDir(QFileInfo(image).absoluteDir().filePath(QStringLiteral(".ssh")));
        if (!configuredDir.isEmpty() && configuredDir != comparablePath(sshDir.path())) {
            continue;
        }
        const QString identity = sshDir.filePath(QStringLiteral("guest_ed25519"));
        const QString knownHosts = sshDir.filePath(QStringLiteral("known_hosts"));
        if (QFileInfo(identity).isFile() && QFileInfo(knownHosts).isFile()) {
            if (files.identity.isEmpty()) {
                files.identity = identity;
            }
            if (files.knownHosts.isEmpty()) {
                files.knownHosts = knownHosts;
            }
            break;
        }
    }
    return files;
}

bool validIdentity(const VmProfile &profile, const QSet<QString> &usedIds)
{
    return !QUuid(profile.id).isNull() && !profile.name.trimmed().isEmpty()
           && !usedIds.contains(QUuid(profile.id).toString(QUuid::WithoutBraces));
}

VmProfile withAbsolutePaths(VmProfile profile, const QDir &directory)
{
    const auto resolve = [&directory](QString &path) {
        // Portable libraries may contain paths belonging to a Windows host.
        static const QRegularExpression windowsAbsolute(QStringLiteral(R"(^([A-Za-z]:[/\\]|\\\\))"));
        if (!path.isEmpty() && QDir::isRelativePath(path) && !windowsAbsolute.match(path).hasMatch()) {
            path = QDir::cleanPath(directory.absoluteFilePath(path));
        }
    };
    resolve(profile.qemuDirectory);
    resolve(profile.firmwareDirectory);
    resolve(profile.uefiCode);
    resolve(profile.uefiVars);
    resolve(profile.renderNode);
    resolve(profile.baseImage);
    resolve(profile.diskImage);
    resolve(profile.isoImage);
    resolve(profile.seedImage);
    resolve(profile.sshIdentityFile);
    resolve(profile.sshKnownHostsFile);
    return profile;
}

bool uniqueFirmwareStores(const QVector<VmProfile> &profiles, QString *error)
{
    QSet<QString> inUse;
    QSet<QString> images;
    for (const auto &profile : profiles) {
        for (const auto &path : {profile.diskImage, profile.baseImage, profile.isoImage, profile.seedImage}) {
            if (!path.isEmpty()) images.insert(comparablePath(path));
        }
        if (profile.venusEnabled && !profile.uefiCode.isEmpty()) {
            images.insert(comparablePath(profile.uefiCode));
        }
    }
    for (const auto &profile : profiles) {
        if (!profile.venusEnabled || profile.uefiVars.isEmpty()) continue;
        const auto vars = comparablePath(profile.uefiVars);
        if (images.contains(vars) || inUse.contains(vars)) {
            if (error) *error = QStringLiteral("虚拟机 %1 的可写 UEFI VARS 与配置库中其他介质共用文件。").arg(profile.name);
            return false;
        }
        inUse.insert(vars);
    }
    return true;
}

QJsonObject toJson(const VmProfile &profile)
{
    return {
        {QStringLiteral("id"), profile.id},
        {QStringLiteral("name"), profile.name},
        {QStringLiteral("qemuDirectory"), profile.qemuDirectory},
        {QStringLiteral("firmwareDirectory"), profile.firmwareDirectory},
        {QStringLiteral("baseImage"), profile.baseImage},
        {QStringLiteral("diskImage"), profile.diskImage},
        {QStringLiteral("isoImage"), profile.isoImage},
        {QStringLiteral("seedImage"), profile.seedImage},
        {QStringLiteral("cpuCount"), profile.cpuCount},
        {QStringLiteral("memoryMiB"), profile.memoryMiB},
        {QStringLiteral("diskGiB"), profile.diskGiB},
        {QStringLiteral("hostSshPort"), profile.hostSshPort},
        {QStringLiteral("sshUser"), profile.sshUser},
        {QStringLiteral("sshIdentityFile"), profile.sshIdentityFile},
        {QStringLiteral("sshKnownHostsFile"), profile.sshKnownHostsFile},
        {QStringLiteral("vulkanEnabled"), profile.vulkanEnabled},
        {QStringLiteral("venusEnabled"), profile.venusEnabled},
        {QStringLiteral("windowsVenus"), profile.windowsVenus},
        {QStringLiteral("venusInstallDisplay"), profile.venusInstallDisplay},
        {QStringLiteral("renderNode"), profile.renderNode},
        {QStringLiteral("uefiCode"), profile.uefiCode},
        {QStringLiteral("uefiVars"), profile.uefiVars},
        {QStringLiteral("networkEnabled"), profile.networkEnabled},
        {QStringLiteral("windowsSharedConsole"), profile.windowsSharedConsole},
        {QStringLiteral("windowsGpuConsole"), profile.windowsGpuConsole},
        {QStringLiteral("windowsClipboard"), profile.windowsClipboard},
        {QStringLiteral("accelerator"), profile.accelerator},
        {QStringLiteral("diskBus"), profile.diskBus},
        {QStringLiteral("extraArguments"), QJsonArray::fromStringList(profile.extraArguments)},
    };
}

VmProfile fromJson(const QJsonObject &value)
{
    VmProfile profile;
    profile.id = value.value(QStringLiteral("id")).toString();
    profile.name = value.value(QStringLiteral("name")).toString();
    profile.qemuDirectory = value.value(QStringLiteral("qemuDirectory")).toString();
    profile.firmwareDirectory = value.value(QStringLiteral("firmwareDirectory")).toString();
    profile.baseImage = value.value(QStringLiteral("baseImage")).toString();
    profile.diskImage = value.value(QStringLiteral("diskImage")).toString();
    profile.isoImage = value.value(QStringLiteral("isoImage")).toString();
    profile.seedImage = value.value(QStringLiteral("seedImage")).toString();
    profile.cpuCount = value.value(QStringLiteral("cpuCount")).toInt(profile.cpuCount);
    profile.memoryMiB = value.value(QStringLiteral("memoryMiB")).toInt(profile.memoryMiB);
    profile.diskGiB = value.value(QStringLiteral("diskGiB")).toInt(profile.diskGiB);
    profile.hostSshPort = value.value(QStringLiteral("hostSshPort")).toInt(profile.hostSshPort);
    profile.sshUser = value.value(QStringLiteral("sshUser")).toString(profile.sshUser);
    profile.sshIdentityFile = value.value(QStringLiteral("sshIdentityFile")).toString();
    profile.sshKnownHostsFile = value.value(QStringLiteral("sshKnownHostsFile")).toString();
    profile.vulkanEnabled = value.value(QStringLiteral("vulkanEnabled")).toBool(profile.vulkanEnabled);
    profile.venusEnabled = value.value(QStringLiteral("venusEnabled")).toBool(false);
    profile.windowsVenus = value.value(QStringLiteral("windowsVenus")).toBool(false);
    profile.venusInstallDisplay = value.value(QStringLiteral("venusInstallDisplay")).toBool(false);
    profile.renderNode = value.value(QStringLiteral("renderNode")).toString(profile.renderNode);
    profile.uefiCode = value.value(QStringLiteral("uefiCode")).toString();
    profile.uefiVars = value.value(QStringLiteral("uefiVars")).toString();
    profile.networkEnabled = value.value(QStringLiteral("networkEnabled")).toBool(profile.networkEnabled);
    profile.windowsSharedConsole = value.value(QStringLiteral("windowsSharedConsole")).toBool(false);
    profile.windowsGpuConsole = value.value(QStringLiteral("windowsGpuConsole")).toBool(false);
    profile.windowsClipboard = value.value(QStringLiteral("windowsClipboard")).toBool(false);
    profile.accelerator = value.value(QStringLiteral("accelerator")).toString(profile.accelerator);
    profile.diskBus = value.value(QStringLiteral("diskBus")).toString(profile.diskBus);
    for (const auto item : value.value(QStringLiteral("extraArguments")).toArray()) {
        if (item.isString()) {
            profile.extraArguments.append(item.toString());
        }
    }
    return profile;
}

} // namespace

VmProfile makeVmProfile(const QString &name)
{
    VmProfile profile;
    profile.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    profile.name = name;
#ifdef Q_OS_LINUX
    profile.accelerator = QStringLiteral("kvm");
#endif
    profile.qemuDirectory = qEnvironmentVariable("EASY_VULKAN_QEMU_RUNTIME_DIR");
    if (profile.qemuDirectory.isEmpty()) {
#ifdef Q_OS_LINUX
        const QString executable = QStandardPaths::findExecutable(QStringLiteral("qemu-system-x86_64"));
        if (!executable.isEmpty()) {
            profile.qemuDirectory = QFileInfo(executable).absolutePath();
        }
#else
        const QString localRuntime = QStringLiteral("D:/code/qemu/build-windows-rutabaga");
        if (QFileInfo(QDir(localRuntime).filePath(QStringLiteral("qemu-system-x86_64.exe"))).isFile()) {
            profile.qemuDirectory = localRuntime;
        } else {
            const QString executable = QStandardPaths::findExecutable(QStringLiteral("qemu-system-x86_64.exe"));
            if (!executable.isEmpty()) {
                profile.qemuDirectory = QFileInfo(executable).absolutePath();
            }
        }
#endif
    }
    if (!profile.qemuDirectory.isEmpty()) {
        const QString firmware = QDir::cleanPath(QDir(profile.qemuDirectory).absoluteFilePath(QStringLiteral("../pc-bios")));
        if (QFileInfo(firmware).isDir()) {
            profile.firmwareDirectory = firmware;
        }
    }
    return profile;
}

static QString vmTool(const VmProfile &profile, const QString &name)
{
    const QDir directory(profile.qemuDirectory);
#ifdef Q_OS_LINUX
    if (profile.venusEnabled || profile.accelerator == QStringLiteral("kvm")
        || QFileInfo::exists(directory.filePath(name))) {
        return directory.absoluteFilePath(name);
    }
#endif
    return directory.absoluteFilePath(name + QStringLiteral(".exe"));
}

QString vmQemuBinary(const VmProfile &profile)
{
    if (profile.windowsVenus) return vmTool(profile, QStringLiteral("evq-wddm-lab"));
    return vmTool(profile, QStringLiteral("qemu-system-x86_64"));
}

QString vmImageTool(const VmProfile &profile)
{
    return vmTool(profile, QStringLiteral("qemu-img"));
}

QString vmGuestIdentityFile(const VmProfile &profile)
{
    return guestSshFiles(profile).identity;
}

QString vmGuestKnownHostsFile(const VmProfile &profile)
{
    return guestSshFiles(profile).knownHosts;
}

QString vmSshExecutable()
{
#ifdef Q_OS_WIN
    return QStandardPaths::findExecutable(QStringLiteral("ssh.exe"));
#else
    return QStandardPaths::findExecutable(QStringLiteral("ssh"));
#endif
}

QStringList vulkanGuestConfigurationIssues(const VmProfile &profile)
{
    QStringList issues;
    if (profile.venusEnabled || profile.windowsVenus) {
        return {QStringLiteral("请在 Windows 客体运行 vgpu3d 图形验证。")};
    }
    if (!profile.vulkanEnabled) {
        issues.append(QStringLiteral("请在“常规与硬件”中选择 Vulkan（gfxstream）图形设备。"));
    }
    if (!profile.networkEnabled) {
        issues.append(QStringLiteral("请启用虚拟机的用户模式网络。"));
    }
    if (profile.hostSshPort < 1 || profile.hostSshPort > 65535) {
        issues.append(QStringLiteral("请在“SSH 与验证”中设置 1 到 65535 之间的本机 SSH 转发端口。"));
    }
    static const QRegularExpression login(QRegularExpression::anchoredPattern(
        QStringLiteral("[A-Za-z0-9_][A-Za-z0-9_.-]*\\$?")));
    if (!login.match(profile.sshUser).hasMatch()) {
        issues.append(QStringLiteral("SSH 用户名无效。请输入来宾的本地账户名，例如 ubuntu。"));
    }
    const auto checkFile = [&issues](const QString &path, const QString &label) {
        if (path.isEmpty()) {
            issues.append(QStringLiteral("请在“SSH 与验证”中选择%1。").arg(label));
            return;
        }
        QFile file(path);
        // Opening also checks Windows ACLs and sharing locks without reading key material.
        if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly)) {
            issues.append(QStringLiteral("%1缺失或不可读。请检查所选文件和读取权限。").arg(label));
        }
    };
    const auto files = guestSshFiles(profile);
    checkFile(files.identity, QStringLiteral("SSH 私钥文件"));
    checkFile(files.knownHosts, QStringLiteral("已核对的 known_hosts 文件"));
    if (vmSshExecutable().isEmpty()) {
        issues.append(QStringLiteral("请安装 OpenSSH 客户端，并将 ssh 加入 PATH。"));
    }
    return issues;
}

QStringList validateVmProfile(const VmProfile &profile)
{
    QStringList errors;
    if (profile.name.trimmed().isEmpty()) {
        errors.append(QStringLiteral("请输入虚拟机名称。"));
    }
    if (profile.qemuDirectory.isEmpty() || !QFileInfo(vmQemuBinary(profile)).isFile()
        || !QFileInfo(vmImageTool(profile)).isFile()) {
        errors.append(profile.windowsVenus
            ? QStringLiteral("请选择包含 evq-wddm-lab.exe 和 qemu-img.exe 的实验运行时目录。")
            : QStringLiteral("请选择包含本平台 qemu-system-x86_64 和 qemu-img 的 QEMU 目录。"));
    }
    if (profile.windowsVenus) {
#ifndef Q_OS_WIN
        errors.append(QStringLiteral("Windows Venus 实验模式需要 Windows 宿主。"));
#endif
        if (profile.venusEnabled || profile.vulkanEnabled || profile.venusInstallDisplay
            || profile.accelerator != QStringLiteral("whpx"))
            errors.append(QStringLiteral("Windows Venus 需要 WHPX 和单个 VirtIO GPU。"));
        if (profile.windowsGpuConsole &&
            !QFileInfo(QDir(profile.qemuDirectory).filePath(QStringLiteral("evq-media.dll"))).isFile())
            errors.append(QStringLiteral("Windows Venus 共享纹理需要 evq-media.dll，可关闭共享纹理以使用 RFB。"));
    }
    if (!profile.firmwareDirectory.isEmpty() && !QFileInfo(profile.firmwareDirectory).isDir()) {
        errors.append(QStringLiteral("固件目录不存在。"));
    }
    if (profile.cpuCount < 1 || profile.cpuCount > 128) {
        errors.append(QStringLiteral("处理器数量应在 1 到 128 之间。"));
    }
    if (profile.memoryMiB < 128 || profile.memoryMiB > 1024 * 1024) {
        errors.append(QStringLiteral("内存应在 128 MiB 到 1 TiB 之间。"));
    }
    if (profile.diskGiB < 1 || profile.diskGiB > 16384) {
        errors.append(QStringLiteral("磁盘容量应在 1 GiB 到 16 TiB 之间。"));
    }
    if (profile.hostSshPort < 0 || profile.hostSshPort > 65535
        || (profile.hostSshPort != 0 && !profile.networkEnabled)) {
        errors.append(QStringLiteral("SSH 转发需要启用网络并指定有效的本机端口。"));
    }
    bool validAccelerator = profile.accelerator == QStringLiteral("whpx") || profile.accelerator == QStringLiteral("tcg");
#ifdef Q_OS_LINUX
    validAccelerator = validAccelerator || profile.accelerator == QStringLiteral("kvm");
#endif
    if (!validAccelerator) {
        errors.append(QStringLiteral("请选择宿主支持的 QEMU 加速器。"));
    }
    if (profile.diskBus != QStringLiteral("virtio") && profile.diskBus != QStringLiteral("ide")) {
        errors.append(QStringLiteral("请选择 VirtIO 或 IDE 磁盘接口。"));
    }
    const QFileInfo disk(profile.diskImage);
    if (profile.diskImage.trimmed().isEmpty()) {
        errors.append(QStringLiteral("请输入可写 qcow2 磁盘路径。"));
    } else if (disk.exists() && !disk.isFile()) {
        errors.append(QStringLiteral("可写磁盘路径应指向文件。"));
    } else if (!disk.exists() && profile.baseImage.isEmpty() && profile.isoImage.isEmpty()) {
        errors.append(QStringLiteral("新磁盘需要一个安装 ISO 或 qcow2 基础镜像。"));
    }
    const auto checkInput = [&errors, &profile](const QString &path, const QString &label) {
        if (path.isEmpty()) {
            return;
        }
        if (!QFileInfo(path).isFile()) {
            errors.append(QStringLiteral("%1文件不存在。").arg(label));
        }
        if (!profile.diskImage.isEmpty() && comparablePath(path) == comparablePath(profile.diskImage)) {
            errors.append(QStringLiteral("可写磁盘和%1必须使用不同的文件。").arg(label));
        }
    };
    checkInput(profile.baseImage, QStringLiteral("基础镜像"));
    checkInput(profile.isoImage, QStringLiteral("安装 ISO"));
    checkInput(profile.seedImage, QStringLiteral("初始化镜像"));
    if (profile.venusEnabled) {
#ifndef Q_OS_LINUX
        errors.append(QStringLiteral("vgpu3d/Venus 后端需要 Linux KVM 宿主。"));
#endif
        if (profile.vulkanEnabled || profile.accelerator != QStringLiteral("kvm")) {
            errors.append(QStringLiteral("vgpu3d 需要选择 KVM 以及单一 Venus 图形设备。"));
        }
#ifdef Q_OS_LINUX
        const QFileInfo node(profile.renderNode);
        struct stat deviceInfo{};
        if (!profile.venusInstallDisplay && (::stat(QFile::encodeName(profile.renderNode).constData(), &deviceInfo) != 0
            || !S_ISCHR(deviceInfo.st_mode) || !node.isReadable() || !node.isWritable()
            || !QFileInfo(node.canonicalFilePath()).fileName().startsWith(QStringLiteral("renderD")))) {
            errors.append(QStringLiteral("请选择当前用户可读写的 DRM render node。"));
        }
#endif
        if (!QFileInfo(profile.uefiCode).isFile() || !QFileInfo(profile.uefiCode).isReadable()) {
            errors.append(QStringLiteral("请选择可读的 OVMF CODE 固件文件。"));
        }
        if (!QFileInfo(profile.uefiVars).isFile() || !QFileInfo(profile.uefiVars).isWritable()) {
            errors.append(QStringLiteral("请选择本虚拟机独占的可写 OVMF VARS 副本。"));
        }
        if (!profile.uefiVars.isEmpty()) {
            for (const auto &other : {profile.uefiCode, profile.diskImage, profile.baseImage,
                                       profile.seedImage, profile.isoImage}) {
                if (!other.isEmpty() && comparablePath(profile.uefiVars) == comparablePath(other)) {
                    errors.append(QStringLiteral("可写 VARS 必须与固件、磁盘和安装介质使用不同文件。"));
                    break;
                }
            }
        }
    }

    if (profile.windowsClipboard) {
#ifdef Q_OS_WIN
        if (!profile.networkEnabled)
            errors.append(QStringLiteral("双向剪贴板需要启用用户模式网络（NAT）。"));
        if (!QFileInfo(QDir(profile.qemuDirectory).filePath(QStringLiteral("EVQTOOLS.iso"))).isFile())
            errors.append(QStringLiteral("QEMU 目录中缺少剪贴板工具盘 EVQTOOLS.iso。"));
#else
        errors.append(QStringLiteral("此剪贴板工具盘仅适用于 Windows 宿主。"));
#endif
    }
    static const QSet<QString> managedOptions{
        QStringLiteral("-name"), QStringLiteral("-L"), QStringLiteral("-machine"),
        QStringLiteral("-M"), QStringLiteral("-accel"), QStringLiteral("-m"),
        QStringLiteral("-smp"), QStringLiteral("-display"), QStringLiteral("-vga"), QStringLiteral("-nographic"),
        QStringLiteral("-qmp"), QStringLiteral("-qmp-pretty"), QStringLiteral("-monitor"),
        QStringLiteral("-mon"), QStringLiteral("-vnc"), QStringLiteral("-spice"),
        QStringLiteral("-drive"), QStringLiteral("-hda"), QStringLiteral("-hdb"),
        QStringLiteral("-hdc"), QStringLiteral("-hdd"), QStringLiteral("-cdrom"),
        QStringLiteral("-blockdev"), QStringLiteral("-device"), QStringLiteral("-boot"),
        QStringLiteral("-net"), QStringLiteral("-netdev"), QStringLiteral("-nic"),
        QStringLiteral("-readconfig"), QStringLiteral("-preconfig"), QStringLiteral("-daemonize"),
    };
    for (const auto &argument : profile.extraArguments) {
        QString option = argument.trimmed().section(QLatin1Char('='), 0, 0);
        if (option.startsWith(QStringLiteral("--"))) {
            option.remove(0, 1);
        }
        if (managedOptions.contains(option) || (profile.windowsVenus &&
            (option == QStringLiteral("-cpu") || option == QStringLiteral("-rtc"))) || (profile.venusEnabled &&
            (option == QStringLiteral("-object") || option == QStringLiteral("-cpu")
             || option == QStringLiteral("-bios") || option == QStringLiteral("-pflash")))) {
            errors.append(QStringLiteral("参数 %1 由管理器设置。").arg(option));
        }
    }
    return errors;
}

QStringList buildVmArguments(const VmProfile &profile, quint16 qmpPort, quint16 clipboardPort)
{
    const bool venusGraphics = profile.venusEnabled && !profile.venusInstallDisplay;
    QStringList args{
        QStringLiteral("-name"), qemuOptionPath(profile.name),
        QStringLiteral("-machine"), profile.venusEnabled ? QStringLiteral("q35,memory-backend=vmram") : QStringLiteral("q35"),
        QStringLiteral("-accel"), profile.accelerator,
        QStringLiteral("-m"), QString::number(profile.memoryMiB),
        QStringLiteral("-smp"), QString::number(profile.cpuCount),
        QStringLiteral("-display"), venusGraphics
            ? QStringLiteral("egl-headless,rendernode=%1").arg(qemuOptionPath(profile.renderNode)) : QStringLiteral("none"),
        QStringLiteral("-vga"), (venusGraphics || profile.windowsVenus)
                                    ? QStringLiteral("none") : QStringLiteral("std"),
        QStringLiteral("-vnc"), QStringLiteral("127.0.0.1:30,to=99"),
        QStringLiteral("-qmp"), QStringLiteral("tcp:127.0.0.1:%1,server=on,wait=off").arg(qmpPort),
        QStringLiteral("-device"), QStringLiteral("qemu-xhci"),
        QStringLiteral("-device"), QStringLiteral("usb-tablet"),
        QStringLiteral("-drive"), QStringLiteral("file=%1,if=%2,format=qcow2")
                                      .arg(qemuOptionPath(profile.diskImage), profile.diskBus),
    };
    if (!profile.firmwareDirectory.isEmpty()) {
        args << QStringLiteral("-L") << QDir::fromNativeSeparators(profile.firmwareDirectory);
    }
    if (!profile.isoImage.isEmpty()) {
        args << QStringLiteral("-drive")
             << QStringLiteral("file=%1,media=cdrom,readonly=on").arg(qemuOptionPath(profile.isoImage))
             << QStringLiteral("-boot") << QStringLiteral("order=c,once=d");
    }
    if (!profile.seedImage.isEmpty()) {
        args << QStringLiteral("-drive")
             << QStringLiteral("file=%1,media=cdrom,readonly=on").arg(qemuOptionPath(profile.seedImage));
    }
    const bool windowsStyleDisk = profile.diskBus == QStringLiteral("ide");
    QString network = windowsStyleDisk ? QStringLiteral("user,model=e1000")
                                       : QStringLiteral("user,model=virtio-net-pci");
    if (profile.hostSshPort > 0) {
        network += QStringLiteral(",hostfwd=tcp:127.0.0.1:%1-:22").arg(profile.hostSshPort);
    }
    if (profile.windowsClipboard && profile.networkEnabled) {
        const auto tools = QDir(profile.qemuDirectory).filePath(QStringLiteral("EVQTOOLS.iso"));
        args << QStringLiteral("-drive")
             << QStringLiteral("file=%1,media=cdrom,readonly=on").arg(qemuOptionPath(tools));
        network += QStringLiteral(",guestfwd=tcp:10.0.2.100:48621-tcp:127.0.0.1:%1")
                       .arg(clipboardPort);
    }
    args << QStringLiteral("-nic") << (profile.networkEnabled ? network : QStringLiteral("none"));
    if (profile.venusEnabled) {
        args << QStringLiteral("-object")
             << QStringLiteral("memory-backend-memfd,id=vmram,size=%1M,share=on").arg(profile.memoryMiB)
             << QStringLiteral("-cpu") << QStringLiteral("host")
             << QStringLiteral("-drive")
             << QStringLiteral("if=pflash,unit=0,format=raw,readonly=on,file=%1").arg(qemuOptionPath(profile.uefiCode))
             << QStringLiteral("-drive")
             << QStringLiteral("if=pflash,unit=1,format=raw,file=%1").arg(qemuOptionPath(profile.uefiVars));
        if (venusGraphics) {
            args << QStringLiteral("-device") << QStringLiteral("virtio-vga-gl,blob=true,hostmem=4G,venus=true");
        }
    } else if (profile.windowsVenus) {
        args << QStringLiteral("-cpu") << QStringLiteral("host")
             << QStringLiteral("-rtc") << QStringLiteral("base=localtime")
             << QStringLiteral("-device") << QStringLiteral("virtio-vga,hostmem=4G,xres=1024,yres=768");
    } else if (profile.vulkanEnabled) {
        args << QStringLiteral("-device")
             << QStringLiteral("virtio-gpu-rutabaga-pci,gfxstream-vulkan=on,wsi=surfaceless,hostmem=512M");
    }
    args.append(profile.extraArguments);
    return args;
}

VmProfileStore::VmProfileStore(const QString &filePath)
    : m_filePath(filePath)
{
    if (m_filePath.isEmpty()) {
        m_filePath = qEnvironmentVariable("EASY_VULKAN_QEMU_PROFILE_STORE");
    }
    if (m_filePath.isEmpty()) {
        m_filePath = QDir(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation))
                         .filePath(QStringLiteral("vm-library.json"));
    }
    m_filePath = QFileInfo(m_filePath).absoluteFilePath();
}

QString VmProfileStore::filePath() const
{
    return m_filePath;
}

QVector<VmProfile> VmProfileStore::load(QString *error) const
{
    if (error) {
        error->clear();
    }
    QFile file(m_filePath);
    if (!file.exists()) {
        return {};
    }
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = file.errorString();
        }
        return {};
    }
    const QByteArray content = file.read(maxLibrarySize + 1);
    QJsonParseError parseError;
    const QJsonObject root = QJsonDocument::fromJson(content, &parseError).object();
    if (content.size() > maxLibrarySize || parseError.error != QJsonParseError::NoError
        || root.value(QStringLiteral("schemaVersion")).toInt() != schemaVersion
        || !root.value(QStringLiteral("profiles")).isArray()) {
        if (error) {
            *error = QStringLiteral("配置库格式无法读取：%1").arg(m_filePath);
        }
        return {};
    }
    QSet<QString> usedIds;
    QVector<VmProfile> profiles;
    const auto libraryDirectory = QFileInfo(m_filePath).absoluteDir();
    for (const auto value : root.value(QStringLiteral("profiles")).toArray()) {
        VmProfile profile = withAbsolutePaths(fromJson(value.toObject()), libraryDirectory);
        if (!validIdentity(profile, usedIds)) {
            if (error) {
                *error = QStringLiteral("配置库包含缺失或重复的虚拟机标识。");
            }
            return {};
        }
        profile.id = QUuid(profile.id).toString(QUuid::WithoutBraces);
        usedIds.insert(profile.id);
        profiles.append(std::move(profile));
    }
    return uniqueFirmwareStores(profiles, error) ? profiles : QVector<VmProfile>{};
}

bool VmProfileStore::save(const QVector<VmProfile> &profiles, QString *error) const
{
    if (error) {
        error->clear();
    }
    if (!uniqueFirmwareStores(profiles, error)) return false;
    QSet<QString> usedIds;
    QJsonArray array;
    for (const auto &profile : profiles) {
        if (!validIdentity(profile, usedIds)) {
            if (error) {
                *error = QStringLiteral("虚拟机名称或标识无效。");
            }
            return false;
        }
        usedIds.insert(QUuid(profile.id).toString(QUuid::WithoutBraces));
        array.append(toJson(withAbsolutePaths(profile, QDir::current())));
    }
    if (!QDir().mkpath(QFileInfo(m_filePath).absolutePath())) {
        if (error) {
            *error = QStringLiteral("无法创建配置库目录：%1").arg(m_filePath);
        }
        return false;
    }
    QSaveFile file(m_filePath);
    const QByteArray json = QJsonDocument(QJsonObject{
        {QStringLiteral("schemaVersion"), schemaVersion},
        {QStringLiteral("profiles"), array},
    }).toJson();
    if (json.size() > maxLibrarySize) {
        if (error) {
            *error = QStringLiteral("配置库过大。");
        }
        return false;
    }
    if (!file.open(QIODevice::WriteOnly) || file.write(json) != json.size() || !file.commit()) {
        if (error) {
            *error = file.errorString();
        }
        return false;
    }
    return true;
}

bool VmProfileStore::importFile(const QString &path, QString *error) const
{
    if (error) {
        error->clear();
    }
    if (!QFileInfo(path).isFile()) {
        if (error) {
            *error = QStringLiteral("找不到配置文件：%1").arg(path);
        }
        return false;
    }
    QString loadError;
    const auto incoming = VmProfileStore(path).load(&loadError);
    if (!loadError.isEmpty()) {
        if (error) {
            *error = loadError;
        }
        return false;
    }
    auto profiles = load(&loadError);
    if (!loadError.isEmpty()) {
        if (error) {
            *error = loadError;
        }
        return false;
    }
    QSet<QString> ids;
    QSet<QString> disks;
    for (const auto &profile : std::as_const(profiles)) {
        ids.insert(profile.id);
        if (!profile.diskImage.isEmpty()) {
            disks.insert(comparablePath(profile.diskImage));
        }
    }
    const auto originalSize = profiles.size();
    for (const auto &profile : incoming) {
        const QString disk = profile.diskImage.isEmpty() ? QString{} : comparablePath(profile.diskImage);
        if (ids.contains(profile.id) || (!disk.isEmpty() && disks.contains(disk))) {
            continue;
        }
        profiles.append(profile);
        ids.insert(profile.id);
        if (!disk.isEmpty()) {
            disks.insert(disk);
        }
    }
    return profiles.size() == originalSize || save(profiles, error);
}

} // namespace launcher
