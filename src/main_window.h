#pragma once

#include "vm_profile.h"

#include <QHash>
#include <QMainWindow>

class QAction;
class QCloseEvent;
class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTabWidget;

namespace launcher {

class DiagnosticsPage;
class VmConsole;
class VmSession;

class MainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    void buildWindow();
    void buildActions();
    QWidget *buildLibrary(QWidget *parent);
    QWidget *buildWorkspace(QWidget *parent);
    QWidget *buildOverview(QWidget *parent);
    QWidget *buildConsole(QWidget *parent);
    QWidget *buildLogs(QWidget *parent);
    QWidget *buildEmptyState(QWidget *parent);

    const VmProfile *selectedProfile() const;
    VmSession *selectedSession() const;
    VmSession *sessionFor(const QString &id);
    void refreshLibrary(const QString &selection = {});
    void updateLibraryItem(const QString &id);
    void changeSelection();
    void refreshSelected();
    void updateConsoleStatus();
    void connectConsole(quint16 port);
    void appendLog(const QString &text);
    void showCommand();
    void findLog();
    void exportLog();

    QString uniqueName(const QString &suggestion) const;
    QString newDiskPath(const QString &id) const;
    bool saveProfiles(const QVector<VmProfile> &profiles, const QString &selection);
    void createProfile();
    void importDisk();
    void importProfiles();
    void editProfile();
    void duplicateProfile();
    void removeProfile();
    void editAndSave(VmProfile profile, const QString &title, const QString &submitText);
    void startSelected();
    void forceStopSelected();
    bool hasActiveSessions() const;

    VmProfileStore m_store;
    QVector<VmProfile> m_profiles;
    QHash<QString, VmSession *> m_sessions;
    QHash<QString, QListWidgetItem *> m_libraryItems;
    QString m_selectedId;
    QString m_storeError;
    QString m_consoleError;
    quint16 m_consolePort = 0;
    bool m_consoleConnecting = false;
    bool m_exitWhenStopped = false;

    QAction *m_createAction = nullptr;
    QAction *m_importDiskAction = nullptr;
    QAction *m_importProfilesAction = nullptr;
    QAction *m_editAction = nullptr;
    QAction *m_duplicateAction = nullptr;
    QAction *m_removeAction = nullptr;
    QAction *m_startAction = nullptr;
    QAction *m_shutdownAction = nullptr;
    QAction *m_pauseAction = nullptr;
    QAction *m_resumeAction = nullptr;
    QAction *m_resetAction = nullptr;
    QAction *m_forceAction = nullptr;
    QAction *m_consoleAction = nullptr;

    QListWidget *m_library = nullptr;
    QLabel *m_libraryCount = nullptr;
    QLabel *m_footer = nullptr;
    QPushButton *m_cancelExitButton = nullptr;
    QPushButton *m_emptyCreate = nullptr;
    QStackedWidget *m_workspace = nullptr;
    QWidget *m_emptyPage = nullptr;
    QWidget *m_vmPage = nullptr;
    QTabWidget *m_tabs = nullptr;
    DiagnosticsPage *m_diagnosticsPage = nullptr;
    QLabel *m_title = nullptr;
    QLabel *m_subtitle = nullptr;
    QLabel *m_state = nullptr;
    QLabel *m_statusDetail = nullptr;
    QLabel *m_resourceSummary = nullptr;
    QLabel *m_diskSummary = nullptr;
    QLabel *m_displaySummary = nullptr;
    QLabel *m_hardwareValue = nullptr;
    QLabel *m_storageValue = nullptr;
    QLabel *m_backendValue = nullptr;
    QLabel *m_guestEvidence = nullptr;
    QLabel *m_controlValue = nullptr;
    QLabel *m_sessionError = nullptr;
    QLabel *m_consoleStatus = nullptr;
    QLabel *m_consoleAddress = nullptr;
    QPushButton *m_reconnectButton = nullptr;
    QCheckBox *m_shareText = nullptr;
    bool m_receivingText = false;
    VmConsole *m_console = nullptr;
    QLineEdit *m_logSearch = nullptr;
    QPlainTextEdit *m_log = nullptr;
};

} // namespace launcher
