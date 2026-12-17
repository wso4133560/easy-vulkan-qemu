#include "vm_settings_dialog.h"

#include "launcher_config.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QTabWidget>
#include <QVBoxLayout>

#include <tuple>

namespace launcher {

namespace {

enum class PathKind {
    Directory,
    WritableDisk,
    BackingDisk,
    Iso,
    FirmwareFile,
    SshFile
};

enum GraphicsPreset { Gfxstream = 1, Venus = 2, WindowsVenus = 3 };

void addImportedChoice(QComboBox *choices, const QString &text, const QVariant &value)
{
    choices->addItem(text, value);
    auto *model = qobject_cast<QStandardItemModel *>(choices->model());
    model->item(choices->count() - 1)->setEnabled(false);
}

QWidget *pathField(QWidget *parent, QLineEdit *&field, const QString &name,
                   const QString &path, PathKind kind, const QString &placeholder = {})
{
    auto *row = new QWidget(parent);
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    field = new QLineEdit(QDir::toNativeSeparators(path), row);
    field->setObjectName(name);
    field->setPlaceholderText(placeholder);
    field->setClearButtonEnabled(true);
    auto *browse = new QPushButton(QStringLiteral("浏览…"), row);
    browse->setAutoDefault(false);
    layout->addWidget(field, 1);
    layout->addWidget(browse);
    QObject::connect(browse, &QPushButton::clicked, row, [row, editor = field, kind] {
        const auto start = editor->text();
        QString selected;
        switch (kind) {
        case PathKind::Directory:
            selected = QFileDialog::getExistingDirectory(row, QStringLiteral("选择目录"), start);
            break;
        case PathKind::WritableDisk: {
            QFileDialog dialog(row, QStringLiteral("选择可写磁盘路径"), start,
                               QStringLiteral("QCOW2 (*.qcow2);;所有文件 (*)"));
            dialog.setAcceptMode(QFileDialog::AcceptSave);
            dialog.setFileMode(QFileDialog::AnyFile);
            dialog.setOption(QFileDialog::DontConfirmOverwrite);
            dialog.setDefaultSuffix(QStringLiteral("qcow2"));
            dialog.setLabelText(QFileDialog::Accept, QStringLiteral("选择"));
            if (dialog.exec() == QDialog::Accepted) {
                selected = dialog.selectedFiles().value(0);
            }
            break;
        }
        case PathKind::BackingDisk:
            selected = QFileDialog::getOpenFileName(row, QStringLiteral("选择基础镜像"), start,
                                                     QStringLiteral("QCOW2 (*.qcow2);;所有文件 (*)"));
            break;
        case PathKind::Iso:
            selected = QFileDialog::getOpenFileName(row, QStringLiteral("选择 ISO 镜像"), start,
                                                     QStringLiteral("光盘镜像 (*.iso);;所有文件 (*)"));
            break;
        case PathKind::FirmwareFile:
            selected = QFileDialog::getOpenFileName(row, QStringLiteral("选择 UEFI 固件文件"), start,
                                                     QStringLiteral("UEFI (*.fd);;所有文件 (*)"));
            break;
        case PathKind::SshFile:
            selected = QFileDialog::getOpenFileName(row, QStringLiteral("选择 SSH 文件"), start);
            break;
        }
        if (!selected.isEmpty()) {
            editor->setText(QDir::toNativeSeparators(selected));
        }
    });
    return row;
}

QFormLayout *formPage(QTabWidget *tabs, const QString &title)
{
    auto *page = new QWidget(tabs);
    auto *form = new QFormLayout(page);
    form->setContentsMargins(20, 20, 20, 16);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setHorizontalSpacing(18);
    form->setVerticalSpacing(13);
    tabs->addTab(page, title);
    return form;
}

QLabel *fieldHint(QWidget *parent, const QString &text)
{
    auto *label = new QLabel(text, parent);
    label->setObjectName(QStringLiteral("settingsHelp"));
    label->setWordWrap(true);
    return label;
}

auto fields(const VmProfile &profile)
{
    return std::tie(profile.name, profile.qemuDirectory, profile.firmwareDirectory,
                    profile.diskImage, profile.baseImage, profile.isoImage, profile.seedImage,
                    profile.cpuCount, profile.memoryMiB, profile.diskGiB, profile.hostSshPort,
                    profile.sshUser, profile.sshIdentityFile, profile.sshKnownHostsFile,
                    profile.vulkanEnabled, profile.venusEnabled, profile.venusInstallDisplay, profile.renderNode, profile.uefiCode,
                    profile.uefiVars, profile.networkEnabled, profile.accelerator, profile.diskBus,
                    profile.extraArguments, profile.windowsSharedConsole,
                    profile.windowsGpuConsole, profile.windowsClipboard, profile.windowsVenus);
}

QString normalizedPath(const QString &path)
{
    if (path.isEmpty()) {
        return {};
    }
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    return QDir::cleanPath(canonical.isEmpty() ? info.absoluteFilePath() : canonical);
}

} // namespace

VmSettingsDialog::VmSettingsDialog(const VmProfile &profile, const QString &title,
                                   const QString &submitText, const QVector<VmProfile> &otherProfiles,
                                   QWidget *parent)
    : QDialog(parent)
    , m_original(profile)
    , m_otherProfiles(otherProfiles)
{
    setObjectName(QStringLiteral("vmSettingsDialog"));
    setWindowTitle(title);
    setMinimumWidth(680);
    resize(740, 510);
    const auto style = QStringLiteral(R"(
        QDialog#vmSettingsDialog { background: #f5f8fa; color: #142730; }
        QLabel { color: #28414d; }
        QLabel#settingsTitle { color: #122b36; font-size: 23px; font-weight: 700; }
        QLabel#settingsHelp { color: #4f6570; }
        QLabel#settingsError { background: #fff1ed; color: #9e3423; border: 1px solid #f5d1c6;
                               border-radius: 6px; padding: 8px; }
        QTabWidget::pane { border: 1px solid #d6e1e6; background: white; border-radius: 5px; }
        QTabBar::tab { color: #405864; background: #e4edf0; padding: 9px 18px; margin-right: 3px;
                      border-top-left-radius: 5px; border-top-right-radius: 5px; }
        QTabBar::tab:selected { color: #0a645b; background: white; font-weight: 650; }
        QLineEdit, QPlainTextEdit, QSpinBox, QComboBox { color: #172c36; background: white;
                   border: 1px solid #c6d6dd; border-radius: 5px; padding: 5px 7px; }
        QLineEdit:focus, QPlainTextEdit:focus, QSpinBox:focus, QComboBox:focus { border-color: #0f766b; }
        QPushButton { color: #29434e; background: white; border: 1px solid #c6d6dd;
                      border-radius: 5px; padding: 6px 12px; }
        QPushButton:hover { background: #eaf5f2; border-color: #97b9b5; }
        QPushButton#saveVmButton { color: white; background: #08766b; border-color: #08766b;
                                   font-weight: 650; padding: 7px 16px; }
        QPushButton#saveVmButton:hover { background: #08665d; }
    )");

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(12);
    auto *heading = new QLabel(title, this);
    heading->setObjectName(QStringLiteral("settingsTitle"));
    layout->addWidget(heading);
    if (!QFileInfo(profile.diskImage).isFile() && profile.isoImage.isEmpty() && profile.baseImage.isEmpty()) {
        layout->addWidget(fieldHint(this, QStringLiteral("在“磁盘与启动”中可以选择可启动磁盘、安装 ISO 或基础镜像。")));
    }

    auto *tabs = new QTabWidget(this);
    tabs->setObjectName(QStringLiteral("vmSettingsTabs"));
    layout->addWidget(tabs, 1);

    auto *general = formPage(tabs, QStringLiteral("常规与硬件"));
    auto *generalPage = general->parentWidget();
    m_name = new QLineEdit(profile.name, generalPage);
    m_name->setObjectName(QStringLiteral("profileName"));
    m_name->setMaxLength(100);
    general->addRow(QStringLiteral("虚拟机名称"), m_name);
    m_cpu = new QSpinBox(generalPage);
    m_cpu->setRange(1, 128);
    m_cpu->setValue(profile.cpuCount);
    m_cpu->setSuffix(QStringLiteral(" vCPU"));
    general->addRow(QStringLiteral("处理器"), m_cpu);
    m_memory = new QSpinBox(generalPage);
    m_memory->setRange(128, 1024 * 1024);
    m_memory->setValue(profile.memoryMiB);
    m_memory->setSingleStep(512);
    m_memory->setSuffix(QStringLiteral(" MiB"));
    general->addRow(QStringLiteral("内存"), m_memory);
    m_accelerator = new QComboBox(generalPage);
    m_accelerator->setObjectName(QStringLiteral("acceleratorPreset"));
#ifdef Q_OS_LINUX
    m_accelerator->addItem(QStringLiteral("KVM · Linux"), QStringLiteral("kvm"));
    if (profile.accelerator == QStringLiteral("whpx")) {
        addImportedChoice(m_accelerator, QStringLiteral("WHPX · 需要 Windows 宿主"), profile.accelerator);
    }
#else
    m_accelerator->addItem(QStringLiteral("WHPX · Windows Hypervisor"), QStringLiteral("whpx"));
    if (profile.accelerator == QStringLiteral("kvm")) {
        addImportedChoice(m_accelerator, QStringLiteral("KVM · 需要 Linux 宿主"), profile.accelerator);
    }
#endif
    m_accelerator->addItem(QStringLiteral("TCG · 软件模拟"), QStringLiteral("tcg"));
    m_accelerator->setCurrentIndex(qMax(0, m_accelerator->findData(profile.accelerator)));
    general->addRow(QStringLiteral("CPU 加速后端"), m_accelerator);
    m_graphics = new QComboBox(generalPage);
    m_graphics->setObjectName(QStringLiteral("graphicsPreset"));
    m_graphics->addItem(QStringLiteral("标准 VGA · 传统显示"), 0);
    m_graphics->addItem(QStringLiteral("Vulkan · virtio-gpu / gfxstream"), int(Gfxstream));
#ifdef Q_OS_LINUX
    m_graphics->addItem(QStringLiteral("vgpu3d · Venus / Windows WDDM"), int(Venus));
#else
    if (profile.venusEnabled) {
        addImportedChoice(m_graphics, QStringLiteral("vgpu3d · Venus（需要 Linux 宿主）"), int(Venus));
    }
#endif
#ifdef Q_OS_WIN
    m_graphics->addItem(QStringLiteral("VirtIO GPU · Windows Venus / vgpu3d（实验）"), int(WindowsVenus));
#else
    if (profile.windowsVenus)
        addImportedChoice(m_graphics, QStringLiteral("Windows Venus（需要 Windows 宿主）"), int(WindowsVenus));
#endif
    m_graphics->setCurrentIndex(m_graphics->findData(profile.windowsVenus ? int(WindowsVenus) :
        profile.venusEnabled ? int(Venus) : int(profile.vulkanEnabled)));
    general->addRow(QStringLiteral("图形设备"), m_graphics);
#ifdef Q_OS_WIN
    m_sharedConsole = new QCheckBox(QStringLiteral("优先通过共享内存接收画面"), generalPage);
    m_sharedConsole->setObjectName(QStringLiteral("windowsSharedConsole"));
    m_sharedConsole->setChecked(profile.windowsSharedConsole);
    m_sharedConsole->setToolTip(QStringLiteral("需使用配套的 Windows QEMU。不可用时自动回退到 RFB Raw。"));
    general->addRow(QStringLiteral("本机控制台"), m_sharedConsole);
    m_gpuConsole = new QCheckBox(QStringLiteral("优先使用 D3D11 共享纹理"), generalPage);
    m_gpuConsole->setObjectName(QStringLiteral("windowsGpuConsole"));
    m_gpuConsole->setChecked(profile.windowsGpuConsole);
    m_gpuConsole->setEnabled(m_sharedConsole->isChecked());
    connect(m_sharedConsole, &QCheckBox::toggled, this, [this](bool checked) {
        m_gpuConsole->setEnabled(checked || m_graphics->currentData().toInt() == WindowsVenus);
    });
    m_gpuConsole->setToolTip(QStringLiteral("优先使用共享纹理，失败时尝试共享内存或 Raw。"));
    general->addRow(QString(), m_gpuConsole);
    auto *labHint = fieldHint(generalPage, QStringLiteral("仅限可信实验机和配套运行时。需要 vgpu3d WDDM 驱动，单屏，启动时使用 RFB。"));
    general->addRow(labHint);
    auto updateLab = [this, labHint](bool changed) {
        const bool lab = m_graphics->currentData().toInt() == WindowsVenus;
        labHint->setVisible(lab);
        m_sharedConsole->setEnabled(!lab);
        m_gpuConsole->setEnabled(lab || m_sharedConsole->isChecked());
        m_gpuConsole->setToolTip(lab ? QStringLiteral("直接显示 DWM 桌面纹理，超时回退到 RFB Raw。")
                                    : QStringLiteral("优先使用共享纹理，失败时尝试共享内存或 Raw。"));
        if (lab && changed) {
            m_accelerator->setCurrentIndex(m_accelerator->findData(QStringLiteral("whpx")));
            m_gpuConsole->setChecked(true);
        }
    };
    connect(m_graphics, &QComboBox::currentIndexChanged, this, [updateLab] { updateLab(true); });
    updateLab(false);
    m_clipboard = new QCheckBox(QStringLiteral("挂载双向文本剪贴板工具盘（需 NAT）"), generalPage);
    m_clipboard->setObjectName(QStringLiteral("windowsClipboard"));
    m_clipboard->setChecked(profile.windowsClipboard);
    m_clipboard->setToolTip(QStringLiteral("在 Windows 来宾中运行工具盘的 Clipboard.exe，再在控制台开启双向文本同步。"));
    general->addRow(QStringLiteral("剪贴板"), m_clipboard);
    resize(740, 610);
#endif
    m_network = new QCheckBox(QStringLiteral("启用用户模式网络（NAT）"), generalPage);
    m_network->setChecked(profile.networkEnabled);
    general->addRow(QStringLiteral("网络"), m_network);

    auto *storage = formPage(tabs, QStringLiteral("磁盘与启动"));
    auto *storagePage = storage->parentWidget();
    storage->addRow(QStringLiteral("可写磁盘"),
                    pathField(storagePage, m_disk, QStringLiteral("diskImagePath"), profile.diskImage,
                              PathKind::WritableDisk));
    storage->addRow(QStringLiteral("基础镜像"),
                    pathField(storagePage, m_backing, QStringLiteral("backingImagePath"), profile.baseImage,
                              PathKind::BackingDisk, QStringLiteral("可选，用作只读 backing image")));
    m_diskSize = new QSpinBox(storagePage);
    m_diskSize->setRange(1, 16384);
    m_diskSize->setValue(profile.diskGiB);
    m_diskSize->setSuffix(QStringLiteral(" GiB"));
    storage->addRow(QStringLiteral("新磁盘容量"), m_diskSize);
    m_diskBus = new QComboBox(storagePage);
    m_diskBus->addItem(QStringLiteral("VirtIO"), QStringLiteral("virtio"));
    m_diskBus->addItem(QStringLiteral("IDE"), QStringLiteral("ide"));
    m_diskBus->setCurrentIndex(qMax(0, m_diskBus->findData(profile.diskBus)));
    storage->addRow(QStringLiteral("磁盘总线"), m_diskBus);
    storage->addRow(QStringLiteral("安装 ISO"),
                    pathField(storagePage, m_iso, QStringLiteral("isoImagePath"), profile.isoImage,
                              PathKind::Iso, QStringLiteral("可选")));
    storage->addRow(QStringLiteral("Cloud-init ISO"),
                    pathField(storagePage, m_seed, QStringLiteral("seedImagePath"), profile.seedImage,
                              PathKind::Iso, QStringLiteral("可选")));
    auto *sizeHint = fieldHint(storagePage, QStringLiteral("独立空白磁盘需要安装 ISO。现有磁盘与带基础镜像的磁盘沿用原容量。"));
    storage->addRow(sizeHint);
    const auto updateDiskSize = [this] {
        m_diskSize->setEnabled(m_backing->text().trimmed().isEmpty() &&
                               !QFileInfo::exists(m_disk->text().trimmed()));
    };
    connect(m_disk, &QLineEdit::textChanged, this, updateDiskSize);
    connect(m_backing, &QLineEdit::textChanged, this, updateDiskSize);
    updateDiskSize();

    auto *advanced = formPage(tabs, QStringLiteral("QEMU 与固件"));
    auto *advancedPage = advanced->parentWidget();
    advanced->addRow(QStringLiteral("QEMU 目录"),
                     pathField(advancedPage, m_qemu, QStringLiteral("qemuDirectoryPath"),
                               profile.qemuDirectory, PathKind::Directory));
    advanced->addRow(fieldHint(advancedPage, QStringLiteral("请选择同时包含本机 QEMU 系统模拟器和 qemu-img 工具的目录。")));
    advanced->addRow(QStringLiteral("固件目录"),
                     pathField(advancedPage, m_firmware, QStringLiteral("firmwareDirectoryPath"),
                               profile.firmwareDirectory, PathKind::Directory,
                               QStringLiteral("留空使用 QEMU 默认搜索路径")));
    m_extra = new QPlainTextEdit(profile.extraArguments.join(QLatin1Char('\n')), advancedPage);
    m_extra->setObjectName(QStringLiteral("extraArguments"));
    m_extra->setPlaceholderText(QStringLiteral("每行一个参数，开关与值分别占一行"));
    m_extra->setMinimumHeight(92);
    advanced->addRow(QStringLiteral("额外参数"), m_extra);
    advanced->addRow(fieldHint(advancedPage, QStringLiteral("硬件、存储、显示和本地控制参数由管理器生成。")));

    auto *ssh = formPage(tabs, QStringLiteral("SSH 与验证"));
    auto *sshPage = ssh->parentWidget();
    m_hostSshPort = new QSpinBox(sshPage);
    m_hostSshPort->setObjectName(QStringLiteral("hostSshPort"));
    m_hostSshPort->setRange(0, 65535);
    m_hostSshPort->setSpecialValueText(QStringLiteral("关闭"));
    m_hostSshPort->setValue(profile.hostSshPort);
    m_hostSshPort->setToolTip(QStringLiteral("将 127.0.0.1 上的端口转发到客户机 TCP 22。"));
    ssh->addRow(QStringLiteral("本机 SSH 转发"), m_hostSshPort);
    m_hostSshPort->setEnabled(m_network->isChecked());
    connect(m_network, &QCheckBox::toggled, m_hostSshPort, &QSpinBox::setEnabled);
    m_sshUser = new QLineEdit(profile.sshUser, sshPage);
    m_sshUser->setObjectName(QStringLiteral("sshUser"));
    m_sshUser->setPlaceholderText(QStringLiteral("例如 ubuntu"));
    ssh->addRow(QStringLiteral("来宾 SSH 用户名"), m_sshUser);
    ssh->addRow(QStringLiteral("SSH 私钥文件"),
                pathField(sshPage, m_sshIdentityFile, QStringLiteral("sshIdentityFile"),
                          profile.sshIdentityFile, PathKind::SshFile, QStringLiteral("自动查找 guest_ed25519")));
    ssh->addRow(QStringLiteral("已核对的 known_hosts"),
                pathField(sshPage, m_sshKnownHostsFile, QStringLiteral("sshKnownHostsFile"),
                          profile.sshKnownHostsFile, PathKind::SshFile, QStringLiteral("自动查找 known_hosts")));
    ssh->addRow(fieldHint(sshPage, QStringLiteral("Ubuntu gfxstream 验证通过 SSH 登录来宾。路径留空时，先在可写磁盘旁，再在基础镜像旁查找同时包含 guest_ed25519 和 known_hosts 的 .ssh 目录。文件存放在其他位置时，请填写两项路径。")));

#ifdef Q_OS_LINUX
    auto *venus = formPage(tabs, QStringLiteral("Venus 与 UEFI"));
    auto *venusPage = venus->parentWidget();
    m_renderNode = new QLineEdit(profile.renderNode, venusPage);
    m_renderNode->setObjectName(QStringLiteral("renderNodePath"));
    venus->addRow(QStringLiteral("DRM 渲染节点"), m_renderNode);
    venus->addRow(QStringLiteral("UEFI CODE（只读）"),
                  pathField(venusPage, m_uefiCode, QStringLiteral("uefiCodePath"), profile.uefiCode,
                            PathKind::FirmwareFile));
    venus->addRow(QStringLiteral("UEFI VARS（可写）"),
                  pathField(venusPage, m_uefiVars, QStringLiteral("uefiVarsPath"), profile.uefiVars,
                            PathKind::FirmwareFile));
    venus->addRow(fieldHint(venusPage, QStringLiteral("从与 CODE 匹配的 OVMF VARS 模板复制一份到本虚拟机目录，然后选择该副本。测试签名的 vgpu3d 驱动需要此测试虚拟机关闭 Secure Boot。")));
    m_venusInstallDisplay = new QCheckBox(QStringLiteral("启用标准 VGA 作为安装显示器"), venusPage);
    m_venusInstallDisplay->setObjectName(QStringLiteral("venusInstallDisplay"));
    m_venusInstallDisplay->setChecked(profile.venusInstallDisplay);
    venus->addRow(QStringLiteral("首次安装"), m_venusInstallDisplay);
    venus->addRow(fieldHint(venusPage, QStringLiteral("首次安装时仅使用标准 VGA。在 Windows 中运行驱动光盘上的 Stage.cmd，再关机、取消勾选并启动。进入 Venus 会话后运行 Install.cmd。")));
    const auto updateVenusPage = [this, tabs, venusPage] {
        const bool selected = m_graphics->currentData().toInt() == Venus;
        tabs->setTabVisible(tabs->indexOf(venusPage), selected);
        m_accelerator->setEnabled(!selected || m_accelerator->currentData().toString() != QStringLiteral("kvm"));
    };
    connect(m_graphics, &QComboBox::currentIndexChanged, this, [this, updateVenusPage] {
        if (m_graphics->currentData().toInt() == Venus) {
            m_accelerator->setCurrentIndex(m_accelerator->findData(QStringLiteral("kvm")));
        }
        updateVenusPage();
    });
    updateVenusPage();
#endif

    m_error = new QLabel(this);
    m_error->setObjectName(QStringLiteral("settingsError"));
    m_error->setWordWrap(true);
    m_error->setTextFormat(Qt::PlainText);
    m_error->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_error->hide();
    layout->addWidget(m_error);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    auto *save = buttons->button(QDialogButtonBox::Save);
    save->setText(submitText);
    save->setObjectName(QStringLiteral("saveVmButton"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    connect(buttons, &QDialogButtonBox::accepted, this, &VmSettingsDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &VmSettingsDialog::reject);
    layout->addWidget(buttons);
    setStyleSheet(style);
    m_name->setFocus();
    m_name->selectAll();
}

VmProfile VmSettingsDialog::profile() const
{
    VmProfile result = m_original;
    result.name = m_name->text().trimmed();
    result.qemuDirectory = QDir::fromNativeSeparators(m_qemu->text().trimmed());
    result.firmwareDirectory = QDir::fromNativeSeparators(m_firmware->text().trimmed());
    result.diskImage = QDir::fromNativeSeparators(m_disk->text().trimmed());
    result.baseImage = QDir::fromNativeSeparators(m_backing->text().trimmed());
    result.isoImage = QDir::fromNativeSeparators(m_iso->text().trimmed());
    result.seedImage = QDir::fromNativeSeparators(m_seed->text().trimmed());
    result.cpuCount = m_cpu->value();
    result.memoryMiB = m_memory->value();
    result.diskGiB = m_diskSize->value();
    result.vulkanEnabled = m_graphics->currentData().toInt() == Gfxstream;
    result.venusEnabled = m_graphics->currentData().toInt() == Venus;
    result.windowsVenus = m_graphics->currentData().toInt() == WindowsVenus;
    if (result.windowsVenus) result.venusInstallDisplay = false;
    if (m_renderNode) {
        result.venusInstallDisplay = result.venusEnabled && m_venusInstallDisplay->isChecked();
        result.renderNode = m_renderNode->text().trimmed();
        result.uefiCode = m_uefiCode->text().trimmed();
        result.uefiVars = m_uefiVars->text().trimmed();
    }
    result.networkEnabled = m_network->isChecked();
    if (m_sharedConsole) {
        result.windowsSharedConsole = m_sharedConsole->isChecked();
        result.windowsGpuConsole = m_gpuConsole->isChecked();
        result.windowsClipboard = m_clipboard->isChecked();
    }
    result.hostSshPort = result.networkEnabled ? m_hostSshPort->value() : 0;
    result.sshUser = m_sshUser->text().trimmed();
    result.sshIdentityFile = QDir::fromNativeSeparators(m_sshIdentityFile->text().trimmed());
    result.sshKnownHostsFile = QDir::fromNativeSeparators(m_sshKnownHostsFile->text().trimmed());
    result.accelerator = m_accelerator->currentData().toString();
    result.diskBus = m_diskBus->currentData().toString();
    result.extraArguments = parseExtraArguments(m_extra->toPlainText());
    return result;
}

void VmSettingsDialog::accept()
{
    const auto result = profile();
    auto problems = validateVmProfile(result);
    const auto disk = normalizedPath(result.diskImage);
    const auto base = normalizedPath(result.baseImage);
    const auto vars = normalizedPath(result.uefiVars);
    const auto code = normalizedPath(result.uefiCode);
    for (const auto &other : m_otherProfiles) {
        if (other.id == result.id) {
            continue;
        }
        if (other.name.compare(result.name, Qt::CaseInsensitive) == 0) {
            problems.append(QStringLiteral("虚拟机名称已被使用。"));
        }
        if (result.hostSshPort != 0 && result.hostSshPort == other.hostSshPort) {
            problems.append(QStringLiteral("本机 SSH 端口已被 %1 的配置使用。").arg(other.name));
        }
        const auto otherDisk = normalizedPath(other.diskImage);
        const auto otherBase = normalizedPath(other.baseImage);
        const auto otherVars = normalizedPath(other.uefiVars);
        if ((!vars.isEmpty() && (vars == otherVars || vars == normalizedPath(other.uefiCode))) ||
            (!code.isEmpty() && code == otherVars)) {
            problems.append(QStringLiteral("UEFI VARS 路径与 %1 的固件文件冲突。请选择独立的 VARS 副本。").arg(other.name));
        }
        if (!disk.isEmpty() && disk.compare(otherDisk, Qt::CaseInsensitive) == 0) {
            problems.append(QStringLiteral("可写磁盘已被 %1 使用，请选择独立的磁盘路径。").arg(other.name));
        }
        if ((!disk.isEmpty() && disk.compare(otherBase, Qt::CaseInsensitive) == 0) ||
            (!base.isEmpty() && base.compare(otherDisk, Qt::CaseInsensitive) == 0)) {
            problems.append(QStringLiteral("磁盘与 %1 的可写磁盘或基础镜像用途冲突。").arg(other.name));
        }
    }
    if (!problems.isEmpty()) {
        m_error->setText(problems.join(QLatin1Char('\n')));
        m_error->show();
        return;
    }
    QDialog::accept();
}

void VmSettingsDialog::reject()
{
    VmProfile original = m_original;
    original.qemuDirectory = QDir::fromNativeSeparators(original.qemuDirectory);
    original.firmwareDirectory = QDir::fromNativeSeparators(original.firmwareDirectory);
    original.diskImage = QDir::fromNativeSeparators(original.diskImage);
    original.baseImage = QDir::fromNativeSeparators(original.baseImage);
    original.isoImage = QDir::fromNativeSeparators(original.isoImage);
    original.seedImage = QDir::fromNativeSeparators(original.seedImage);
    original.sshUser = original.sshUser.trimmed();
    original.sshIdentityFile = QDir::fromNativeSeparators(original.sshIdentityFile.trimmed());
    original.sshKnownHostsFile = QDir::fromNativeSeparators(original.sshKnownHostsFile.trimmed());
    const auto current = profile();
    if (fields(current) != fields(original)) {
        QMessageBox dialog(QMessageBox::Question, QStringLiteral("未保存的设置"),
                           QStringLiteral("放弃本次修改？"), QMessageBox::NoButton, this);
        auto *discard = dialog.addButton(QStringLiteral("放弃修改"), QMessageBox::DestructiveRole);
        auto *keep = dialog.addButton(QStringLiteral("继续编辑"), QMessageBox::RejectRole);
        dialog.setDefaultButton(keep);
        dialog.exec();
        if (dialog.clickedButton() != discard) {
            return;
        }
    }
    QDialog::reject();
}

} // namespace launcher
