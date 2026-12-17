#include "diagnostics_page.h"

#include "vm_session.h"

#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QVBoxLayout>

namespace launcher {
namespace {

QLabel *statusLabel(QWidget *parent, const QString &name)
{
    auto *label = new QLabel(parent);
    label->setObjectName(name);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}

QVBoxLayout *addCard(QVBoxLayout *page, const QString &title, QPushButton *action)
{
    auto *card = new QFrame(page->parentWidget());
    card->setObjectName(QStringLiteral("detailsCard"));
    auto *content = new QVBoxLayout(card);
    content->setContentsMargins(14, 10, 14, 12);
    auto *heading = new QHBoxLayout;
    auto *label = new QLabel(title, card);
    label->setObjectName(QStringLiteral("sectionTitle"));
    heading->addWidget(label, 1);
    heading->addWidget(action);
    content->addLayout(heading);
    page->addWidget(card);
    return content;
}

QStringList evidenceDetails(const QJsonObject &run)
{
    QStringList lines;
    const auto guest = run.value("guest").toObject();
    const auto host = run.value("host").toObject();
    if (guest.value("verified").toBool()) {
        lines << QStringLiteral("客户机  %1\n回读  %2 个整数通过校验，完成 %3 次调度。")
                     .arg(guest.value("device").toString())
                     .arg(guest.value("words").toInteger()).arg(guest.value("dispatches").toInteger());
    } else if (!guest.value("error").toString().isEmpty()) {
        lines << guest.value("error").toString();
    }
    if (host.contains("samplingStartedAt")) {
        lines << QStringLiteral("宿主  QEMU PID %1，%2 个采样时刻\n采样窗口  %3 至 %4（UTC）")
                     .arg(run.value("qemuPid").toInteger()).arg(host.value("sampleInstants").toInt())
                     .arg(host.value("samplingStartedAt").toString(), host.value("samplingFinishedAt").toString());
        if (!host.value("computeActivity").toBool()) {
            lines << QStringLiteral("还需在至少两个采样时刻观测到该 PID 的 Compute 引擎活动。");
        }
    }
    if (!host.value("error").toString().isEmpty()) {
        lines << host.value("error").toString();
    }
    return lines;
}

} // namespace

DiagnosticsPage::DiagnosticsPage(QWidget *parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("vmDiagnosticsPage"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 12, 0, 0);
    layout->setSpacing(10);
    m_check = new QPushButton(QStringLiteral("检查运行环境"), this);
    m_check->setObjectName(QStringLiteral("runtimeCheckButton"));
    auto *runtime = addCard(layout, QStringLiteral("宿主运行环境"), m_check);
    m_runtimeStatus = statusLabel(this, QStringLiteral("runtimeCheckStatus"));
    runtime->addWidget(m_runtimeStatus);
    m_runtimeDetails = new QPlainTextEdit(this);
    m_runtimeDetails->setObjectName(QStringLiteral("runtimeCheckDetails"));
    m_runtimeDetails->setReadOnly(true);
    m_runtimeDetails->setMaximumHeight(140);
    runtime->addWidget(m_runtimeDetails);

    m_verify = new QPushButton(QStringLiteral("验证 Vulkan"), this);
    m_verify->setObjectName(QStringLiteral("verifyVulkanButton"));
    auto *vulkan = addCard(layout, QStringLiteral("Vulkan 硬件执行"), m_verify);
    m_vulkanStatus = statusLabel(this, QStringLiteral("vulkanCheckStatus"));
    vulkan->addWidget(m_vulkanStatus);
    m_vulkanDetails = statusLabel(this, QStringLiteral("vulkanCheckDetails"));
    vulkan->addWidget(m_vulkanDetails);
    m_export = new QPushButton(QStringLiteral("导出诊断报告…"), this);
    m_export->setObjectName(QStringLiteral("exportDiagnosticsButton"));
    layout->addWidget(m_export, 0, Qt::AlignRight);
    layout->addStretch();

    connect(m_check, &QPushButton::clicked, this, [this] {
        if (m_session) {
            m_session->diagnostics().checkRuntime(m_profile);
        }
    });
    connect(m_verify, &QPushButton::clicked, this, [this] {
        if (m_session && m_session->diagnostics().verifyingVulkan()) {
            m_session->diagnostics().cancelVulkan(QStringLiteral("用户已取消验证"));
        } else if (m_session) {
            m_session->verifyVulkan();
        }
    });
    connect(m_export, &QPushButton::clicked, this, &DiagnosticsPage::exportReport);
}

void DiagnosticsPage::display(const VmProfile &profile, VmSession *session)
{
    m_profile = profile;
    m_session = session;
    const auto &diagnostics = session->diagnostics();
    const auto &env = diagnostics.environment();
    const auto &run = diagnostics.vulkan();
    m_check->setEnabled(!diagnostics.checkingRuntime());
    m_runtimeStatus->setText(diagnostics.checkingRuntime() ? QStringLiteral("正在检查配置和 QEMU 能力…") :
                             env.value("summary").toString(QStringLiteral("可在启动前核对磁盘、QEMU 版本和加速设备。")));
    QStringList checks;
    for (const auto &item : env.value("checks").toArray()) {
        const auto check = item.toObject();
        checks << QStringLiteral("%1 · %2  %3").arg(check.value("ok").toBool() ? QStringLiteral("通过") : QStringLiteral("需处理"),
                                                    check.value("name").toString(), check.value("detail").toString());
    }
    const auto checkText = checks.join(QLatin1Char('\n'));
    if (m_runtimeDetails->toPlainText() != checkText) {
        m_runtimeDetails->setPlainText(checkText);
    }
    m_runtimeDetails->setVisible(!checks.isEmpty());
    m_verify->setVisible(!profile.venusEnabled && !profile.windowsVenus);
    const bool verifying = diagnostics.verifyingVulkan();
    m_export->setEnabled(!diagnostics.checkingRuntime() && !verifying
                         && (!env.isEmpty() || !diagnostics.backend().isEmpty() || !run.isEmpty()));
    if (profile.windowsVenus) {
        m_verify->setEnabled(false);
        m_vulkanStatus->setText(QStringLiteral("Windows Venus · 实验模式"));
        m_vulkanDetails->setText(QStringLiteral("仅用于可信的 vgpu3d WDDM 实验来宾。请确认 VirtIO GPU 是唯一主屏，并核对来宾绘制结果和同一 QEMU 进程的 GPU 活动。"));
        m_vulkanDetails->show();
        return;
    }
    if (profile.venusEnabled) {
        m_verify->setEnabled(false);
        m_vulkanDetails->show();
        if (profile.venusInstallDisplay) {
            m_vulkanStatus->setText(QStringLiteral("安装模式 · 标准 VGA"));
            m_vulkanDetails->setText(QStringLiteral("在 Windows 内运行驱动光盘的 Stage.cmd，关机后取消安装显示选项。启动 Venus 单卡，运行 Install.cmd 并验证 WDDM。"));
            return;
        }
        m_vulkanStatus->setText(QStringLiteral("vgpu3d / Venus · 待在 Windows 来宾验证"));
        m_vulkanDetails->setText(QStringLiteral(
            "在 Windows 设备管理器的“显示适配器”中确认 vgpu VirtIO GPU 3D (WDDM) 正常工作。\n"
            "运行 vulkaninfo --summary 核对 Venus 设备，然后用该设备运行 Vulkan 测试，记录渲染或计算回读结果。"
            "在同一时间段采集 Linux 宿主上的 QEMU 进程 GPU 活动，以确认硬件执行。"));
        return;
    }
    QStringList requirements;
    if (!profile.vulkanEnabled) {
        requirements << QStringLiteral("在虚拟机设置中启用 Vulkan 图形设备后可验证硬件执行。");
    } else if (session->state() != VmSession::State::Running) {
        requirements << QStringLiteral("启动或恢复 Ubuntu 虚拟机后可运行验证。");
    } else {
        requirements = vulkanGuestConfigurationIssues(profile);
    }
    m_verify->setEnabled(verifying || (requirements.isEmpty() && session->pid() > 0));
    m_verify->setText(verifying ? QStringLiteral("取消验证") : QStringLiteral("验证 Vulkan"));
    const QString initial = diagnostics.backend().isEmpty() ? QStringLiteral("尚无验证结果")
                            : QStringLiteral("已记录 gfxstream 初始化，客户机计算待验证");
    m_vulkanStatus->setText(run.value("summary").toString(initial));
    auto details = evidenceDetails(run);
    if (!verifying) {
        details.append(requirements);
    }
    m_vulkanDetails->setText(details.join(QLatin1Char('\n')));
    m_vulkanDetails->setVisible(!details.isEmpty());
}

void DiagnosticsPage::exportReport()
{
    if (!m_session) {
        return;
    }
    const auto data = QJsonDocument(m_session->diagnostics().report(m_profile)).toJson();
    const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("导出诊断报告"),
                                                  QStringLiteral("qemu-diagnostics.json"), QStringLiteral("JSON 文件 (*.json)"));
    if (path.isEmpty()) {
        return;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        QMessageBox::warning(this, QStringLiteral("无法导出诊断报告"), file.errorString());
    }
}

} // namespace launcher
