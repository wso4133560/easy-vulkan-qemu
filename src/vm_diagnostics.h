#pragma once

#include "gpu_engine_sampler.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QTimer>

namespace launcher {

struct VmProfile;
class RuntimeCheck;
class VulkanGuestProbe;

class VmDiagnostics final : public QObject {
    Q_OBJECT

public:
    explicit VmDiagnostics(QObject *parent = nullptr);
    ~VmDiagnostics() override;

    bool checkingRuntime() const { return m_runtime != nullptr; }
    bool verifyingVulkan() const { return m_guest != nullptr; }
    const QJsonObject &environment() const { return m_environment; }
    const QJsonObject &backend() const { return m_backend; }
    const QJsonObject &vulkan() const { return m_vulkan; }
    QJsonObject report(const VmProfile &profile) const;

    void checkRuntime(const VmProfile &profile);
    void recordBackendInitialization(qint64 pid);
    void verifyVulkan(const VmProfile &profile, qint64 pid);
    void cancelVulkan(const QString &reason);
    void clearVulkan();
    void newBoot();
    void clear();

signals:
    void changed();
    void message(const QString &text);

private:
    void beginSampling();
    void finishVulkan(QJsonObject guest, bool cancelled);

    RuntimeCheck *m_runtime = nullptr;
    VulkanGuestProbe *m_guest = nullptr;
    GpuEngineSampler m_sampler;
    QTimer m_timer;
    QDateTime m_windowStart;
    QJsonArray m_rows;
    QString m_sampleError;
    QJsonObject m_environment;
    QJsonObject m_backend;
    QJsonObject m_vulkan;
};

} // namespace launcher
