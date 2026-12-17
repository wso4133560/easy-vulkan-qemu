#pragma once

#include "vm_profile.h"

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QSpinBox;

namespace launcher {

class VmSettingsDialog final : public QDialog {
public:
    VmSettingsDialog(const VmProfile &profile, const QString &title,
                     const QString &submitText, const QVector<VmProfile> &otherProfiles,
                     QWidget *parent = nullptr);

    VmProfile profile() const;
    void accept() override;
    void reject() override;

private:
    VmProfile m_original;
    QVector<VmProfile> m_otherProfiles;
    QLabel *m_error = nullptr;
    QLineEdit *m_name = nullptr;
    QLineEdit *m_qemu = nullptr;
    QLineEdit *m_firmware = nullptr;
    QLineEdit *m_renderNode = nullptr;
    QLineEdit *m_uefiCode = nullptr;
    QLineEdit *m_uefiVars = nullptr;
    QCheckBox *m_venusInstallDisplay = nullptr;
    QLineEdit *m_disk = nullptr;
    QLineEdit *m_backing = nullptr;
    QLineEdit *m_iso = nullptr;
    QLineEdit *m_seed = nullptr;
    QComboBox *m_graphics = nullptr;
    QComboBox *m_accelerator = nullptr;
    QComboBox *m_diskBus = nullptr;
    QSpinBox *m_cpu = nullptr;
    QSpinBox *m_memory = nullptr;
    QSpinBox *m_diskSize = nullptr;
    QSpinBox *m_hostSshPort = nullptr;
    QLineEdit *m_sshUser = nullptr;
    QLineEdit *m_sshIdentityFile = nullptr;
    QLineEdit *m_sshKnownHostsFile = nullptr;
    QCheckBox *m_network = nullptr;
    QCheckBox *m_sharedConsole = nullptr;
    QCheckBox *m_gpuConsole = nullptr;
    QCheckBox *m_clipboard = nullptr;
    QPlainTextEdit *m_extra = nullptr;
};

} // namespace launcher
