#pragma once

#include "vm_profile.h"

#include <QPointer>
#include <QWidget>

class QLabel;
class QPlainTextEdit;
class QPushButton;

namespace launcher {

class VmSession;

class DiagnosticsPage final : public QWidget {
public:
    explicit DiagnosticsPage(QWidget *parent);
    void display(const VmProfile &profile, VmSession *session);

private:
    void exportReport();

    VmProfile m_profile;
    QPointer<VmSession> m_session;
    QPushButton *m_check;
    QPushButton *m_verify;
    QPushButton *m_export;
    QLabel *m_runtimeStatus;
    QPlainTextEdit *m_runtimeDetails;
    QLabel *m_vulkanStatus;
    QLabel *m_vulkanDetails;
};

} // namespace launcher
