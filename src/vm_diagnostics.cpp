#include "vm_diagnostics.h"

#include "runtime_check.h"
#include "vm_profile.h"
#include "vulkan_guest_probe.h"

#include <QSet>

#include <cmath>

namespace launcher {

VmDiagnostics::VmDiagnostics(QObject *parent) : QObject(parent)
{
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setInterval(1000);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        QString error;
        const auto rows = m_sampler.sample(&error);
        for (const auto &row : rows) {
            m_rows.append(row);
        }
        if (!error.isEmpty()) {
            m_sampleError = error;
        }
    });
}

VmDiagnostics::~VmDiagnostics()
{
    m_timer.stop();
    if (m_guest) {
        m_guest->disconnect(this);
        m_guest->cancel();
    }
    if (m_runtime) {
        m_runtime->disconnect(this);
        m_runtime->cancel();
    }
}

QJsonObject VmDiagnostics::report(const VmProfile &profile) const
{
    return {{"schemaVersion", 1}, {"vmId", profile.id}, {"name", profile.name},
            {"exportedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
            {"environment", m_environment}, {"backend", m_backend}, {"vulkan", m_vulkan}};
}

void VmDiagnostics::checkRuntime(const VmProfile &profile)
{
    if (m_runtime) {
        return;
    }
    m_environment = {};
    auto *check = new RuntimeCheck(this);
    m_runtime = check;
    connect(check, &RuntimeCheck::finished, this, [this, check](const QJsonObject &result) {
        m_runtime = nullptr;
        check->deleteLater();
        m_environment = result;
        emit message(QStringLiteral("运行环境检查 · %1\n").arg(result.value("summary").toString()));
        emit changed();
    });
    check->start(profile);
    emit changed();
}

void VmDiagnostics::recordBackendInitialization(qint64 pid)
{
    if (pid > 0) {
        m_backend = {{"initialized", true}, {"qemuPid", pid}, {"source", "QEMU gfxstream log"},
                     {"observedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}};
    }
}

void VmDiagnostics::verifyVulkan(const VmProfile &profile, qint64 pid)
{
    if (m_guest || pid <= 0) {
        return;
    }
    const auto now = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    m_vulkan = {{"status", "running"}, {"summary", QStringLiteral("正在连接客户机 SSH")},
                {"qemuPid", pid}, {"startedAt", now}};
    m_windowStart = {};
    m_rows = {};
    m_sampleError.clear();
    const auto issues = vulkanGuestConfigurationIssues(profile);
    if (!issues.isEmpty()) {
        finishVulkan({{"verified", false}, {"error", issues.join(QLatin1Char('\n'))}}, false);
        return;
    }
    m_guest = new VulkanGuestProbe(this);
    connect(m_guest, &VulkanGuestProbe::dispatchStarted, this, &VmDiagnostics::beginSampling);
    connect(m_guest, &VulkanGuestProbe::finished, this, [this](const QJsonObject &guest) {
        auto *completed = m_guest;
        m_guest = nullptr;
        completed->deleteLater();
        finishVulkan(guest, false);
    });
    m_guest->start(vmSshExecutable(), profile.sshUser, profile.hostSshPort,
                   vmGuestIdentityFile(profile), vmGuestKnownHostsFile(profile));
    emit changed();
}

void VmDiagnostics::beginSampling()
{
    m_windowStart = QDateTime::currentDateTimeUtc();
    if (m_sampler.open(m_vulkan.value("qemuPid").toInteger(), &m_sampleError)) {
        m_vulkan["summary"] = QStringLiteral("客户机正在计算，正在采集宿主 GPU 引擎");
        m_timer.start();
    } else {
        m_vulkan["summary"] = QStringLiteral("正在等待客户机回读，宿主 GPU 计数器不可用");
    }
    emit changed();
}

void VmDiagnostics::finishVulkan(QJsonObject guest, bool cancelled)
{
    m_timer.stop();
    m_sampler.close();
    const auto finished = QDateTime::currentDateTimeUtc();
    auto windowEnd = finished;
    const auto elapsed = guest.value("elapsedSeconds").toDouble();
    if (m_windowStart.isValid() && std::isfinite(elapsed) && elapsed > 0 && elapsed <= 180) {
        windowEnd = qMin(finished, m_windowStart.addMSecs(qRound64(elapsed * 1000)));
    }
    QJsonArray samples;
    QSet<QString> instants;
    for (const auto &row : m_rows) {
        const auto utc = row.toObject().value("utc").toString();
        const auto time = QDateTime::fromString(utc, Qt::ISODateWithMs);
        if (time.isValid() && m_windowStart.isValid() && time >= m_windowStart && time <= windowEnd) {
            samples.append(row);
            instants.insert(utc);
        }
    }
    const auto pid = m_vulkan.value("qemuPid").toInteger();
    const bool compute = GpuEngineSampler::hasComputeActivity(samples, pid);
    const bool readback = guest.value("verified").toBool();
    QJsonObject host{{"source", "Windows PDH GPU Engine"}, {"computeActivity", compute},
                     {"sampleInstants", static_cast<qint64>(instants.size())}, {"samples", samples}};
    if (m_windowStart.isValid()) {
        host["samplingStartedAt"] = m_windowStart.toString(Qt::ISODateWithMs);
        host["samplingFinishedAt"] = windowEnd.toString(Qt::ISODateWithMs);
    }
    if (!m_sampleError.isEmpty()) {
        host["error"] = m_sampleError;
    }
    guest["source"] = QStringLiteral("Ubuntu Vulkan compute shader and readback via SSH");
    QString status;
    QString summary;
    if (cancelled) {
        status = QStringLiteral("cancelled");
        summary = guest.value("error").toString();
    } else if (!readback) {
        status = QStringLiteral("failed");
        summary = QStringLiteral("客户机验证未通过");
    } else if (!compute) {
        status = QStringLiteral("inconclusive");
        summary = QStringLiteral("客户机回读通过，宿主计算引擎活动待确认");
    } else {
        status = QStringLiteral("verified");
        summary = QStringLiteral("已验证宿主 GPU 参与 Vulkan 计算");
    }
    m_vulkan["guest"] = guest;
    m_vulkan["host"] = host;
    m_vulkan["status"] = status;
    m_vulkan["summary"] = summary;
    m_vulkan["finishedAt"] = finished.toString(Qt::ISODateWithMs);
    m_rows = {};
    emit message(QStringLiteral("Vulkan 验证 · QEMU PID %1 · %2\n").arg(pid).arg(summary));
    emit changed();
}

void VmDiagnostics::cancelVulkan(const QString &reason)
{
    if (auto *guest = m_guest) {
        m_guest = nullptr;
        guest->disconnect(this);
        guest->cancel();
        guest->deleteLater();
        finishVulkan({{"verified", false}, {"error", reason}}, true);
    }
}

void VmDiagnostics::clearVulkan()
{
    cancelVulkan(QStringLiteral("虚拟机会话已更换，本次验证已取消"));
    if (!m_vulkan.isEmpty()) {
        m_vulkan = {};
        emit changed();
    }
}

void VmDiagnostics::newBoot()
{
    m_backend = {};
    clearVulkan();
}

void VmDiagnostics::clear()
{
    if (auto *check = m_runtime) {
        m_runtime = nullptr;
        check->disconnect(this);
        check->cancel();
        check->deleteLater();
    }
    m_environment = {};
    newBoot();
    emit changed();
}

} // namespace launcher
