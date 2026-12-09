#include "runtime_check.h"

#include "vm_profile.h"

#include <QDateTime>
#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QProcess>
#include <QPromise>
#include <QRegularExpression>
#include <QSet>
#include <QThreadPool>

#if defined(Q_OS_WIN) && (defined(Q_PROCESSOR_X86_64) || defined(Q_PROCESSOR_ARM_64))
#include <QScopeGuard>
#include <qt_windows.h>
#include <winhvplatform.h>
#endif

#include <memory>
#include <utility>

namespace launcher {
namespace {

struct Check {
    bool ok = false;
    QString detail;
};

Check query(const QString &program, const QStringList &arguments, const QPromise<QJsonObject> &job,
            int alternateSuccessCode = 0)
{
    if (job.isCanceled()) {
        return {};
    }
    if (!QFileInfo(program).isFile()) {
        return {false, QStringLiteral("找不到 %1。").arg(QDir::toNativeSeparators(program))};
    }
    const QString command = QFileInfo(program).fileName() + QLatin1Char(' ') + arguments.join(QLatin1Char(' '));
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.setStandardInputFile(QProcess::nullDevice());
    constexpr qint64 outputLimit = 128 * 1024;
    if (job.isCanceled()) {
        return {};
    }
    QDeadlineTimer deadline(8000);
    process.start(program, arguments, QIODevice::ReadOnly);
    // Run in the worker thread. Short waits let a cancelled job reap its
    // current child without waiting for the per-command deadline.
    while (process.state() != QProcess::NotRunning && !job.isCanceled()
           && !deadline.hasExpired() && process.bytesAvailable() <= outputLimit) {
        process.waitForFinished(50);
    }
    const bool timedOut = process.state() != QProcess::NotRunning && deadline.hasExpired();
    if (process.state() != QProcess::NotRunning) {
        process.kill();
        process.waitForFinished(3000);
    }
    if (job.isCanceled()) {
        return {};
    }
    if (process.bytesAvailable() > outputLimit) {
        return {false, QStringLiteral("%1 输出过长，请检查所选 QEMU 工具。").arg(command)};
    }
    if (timedOut) {
        return {false, QStringLiteral("%1 超时（8 秒）。请检查运行时目录及其依赖。").arg(command)};
    }
    if (process.error() == QProcess::FailedToStart) {
        return {false, QStringLiteral("%1 无法启动。请检查程序及其依赖。%2").arg(command, process.errorString())};
    }
    const QString output = QString::fromLocal8Bit(process.readAll()).trimmed();
    if (process.exitStatus() != QProcess::NormalExit ||
        (process.exitCode() != 0 && process.exitCode() != alternateSuccessCode)) {
        return {false, QStringLiteral("%1 返回退出码 %2。%3").arg(command).arg(process.exitCode())
                       .arg(output.left(500))};
    }
    return {true, output};
}

Check toolVersion(const QString &program, const QString &prefix, const QPromise<QJsonObject> &job)
{
    const auto reply = query(program, {QStringLiteral("--version")}, job);
    if (!reply.ok) {
        return reply;
    }
    // QEMU_FULL_VERSION includes the package or git build identifier in
    // parentheses when available. Preserve it when comparing the two tools.
    static const QRegularExpression version(QStringLiteral(
        R"(^[0-9]+\.[0-9]+(?:\.[0-9]+)*(?:[-+~][^\s]+)?(?: \([^\r\n]+\))?$)"));
    const auto lines = reply.detail.split(QLatin1Char('\n'));
    for (const auto &line : lines) {
        if (line.startsWith(prefix)) {
            const QString value = line.mid(prefix.size()).trimmed();
            if (version.match(value).hasMatch()) {
                return {true, value};
            }
        }
    }
    return {false, QStringLiteral("%1 未返回可识别的版本信息。").arg(QFileInfo(program).fileName())};
}

Check pairedVersions(const VmProfile &profile, const QPromise<QJsonObject> &job)
{
    const auto emulator = toolVersion(vmQemuBinary(profile), QStringLiteral("QEMU emulator version "), job);
    const auto image = toolVersion(vmImageTool(profile), QStringLiteral("qemu-img version "), job);
    if (!emulator.ok || !image.ok) {
        QStringList errors;
        if (!emulator.ok) {
            errors << emulator.detail;
        }
        if (!image.ok) {
            errors << image.detail;
        }
        errors << QStringLiteral("请选择同一构建中配套的两个工具。");
        return {false, errors.join(QLatin1Char('\n'))};
    }
    if (emulator.detail == image.detail) {
        return {true, QStringLiteral("QEMU 模拟器和镜像工具均报告 %1。").arg(image.detail)};
    }
    return {false, QStringLiteral("模拟器版本为 %1，qemu-img 版本为 %2。请选择同一构建中配套的两个工具。")
                   .arg(emulator.detail, image.detail)};
}

Check accelerator(const VmProfile &profile, const QPromise<QJsonObject> &job)
{
    const auto reply = query(vmQemuBinary(profile), {QStringLiteral("-accel"), QStringLiteral("help")}, job);
    if (!reply.ok) {
        return reply;
    }
    const auto lines = reply.detail.split(QLatin1Char('\n'));
    for (const auto &line : lines) {
        if (line.trimmed() == profile.accelerator) {
            return {true, QStringLiteral("QEMU 的加速器列表包含 %1。").arg(profile.accelerator.toUpper())};
        }
    }
    return {false, QStringLiteral("QEMU 未列出 %1。请在虚拟机设置中选择可用的加速器或更换 QEMU 目录。")
                   .arg(profile.accelerator.toUpper())};
}

Check vulkanDevice(const VmProfile &profile, const QPromise<QJsonObject> &job)
{
    const auto reply = query(vmQemuBinary(profile),
                             {QStringLiteral("-device"), QStringLiteral("virtio-gpu-rutabaga-pci,help")}, job);
    const QString guidance = QStringLiteral("请选择启用了 rutabaga/gfxstream Vulkan 的 QEMU，或在设置中关闭 Vulkan。");
    if (!reply.ok) {
        return {false, reply.detail + QLatin1Char('\n') + guidance};
    }
    static const QRegularExpression property(
        QStringLiteral(R"(^gfxstream-vulkan[ \t]*=[ \t]*<bool>(?=\s|$))"));
    bool inDevice = false;
    const auto lines = reply.detail.split(QLatin1Char('\n'));
    for (const auto &line : lines) {
        const QString text = line.trimmed();
        if (text.endsWith(QStringLiteral(" options:"))) {
            inDevice = text == QStringLiteral("virtio-gpu-rutabaga-pci options:");
        } else if (inDevice && property.match(text).hasMatch()) {
            return {true, QStringLiteral("virtio-gpu-rutabaga-pci 提供 gfxstream-vulkan 开关。")};
        }
    }
    return {false, QStringLiteral("virtio-gpu-rutabaga-pci 未列出 gfxstream-vulkan。") + guidance};
}

Check venusDevice(const VmProfile &profile, const QPromise<QJsonObject> &job)
{
    const auto device = QStringLiteral("virtio-vga-gl");
    const auto response = query(vmQemuBinary(profile), {QStringLiteral("-device"),
                                device + QStringLiteral(",help")}, job);
    if (!response.ok) return response;
    bool inDevice = false;
    QSet<QString> found;
    static const QRegularExpression property(QStringLiteral(R"(^(blob|venus|hostmem)\s*=\s*<(bool|size)>(?:\s|$))"));
    for (const auto &line : response.detail.split(QLatin1Char('\n'))) {
        const auto text = line.trimmed();
        if (text.endsWith(QStringLiteral(" options:"))) {
            inDevice = text == device + QStringLiteral(" options:");
        } else if (inDevice) {
            const auto match = property.match(text);
            if (match.hasMatch()) found.insert(match.captured(1));
        }
    }
    if (found.size() != 3) return {false, QStringLiteral("%1 需要 blob、venus 和 hostmem 属性。").arg(device)};
    const auto displays = query(vmQemuBinary(profile), {QStringLiteral("-display"), QStringLiteral("help")}, job);
    if (!displays.ok) return displays;
    const auto names = displays.detail.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    if (!names.contains(QStringLiteral("egl-headless"))) return {false, QStringLiteral("QEMU 缺少 egl-headless 显示后端。")};
    return {true, QStringLiteral("QEMU 提供 %1、Venus、hostmem 和 egl-headless。").arg(device)};
}

Check installDisplay(const VmProfile &profile, const QPromise<QJsonObject> &job)
{
    const auto binary = vmQemuBinary(profile);
    const auto vga = query(binary, {QStringLiteral("-device"), QStringLiteral("VGA,help")}, job);
    if (!vga.ok || !vga.detail.contains(QStringLiteral("VGA options:"))) {
        return {false, QStringLiteral("QEMU 未提供标准 VGA 设备。\n") + vga.detail};
    }
    // QEMU 11.1 prints its VNC options and exits with status 1 for this help request.
    const auto vnc = query(binary, {QStringLiteral("-vnc"), QStringLiteral("help")}, job, 1);
    if (!vnc.ok || !vnc.detail.startsWith(QStringLiteral("vnc options:")) ||
        !vnc.detail.contains(QStringLiteral("vnc=<str>"))) {
        return {false, QStringLiteral("QEMU 未提供 VNC 显示。\n") + vnc.detail};
    }
    return {true, QStringLiteral("标准 VGA 和 VNC 可用于 Windows 安装。")};
}

Check windowsHypervisor()
{
#if defined(Q_OS_WIN) && (defined(Q_PROCESSOR_X86_64) || defined(Q_PROCESSOR_ARM_64))
    const QString guidance = QStringLiteral("请在 Windows 功能中启用“Windows 虚拟机监控程序平台”，"
                                            "确认固件已开启硬件虚拟化后重启，或在虚拟机设置中选择 TCG。");
    HMODULE library = LoadLibraryExW(L"WinHvPlatform.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) {
        return {false, QStringLiteral("无法加载系统 WinHvPlatform.dll（错误 %1）。").arg(GetLastError()) + guidance};
    }
    const auto release = qScopeGuard([library] { FreeLibrary(library); });
    const auto getCapability = reinterpret_cast<decltype(&WHvGetCapability)>(
        GetProcAddress(library, "WHvGetCapability"));
    if (!getCapability) {
        return {false, QStringLiteral("WinHvPlatform.dll 未提供 WHvGetCapability。") + guidance};
    }
    WHV_CAPABILITY capability{};
    UINT32 written = 0;
    const HRESULT status = getCapability(WHvCapabilityCodeHypervisorPresent, &capability, sizeof(capability), &written);
    if (FAILED(status) || written < sizeof(capability.HypervisorPresent)) {
        return {false, QStringLiteral("WHvGetCapability 调用失败（HRESULT 0x%1，返回 %2 字节）。")
                       .arg(static_cast<quint32>(status), 8, 16, QLatin1Char('0')).arg(written) + guidance};
    }
    if (!capability.HypervisorPresent) {
        return {false, QStringLiteral("WHvGetCapability 报告 Windows 虚拟机监控程序未运行。") + guidance};
    }
    return {true, QStringLiteral("WHvGetCapability 已确认 Windows 虚拟机监控程序正在运行。")};
#else
    return {false, QStringLiteral("此平台无法查询 Windows 虚拟机监控程序。请在虚拟机设置中选择 TCG。")};
#endif
}

QJsonObject checkRuntime(const VmProfile &profile, const QPromise<QJsonObject> &job)
{
    QJsonArray checks;
    int failures = 0;
    const auto add = [&](const QString &name, const Check &check) {
        checks.append(QJsonObject{{QStringLiteral("name"), name}, {QStringLiteral("ok"), check.ok},
                                  {QStringLiteral("detail"), check.detail}});
        if (!check.ok) {
            ++failures;
        }
    };
    if (job.isCanceled()) {
        return {};
    }
    const auto errors = validateVmProfile(profile);
    add(QStringLiteral("启动配置与介质"),
        {errors.isEmpty(), errors.isEmpty() ? QStringLiteral("启动配置及介质路径通过校验。")
                                            : errors.join(QLatin1Char('\n'))});
    if (!profile.qemuDirectory.trimmed().isEmpty() && !job.isCanceled()) {
        add(QStringLiteral("QEMU 工具版本"), pairedVersions(profile, job));
        if (!job.isCanceled() && QFileInfo(vmQemuBinary(profile)).isFile()) {
            add(QStringLiteral("QEMU 加速器"), accelerator(profile, job));
            if (profile.venusEnabled && profile.venusInstallDisplay && !job.isCanceled()) {
                add(QStringLiteral("安装显示器"), installDisplay(profile, job));
            } else if (profile.venusEnabled && !job.isCanceled()) {
                add(QStringLiteral("Venus 显示设备"), venusDevice(profile, job));
            } else if (profile.vulkanEnabled && !job.isCanceled()) {
                add(QStringLiteral("Vulkan 设备选项"), vulkanDevice(profile, job));
            }
        }
    }
    if (profile.accelerator == QStringLiteral("whpx") && !job.isCanceled()) {
        add(QStringLiteral("Windows 虚拟机监控程序"), windowsHypervisor());
    }
    const QString summary = failures == 0
        ? QStringLiteral("运行环境检查通过，共 %1 项。").arg(checks.size())
        : QStringLiteral("运行环境检查发现 %1 项问题。").arg(failures);
    return {{QStringLiteral("ok"), failures == 0}, {QStringLiteral("summary"), summary},
            {QStringLiteral("checks"), checks},
            {QStringLiteral("checkedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
}

} // namespace

RuntimeCheck::RuntimeCheck(QObject *parent)
    : QObject(parent)
{
}

RuntimeCheck::~RuntimeCheck()
{
    cancel();
}

void RuntimeCheck::start(const VmProfile &profile)
{
    cancel();
    auto job = std::make_shared<QPromise<QJsonObject>>();
    job->start();
    auto *watcher = new QFutureWatcher<QJsonObject>(this);
    m_watcher = watcher;
    connect(watcher, &QFutureWatcher<QJsonObject>::finished, this, [this, watcher] {
        if (m_watcher != watcher) {
            return;
        }
        const auto result = watcher->result();
        m_watcher = nullptr;
        watcher->deleteLater();
        emit finished(result);
    });
    watcher->setFuture(job->future());
    QThreadPool::globalInstance()->start([profile, job] {
        const auto result = checkRuntime(profile, *job);
        if (!job->isCanceled()) {
            job->addResult(result);
        }
        job->finish();
    });
}

void RuntimeCheck::cancel()
{
    if (auto *watcher = std::exchange(m_watcher, nullptr)) {
        watcher->disconnect(this);
        watcher->cancel();
        watcher->deleteLater();
    }
}

bool RuntimeCheck::running() const
{
    return m_watcher != nullptr;
}

} // namespace launcher
