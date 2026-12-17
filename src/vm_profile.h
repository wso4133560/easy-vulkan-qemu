#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

namespace launcher {

struct VmProfile {
    QString id;
    QString name;
    QString qemuDirectory;
    QString firmwareDirectory;
    QString baseImage;
    QString diskImage;
    QString isoImage;
    QString seedImage;
    int cpuCount = 2;
    int memoryMiB = 4096;
    int diskGiB = 32;
    int hostSshPort = 0;
    bool vulkanEnabled = false;
    bool venusEnabled = false;
    bool windowsVenus = false;
    bool venusInstallDisplay = false;
    QString renderNode = QStringLiteral("/dev/dri/renderD128");
    QString uefiCode;
    QString uefiVars;
    bool networkEnabled = true;
    bool windowsSharedConsole = false;
    bool windowsGpuConsole = false;
    bool windowsClipboard = false;
    QString accelerator = QStringLiteral("whpx");
    QString diskBus = QStringLiteral("virtio");
    QStringList extraArguments;
    QString sshUser = QStringLiteral("ubuntu");
    QString sshIdentityFile;
    QString sshKnownHostsFile;
};

VmProfile makeVmProfile(const QString &name);
QStringList validateVmProfile(const VmProfile &profile);
QString vmQemuBinary(const VmProfile &profile);
QString vmImageTool(const VmProfile &profile);
QString vmGuestIdentityFile(const VmProfile &profile);
QString vmGuestKnownHostsFile(const VmProfile &profile);
QString vmSshExecutable();
QStringList vulkanGuestConfigurationIssues(const VmProfile &profile);
QStringList buildVmArguments(const VmProfile &profile, quint16 qmpPort, quint16 clipboardPort = 0);

class VmProfileStore {
public:
    explicit VmProfileStore(const QString &filePath = {});
    QString filePath() const;
    QVector<VmProfile> load(QString *error = nullptr) const;
    bool save(const QVector<VmProfile> &profiles, QString *error = nullptr) const;
    bool importFile(const QString &path, QString *error = nullptr) const;

private:
    QString m_filePath;
};

} // namespace launcher
